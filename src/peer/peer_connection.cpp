#include "peer/peer_connection.hpp"

#include <asio/buffer.hpp>
#include <asio/error.hpp>
#include <asio/write.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "peer/bitfield.hpp"
#include "torrent/piece_manager.hpp"

namespace mt {
namespace {

// The largest block we ever ask for: the same 16 KiB that PieceManager expects.
constexpr std::uint32_t max_block_length = 16384;
static_assert(static_cast<std::int64_t>(max_block_length) == PieceManager::block_size);

}  // namespace

PeerConnection::PeerConnection(asio::io_context& io, PeerConnectionConfig config,
                               PeerCallbacks callbacks)
    : socket_(io), timer_(io), config_(std::move(config)), callbacks_(std::move(callbacks)) {}

std::shared_ptr<PeerConnection> PeerConnection::create(asio::io_context& io,
                                                       PeerConnectionConfig config,
                                                       PeerCallbacks callbacks) {
    if (config.timeouts.connect <= std::chrono::milliseconds(0) ||
        config.timeouts.handshake <= std::chrono::milliseconds(0) ||
        config.timeouts.idle <= std::chrono::milliseconds(0)) {
        throw std::invalid_argument("peer timeouts must be positive");
    }
    if (config.max_queued_bytes < handshake_size) {
        throw std::invalid_argument("the write queue must be able to hold a handshake");
    }
    // The constructor is private, so make_shared cannot be used.
    return std::shared_ptr<PeerConnection>(
        new PeerConnection(io, std::move(config), std::move(callbacks)));
}

const PeerState& PeerConnection::state() const {
    if (!state_) {
        throw std::logic_error("PeerConnection::state() is available after the handshake");
    }
    return *state_;
}

void PeerConnection::connect(const asio::ip::tcp::endpoint& endpoint) {
    if (stage_ != PeerStage::idle) {
        throw std::logic_error("PeerConnection::connect() needs a fresh connection");
    }
    we_initiated_ = true;
    stage_ = PeerStage::connecting;
    arm_timer(config_.timeouts.connect, "connecting to the peer took too long");

    socket_.async_connect(endpoint, [self = shared_from_this()](const asio::error_code& ec) {
        self->on_connected(ec);
    });
}

void PeerConnection::accept(asio::ip::tcp::socket socket) {
    if (stage_ != PeerStage::idle) {
        throw std::logic_error("PeerConnection::accept() needs a fresh connection");
    }
    we_initiated_ = false;
    socket_ = std::move(socket);
    begin_handshake();
}

void PeerConnection::close(std::string_view reason) {
    if (stage_ == PeerStage::closed) {
        return;  // only the first call counts
    }
    stage_ = PeerStage::closed;  // set first: callbacks that look at us see "closed"
    const std::string text(reason);

    disarm_timer();
    asio::error_code ignored;
    socket_.close(ignored);  // pending operations finish with operation_aborted

    // The write queue is NOT touched here: a write may be pending on its front element.
    // on_written() empties the queue when that write finishes.

    if (callbacks_.on_closed) {
        // Take the callback out before calling it, so it runs at most once.
        auto callback = std::move(callbacks_.on_closed);
        callbacks_.on_closed = nullptr;
        callback(text);
    }
}

void PeerConnection::on_connected(const asio::error_code& ec) {
    if (stage_ != PeerStage::connecting) {
        return;  // closed in the meantime: this is the cancelled connect finishing
    }
    if (ec) {
        close("connect failed: " + ec.message());
        return;
    }
    begin_handshake();
}

void PeerConnection::begin_handshake() {
    stage_ = PeerStage::handshaking;

    // Our messages are small (a request is 17 bytes). Without this, the kernel may hold
    // one back to merge it with the next, which adds delay to every request pipeline.
    asio::error_code ignored;
    socket_.set_option(asio::ip::tcp::no_delay(true), ignored);  // failure is harmless
    arm_timer(config_.timeouts.handshake, "the peer did not complete the handshake in time");

    if (we_initiated_) {
        send_handshake();  // we dialled, so we speak first
    }
    read_handshake();
}

void PeerConnection::send_handshake() {
    Handshake ours;
    ours.info_hash = config_.info_hash;
    ours.peer_id = config_.our_peer_id;
    const auto packet = encode_handshake(ours);

    // The queue is empty when the handshake is queued (nothing is ever sent before it),
    // and the limit is at least a handshake, so this always fits.
    static_cast<void>(enqueue_write(std::vector<std::uint8_t>(packet.begin(), packet.end())));
}

void PeerConnection::read_handshake() {
    socket_.async_read_some(asio::buffer(read_buffer_),
                            [self = shared_from_this()](const asio::error_code& ec,
                                                        std::size_t count) {
                                self->on_handshake_bytes(ec, count);
                            });
}

void PeerConnection::on_handshake_bytes(const asio::error_code& ec, std::size_t count) {
    if (stage_ != PeerStage::handshaking) {
        return;  // closed in the meantime: this is the cancelled read finishing
    }
    if (ec) {
        if (ec == asio::error::eof) {
            close("the peer closed the connection during the handshake");
        } else {
            close("reading the handshake failed: " + ec.message());
        }
        return;
    }

    rx_.insert(rx_.end(), read_buffer_.begin(),
               read_buffer_.begin() + static_cast<std::ptrdiff_t>(count));

    // Judge what has arrived so far: a wrong byte is refused the moment it is
    // visible, so a stranger cannot make us wait for the other bytes.
    const HandshakeParse parsed = decode_handshake(rx_);
    if (parsed.status == HandshakeStatus::incomplete) {
        read_handshake();
        return;
    }
    if (parsed.status == HandshakeStatus::invalid) {
        close("the peer sent an invalid handshake: " + std::string(parsed.reason));
        return;
    }

    peer_handshake_ = parsed.handshake;
    early_bytes_.assign(rx_.begin() + static_cast<std::ptrdiff_t>(parsed.consumed), rx_.end());
    std::vector<std::uint8_t>().swap(rx_);  // no longer needed: give the memory back

    switch (verify_handshake(peer_handshake_, config_.info_hash, config_.our_peer_id)) {
        case HandshakeVerdict::ok:
            break;
        case HandshakeVerdict::wrong_info_hash:
            close("the peer is serving a different torrent");
            return;
        case HandshakeVerdict::connected_to_self:
            close("we have connected to ourselves");
            return;
    }

    if (!we_initiated_) {
        // Only now that the peer's handshake checked out do we answer. It is queued, and
        // whatever the owner queues from here on goes out behind it.
        send_handshake();
    }
    complete_handshake();
}

void PeerConnection::complete_handshake() {
    if (stage_ != PeerStage::handshaking) {
        return;
    }

    // From now on the messages have a size limit and the peer has a state, both
    // derived from OUR piece count. They exist before the stage says "connected", so
    // that "connected" always means "state() works".
    parser_.emplace(max_message_length_for(config_.piece_count));
    state_.emplace(config_.piece_count);
    stage_ = PeerStage::connected;

    // The idle clock starts now. Only a complete message restarts it.
    arm_timer(config_.timeouts.idle, "the peer was idle for too long");

    if (callbacks_.on_handshake) {
        callbacks_.on_handshake(peer_handshake_);
    }
    if (stage_ == PeerStage::connected) {
        start_reading_messages();  // the owner may have closed us in the callback
    }
}

void PeerConnection::arm_timer(std::chrono::milliseconds timeout, const char* reason) {
    // Replacing the deadline cancels the old wait, but a wait that had ALREADY
    // expired can still deliver a "success" to its handler afterwards. The
    // generation number tells such a stale handler that it is no longer the
    // current deadline.
    const std::uint64_t generation = ++timer_generation_;
    static_cast<void>(timer_.expires_after(timeout));

    timer_.async_wait([self = shared_from_this(), generation, reason](const asio::error_code& ec) {
        if (ec) {
            return;  // cancelled or replaced
        }
        if (generation != self->timer_generation_ || self->stage_ == PeerStage::closed) {
            return;  // a stale expiry: the connection has moved on
        }
        self->close(reason);
    });
}

void PeerConnection::disarm_timer() {
    ++timer_generation_;  // makes every pending expiry stale
    static_cast<void>(timer_.cancel());
}

void PeerConnection::start_reading_messages() {
    // Bytes that arrived behind the handshake belong to the message stream: parse
    // them first, so that a bitfield sent together with the handshake is not lost.
    bool delivered_any = false;
    if (!early_bytes_.empty()) {
        parser_->feed(early_bytes_);
        early_bytes_.clear();
        if (!drain_parser(delivered_any)) {
            return;  // closed while handling them
        }
        if (delivered_any) {
            arm_timer(config_.timeouts.idle, "the peer was idle for too long");
        }
    }
    read_messages();
}

void PeerConnection::read_messages() {
    socket_.async_read_some(asio::buffer(read_buffer_),
                            [self = shared_from_this()](const asio::error_code& ec,
                                                        std::size_t count) {
                                self->on_message_bytes(ec, count);
                            });
}

void PeerConnection::on_message_bytes(const asio::error_code& ec, std::size_t count) {
    if (stage_ != PeerStage::connected) {
        return;  // closed in the meantime: this is the cancelled read finishing
    }
    if (ec) {
        if (ec == asio::error::eof) {
            close("the peer closed the connection");
        } else {
            close("reading from the peer failed: " + ec.message());
        }
        return;
    }

    parser_->feed(std::span<const std::uint8_t>(read_buffer_.data(), count));

    bool delivered_any = false;
    if (!drain_parser(delivered_any)) {
        return;  // the connection ended while the messages were handled
    }

    // Only a complete message restarts the idle clock. Bytes that did not complete
    // one do not, so a peer cannot stay connected by trickling.
    if (delivered_any) {
        arm_timer(config_.timeouts.idle, "the peer was idle for too long");
    }
    read_messages();
}

bool PeerConnection::drain_parser(bool& delivered_any) {
    for (;;) {
        const ParseResult result = parser_->next();

        if (result.status == ParseStatus::need_more) {
            return true;
        }
        if (result.status == ParseStatus::error) {
            close("protocol violation: " + std::string(result.error));
            return false;
        }

        delivered_any = true;  // a complete message, a keep-alive included

        const StateUpdate update = state_->on_message(result.message);
        if (!update.ok) {
            close("protocol violation: " + std::string(update.reason));
            return false;
        }

        // The state is up to date: the owner sees the current truth. A keep-alive says
        // nothing, and a request we must not serve is not the owner's business.
        const bool for_owner = !std::holds_alternative<KeepAlive>(result.message) &&
                               !update.ignore_request;
        if (for_owner && callbacks_.on_message) {
            callbacks_.on_message(result.message);
        }

        // After user code, look again: the owner may have closed the connection.
        if (stage_ != PeerStage::connected) {
            return false;
        }
    }
}

// ---------------------------------------------------------------------------------
// Sending
// ---------------------------------------------------------------------------------

void PeerConnection::check_block_arguments(std::uint32_t piece, std::uint32_t length) const {
    if (piece >= config_.piece_count) {
        throw std::invalid_argument("the piece index is outside the torrent");
    }
    if (length == 0 || length > max_block_length) {
        throw std::invalid_argument("a block length must be between 1 and 16384");
    }
}

bool PeerConnection::send_keep_alive() {
    return can_send() && queue_message(KeepAlive{});
}

bool PeerConnection::send_interested() {
    if (!can_send() || state_->am_interested()) {
        return false;  // not connected, or the peer already knows
    }
    if (!queue_message(Interested{})) {
        return false;
    }
    state_->note_sent_interested();
    return true;
}

bool PeerConnection::send_not_interested() {
    if (!can_send() || !state_->am_interested()) {
        return false;
    }
    if (!queue_message(NotInterested{})) {
        return false;
    }
    state_->note_sent_not_interested();
    return true;
}

bool PeerConnection::send_choke() {
    if (!can_send() || state_->am_choking()) {
        return false;
    }
    if (!queue_message(Choke{})) {
        return false;
    }
    state_->note_sent_choke();
    return true;
}

bool PeerConnection::send_unchoke() {
    if (!can_send() || !state_->am_choking()) {
        return false;
    }
    if (!queue_message(Unchoke{})) {
        return false;
    }
    state_->note_sent_unchoke();
    return true;
}

bool PeerConnection::send_have(std::uint32_t piece) {
    if (piece >= config_.piece_count) {
        throw std::invalid_argument("the piece index is outside the torrent");
    }
    return can_send() && queue_message(Have{piece});
}

bool PeerConnection::send_bitfield(std::span<const std::uint8_t> bits) {
    if (!parse_bitfield(bits, config_.piece_count)) {
        throw std::invalid_argument("the bitfield does not fit this torrent");
    }
    // Only as the first message: a peer that follows the protocol would disconnect us.
    if (!can_send() || messages_queued_ != 0) {
        return false;
    }
    return queue_message(BitfieldMessage{bits});
}

bool PeerConnection::send_request(std::uint32_t piece, std::uint32_t begin, std::uint32_t length) {
    check_block_arguments(piece, length);
    if (!can_send() || !state_->can_request()) {
        return false;  // not interested, or the peer is choking us
    }
    return queue_message(Request{piece, begin, length});
}

bool PeerConnection::send_cancel(std::uint32_t piece, std::uint32_t begin, std::uint32_t length) {
    check_block_arguments(piece, length);
    return can_send() && queue_message(Cancel{piece, begin, length});
}

bool PeerConnection::queue_message(const Message& message) {
    if (!enqueue_write(encode_message(message))) {
        return false;
    }
    if (!std::holds_alternative<KeepAlive>(message)) {
        ++messages_queued_;
    }
    return true;
}

bool PeerConnection::enqueue_write(std::vector<std::uint8_t> bytes) {
    if (stage_ == PeerStage::closed) {
        return false;
    }
    // queued_bytes_ never exceeds the limit, so this subtraction cannot wrap around.
    if (bytes.size() > config_.max_queued_bytes - queued_bytes_) {
        close("the peer is too slow to read what we send");
        return false;
    }

    queued_bytes_ += bytes.size();
    write_queue_.push_back(std::move(bytes));
    if (!writing_) {
        start_next_write();
    }
    return true;
}

void PeerConnection::start_next_write() {
    writing_ = true;
    // The buffer is the FRONT element, which stays in the queue until on_written().
    asio::async_write(socket_, asio::buffer(write_queue_.front()),
                      [self = shared_from_this()](const asio::error_code& ec, std::size_t) {
                          self->on_written(ec);
                      });
}

void PeerConnection::on_written(const asio::error_code& ec) {
    if (stage_ == PeerStage::closed) {
        release_write_queue();  // the write has finished (aborted): its buffer is free now
        return;
    }
    if (ec) {
        release_write_queue();  // this write is over, so nothing uses the queue any more
        close("writing to the peer failed: " + ec.message());
        return;
    }

    queued_bytes_ -= write_queue_.front().size();
    write_queue_.pop_front();
    if (write_queue_.empty()) {
        writing_ = false;
        return;
    }
    start_next_write();
}

void PeerConnection::release_write_queue() noexcept {
    write_queue_.clear();
    queued_bytes_ = 0;
    writing_ = false;
}

}  // namespace mt