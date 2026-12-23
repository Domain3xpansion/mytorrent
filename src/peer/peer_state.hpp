#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#include "peer/messages.hpp"

namespace mt {

// What one incoming message means for the state of a connection.
struct StateUpdate {
    bool ok = true;              // false: a protocol violation, close the connection
    std::string_view reason{};   // a fixed text, set only when !ok
    bool ignore_request = false; // a request that must not be served: we are choking the
                                 // peer, or it never said it was interested
};

// The bookkeeping of one peer connection: the four flags of the protocol, and which
// pieces the peer says it has. Pure logic: no sockets, no timers, no I/O.
//
// Messages the peer sends go through on_message(). What WE send is recorded with the
// note_sent_*() functions; whether to send at all (for instance, not sending
// "interested" twice) is for the caller to decide.
class PeerState {
public:
    // `piece_count` comes from OUR torrent (Metainfo), not from the peer.
    explicit PeerState(std::size_t piece_count);

    // Applies one message from the peer. The result says what to do. A message that
    // is a violation changes nothing.
    [[nodiscard]] StateUpdate on_message(const Message& message);

    void note_sent_choke() noexcept { am_choking_ = true; }
    void note_sent_unchoke() noexcept { am_choking_ = false; }
    void note_sent_interested() noexcept { am_interested_ = true; }
    void note_sent_not_interested() noexcept { am_interested_ = false; }

    // The four flags. Both sides start choked and not interested.
    [[nodiscard]] bool am_choking() const noexcept { return am_choking_; }
    [[nodiscard]] bool am_interested() const noexcept { return am_interested_; }
    [[nodiscard]] bool peer_choking() const noexcept { return peer_choking_; }
    [[nodiscard]] bool peer_interested() const noexcept { return peer_interested_; }

    // True if we may send "request" messages: we want something, and the peer lets us ask.
    [[nodiscard]] bool can_request() const noexcept { return am_interested_ && !peer_choking_; }

    // What the peer has. Throws std::out_of_range if piece >= piece_count().
    [[nodiscard]] bool peer_has(std::size_t piece) const;
    [[nodiscard]] std::size_t peer_piece_count() const noexcept { return peer_count_; }
    [[nodiscard]] std::size_t piece_count() const noexcept { return piece_count_; }

    // True if the peer has every piece. Never true for a torrent with no pieces.
    [[nodiscard]] bool peer_is_seed() const noexcept {
        return piece_count_ != 0 && peer_count_ == piece_count_;
    }

    // How many messages have arrived. Keep-alives do not count. (This is a statistic. Whether
    // a bitfield is still allowed is a separate rule: port and unknown messages do not close it.)
    [[nodiscard]] std::size_t messages_received() const noexcept { return messages_received_; }

    // The peer's piece set, as a vector of flags (for the piece picker).
    [[nodiscard]] const std::vector<bool>& peer_pieces() const noexcept { return peer_has_; }

private:
    std::size_t piece_count_;
    std::vector<bool> peer_has_;
    std::size_t peer_count_ = 0;
    std::size_t messages_received_ = 0;

    bool bitfield_allowed_ = true;  // false after the first message that is not port/unknown
    bool am_choking_ = true;
    bool am_interested_ = false;
    bool peer_choking_ = true;
    bool peer_interested_ = false;
};

}  // namespace mt