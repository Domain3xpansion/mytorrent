#include "peer/peer_state.hpp"

#include <stdexcept>
#include <type_traits>
#include <variant>

#include "peer/bitfield.hpp"

namespace mt {
namespace {

StateUpdate violation(std::string_view reason) {
    StateUpdate update;
    update.ok = false;
    update.reason = reason;
    return update;
}

}  // namespace

PeerState::PeerState(std::size_t piece_count)
    : piece_count_(piece_count), peer_has_(piece_count, false) {}

bool PeerState::peer_has(std::size_t piece) const {
    if (piece >= piece_count_) {
        throw std::out_of_range("piece index out of range");
    }
    return peer_has_[piece];
}

StateUpdate PeerState::on_message(const Message& message) {
    // A keep-alive says nothing: it does not count, and it changes nothing.
    if (std::holds_alternative<KeepAlive>(message)) {
        return StateUpdate{};
    }

    StateUpdate update;

    // Judge the message first. Only a message that passes is applied, and only
    // then is it counted, so a violation leaves everything exactly as it was.
    std::visit(
        [&](const auto& m) {
            using T = std::decay_t<decltype(m)>;

            if constexpr (std::is_same_v<T, Choke>) {
                peer_choking_ = true;
            } else if constexpr (std::is_same_v<T, Unchoke>) {
                peer_choking_ = false;
            } else if constexpr (std::is_same_v<T, Interested>) {
                peer_interested_ = true;
            } else if constexpr (std::is_same_v<T, NotInterested>) {
                peer_interested_ = false;
            } else if constexpr (std::is_same_v<T, Have>) {
                if (m.piece >= piece_count_) {
                    update = violation("the peer announced a piece that does not exist");
                } else if (!peer_has_[m.piece]) {
                    peer_has_[m.piece] = true;
                    ++peer_count_;
                }  // a repeat changes nothing
            } else if constexpr (std::is_same_v<T, BitfieldMessage>) {
                if (!bitfield_allowed_) {
                    update = violation("a bitfield must be the first message");
                } else if (const auto parsed = parse_bitfield(m.bits, piece_count_)) {
                    peer_has_ = *parsed;
                    peer_count_ = 0;
                    for (const bool has : peer_has_) {
                        if (has) {
                            ++peer_count_;
                        }
                    }
                } else {
                    update = violation("the peer sent a malformed bitfield");
                }
            } else if constexpr (std::is_same_v<T, Request>) {
                if (m.piece >= piece_count_) {
                    update = violation("the peer requested a piece that does not exist");
                } else if (am_choking_ || !peer_interested_) {
                    update.ignore_request = true;  // not a violation: a race with our choke
                }
            } else if constexpr (std::is_same_v<T, Cancel>) {
                if (m.piece >= piece_count_) {
                    update = violation("the peer cancelled a piece that does not exist");
                }
            } else if constexpr (std::is_same_v<T, PieceMessage>) {
                if (m.piece >= piece_count_) {
                    update = violation("the peer sent a block of a piece that does not exist");
                }
            }
            // PortMessage and UnknownMessage: nothing to record, and never an error.
        },
        message);
    if (update.ok) {
        ++messages_received_;
        // Port and unknown messages (for instance the extension protocol) carry no piece
        // information, and some peers send them before their bitfield. Everything else
        // closes the window. The bitfield itself closes it too: only one is allowed.
        if (!std::holds_alternative<PortMessage>(message) &&
            !std::holds_alternative<UnknownMessage>(message)) {
            bitfield_allowed_ = false;
        }
    }
    return update;
}

}  // namespace mt