#pragma once

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/steady_timer.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "peer/handshake.hpp"
#include "peer/message_parser.hpp"
#include "peer/messages.hpp"
#include "peer/peer_state.hpp"
#include "tracker/announce.hpp"
#include "util/sha1.hpp"

namespace mt {

enum class PeerStage {
    idle,         // created, nothing started
    connecting,   // an outgoing connect is in progress
    handshaking,  // connected: the handshakes are being exchanged
    connected,    // the peer's handshake checked out
    closed,       // finished: by close(), or because something went wrong
};

struct PeerTimeouts {
    std::chrono::milliseconds connect{10000};    // from connect() until the TCP connection is up
    std::chrono::milliseconds handshake{10000};  // from the TCP connection until the handshake is done

    // Once connected: how long the peer may go without completing a message. Only a
    // COMPLETE message restarts this clock, so a peer cannot hold the connection open
    // by trickling one byte at a time.
    std::chrono::milliseconds idle{120000};
};

struct PeerConnectionConfig {
    Sha1Hash info_hash{};  // the torrent we expect the peer to serve
    PeerId our_peer_id{};
    std::size_t piece_count = 0;  // from OUR Metainfo: bounds messages and checks bitfields
    PeerTimeouts timeouts{};

    // The most bytes that may wait to be written. A peer that stops reading would
    // otherwise let our queue grow without limit. A message that does not fit closes the
    // connection. Must be at least handshake_size: the handshake is queued first.
    std::size_t max_queued_bytes = std::size_t{1024} * 1024;
};

// Callbacks run on the thread that runs the io_context. They must not throw. They
// may call close() on the connection that called them.
struct PeerCallbacks {
    // The peer's handshake arrived and checked out.
    std::function<void(const Handshake& peer)> on_handshake;

    // A message arrived and passed the protocol rules. The connection has ALREADY
    // updated its own state() (flags, the peer's pieces), so the callback sees the
    // current truth. Not called for keep-alives, nor for a request that must not be
    // served (we are choking the peer, or it never said it was interested).
    //
    // LIFETIME: views inside the message (a block, a bitfield) are valid only until
    // this callback returns. Copy what you need to keep.
    std::function<void(const Message& message)> on_message;

    // The connection ended: called exactly once, from close(), with the reason.
    std::function<void(std::string_view reason)> on_closed;
};

// One TCP connection to one peer, driven by an asio::io_context.
//
// THREADING: everything runs on the one thread that calls io_context::run(). Call
// every member function from that thread. There are no locks.
//
// OWNERSHIP: create it with create() and keep a std::shared_ptr for as long as you
// want it alive between operations. Pending operations hold a reference of their
// own, so the object also survives until the last of them has finished. The
// destructor calls no callbacks: call close() first if you want on_closed.
class PeerConnection : public std::enable_shared_from_this<PeerConnection> {
public:
    // Throws std::invalid_argument if a timeout is not positive, or the write queue
    // limit is smaller than a handshake.
    [[nodiscard]] static std::shared_ptr<PeerConnection> create(asio::io_context& io,
                                                                PeerConnectionConfig config,
                                                                PeerCallbacks callbacks);

    PeerConnection(const PeerConnection&) = delete;
    PeerConnection& operator=(const PeerConnection&) = delete;

    // Outgoing: connect, send our handshake at once, then read the peer's.
    // Throws std::logic_error unless the connection is fresh (stage idle).
    void connect(const asio::ip::tcp::endpoint& endpoint);

    // Incoming: take over an accepted socket. We wait for the peer's handshake and
    // answer ONLY if it names our torrent: a peer asking for an unknown torrent
    // gets silence and a closed connection, so we do not reveal what we share.
    // Throws std::logic_error unless the connection is fresh (stage idle).
    void accept(asio::ip::tcp::socket socket);

    // Ends the connection. Safe to call at any time and any number of times; only
    // the first call has an effect, and only it reports `reason` to on_closed.
    void close(std::string_view reason);

    [[nodiscard]] PeerStage stage() const noexcept { return stage_; }

    // The flags and the peer's pieces. Valid once the handshake is done (stage()
    // is connected); throws std::logic_error before that.
    [[nodiscard]] const PeerState& state() const;

    // ---- Sending ------------------------------------------------------------------
    //
    // Each function returns true if it queued a message, false if it queued nothing: the
    // connection is not connected (never was, or is closed: a normal race, not an error),
    // a rule forbids the message right now, or it would change nothing (a flag message
    // that repeats our current flag). Nothing is written at once: the bytes go out when
    // the event loop runs, in the order queued, always behind our handshake.
    //
    // They throw std::invalid_argument for arguments no correct caller passes. That check
    // comes first, so such a bug is found even when the connection happens to be closed.
    //
    // Our flags in state() change when a message is QUEUED, not when it is written.
    bool send_keep_alive();
    bool send_interested();
    bool send_not_interested();
    bool send_choke();
    bool send_unchoke();

    // Throws if piece >= piece_count.
    bool send_have(std::uint32_t piece);

    // Allowed only as the first message we send (keep-alives do not count). Throws if
    // `bits` is not a valid bitfield for this torrent: length, and spare bits clear.
    bool send_bitfield(std::span<const std::uint8_t> bits);

    // Refused (false) unless we are interested and the peer has unchoked us. Throws if
    // the piece does not exist or the length is 0 or above 16 KiB. Whether begin and
    // length fit inside the piece is for the caller to check.
    bool send_request(std::uint32_t piece, std::uint32_t begin, std::uint32_t length);

    // Same argument rules as send_request. Never refused for state reasons.
    bool send_cancel(std::uint32_t piece, std::uint32_t begin, std::uint32_t length);

private:
    PeerConnection(asio::io_context& io, PeerConnectionConfig config, PeerCallbacks callbacks);

    void on_connected(const asio::error_code& ec);
    void begin_handshake();
    void send_handshake();
    void read_handshake();
    void on_handshake_bytes(const asio::error_code& ec, std::size_t count);
    void complete_handshake();

    void start_reading_messages();
    void read_messages();
    void on_message_bytes(const asio::error_code& ec, std::size_t count);

    // Takes every complete message out of the parser and handles it. Returns true
    // when the parser has nothing more for now (the caller should read on), and
    // false when the connection ended meanwhile (the caller must stop). Sets
    // `delivered_any` if at least one complete message was parsed.
    bool drain_parser(bool& delivered_any);

    // One timer for the whole connection. Arming it again replaces the old deadline.
    void arm_timer(std::chrono::milliseconds timeout, const char* reason);
    void disarm_timer();

    // ---- The write queue ----------------------------------------------------------
    [[nodiscard]] bool can_send() const noexcept { return stage_ == PeerStage::connected; }
    void check_block_arguments(std::uint32_t piece, std::uint32_t length) const;

    // Encodes a message and queues it. Counts it, unless it is a keep-alive.
    bool queue_message(const Message& message);

    // Adds bytes to the queue and starts writing if nothing is being written. Returns
    // false if the connection is closed, or if the bytes do not fit under the limit (the
    // connection is then closed).
    bool enqueue_write(std::vector<std::uint8_t> bytes);

    void start_next_write();
    void on_written(const asio::error_code& ec);

    // Empties the queue. Only call it when no write is pending, i.e. from inside the
    // handler of the write that just finished: a pending write still uses its buffer.
    void release_write_queue() noexcept;

    // The members that I/O touches come first: the socket and the timer need the
    // io_context, and everything below is plain state.
    asio::ip::tcp::socket socket_;
    asio::steady_timer timer_;
    PeerConnectionConfig config_;
    PeerCallbacks callbacks_;

    PeerStage stage_ = PeerStage::idle;
    bool we_initiated_ = false;
    std::uint64_t timer_generation_ = 0;  // bumped whenever the deadline changes

    std::array<std::uint8_t, 16384> read_buffer_{};  // one read can hold a whole "piece" message
    std::vector<std::uint8_t> rx_;  // handshake bytes so far (at most 67 + one read)
    Handshake peer_handshake_{};
    std::vector<std::uint8_t> early_bytes_;  // bytes that arrived behind the handshake

    // Created when the handshake completes, because both need the piece count.
    std::optional<MessageParser> parser_;
    std::optional<PeerState> state_;

    // The write queue. Asio forbids two simultaneous writes on one socket: their bytes
    // would interleave. So at most one async_write is in flight (writing_), always for the
    // FRONT element, which stays in the queue until its write has finished, because the
    // buffer must outlive the operation. A deque, because push_back never moves the
    // elements that are already in it.
    std::deque<std::vector<std::uint8_t>> write_queue_;
    std::size_t queued_bytes_ = 0;     // bytes in write_queue_, the one being written included
    bool writing_ = false;
    std::size_t messages_queued_ = 0;  // messages we queued; keep-alives do not count
};

}  // namespace mt