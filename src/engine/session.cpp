#include "engine/session.hpp"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>
#include <variant>

namespace mt {
namespace {

constexpr std::uint64_t block_bytes = static_cast<std::uint64_t>(PieceManager::block_size);

// Peers accept a few hundred outstanding requests; this only keeps the arithmetic safe.
constexpr std::size_t max_pipeline_limit = 100000;

SessionSettings validated(SessionSettings settings) {
    if (settings.min_pipeline == 0 || settings.max_pipeline < settings.min_pipeline ||
        settings.max_pipeline > max_pipeline_limit || settings.pipeline_seconds == 0 ||
        settings.refill_below_percent == 0 || settings.refill_below_percent > 100) {
        throw std::invalid_argument("invalid session settings");
    }
    return settings;
}

}  // namespace

std::size_t pipeline_depth(std::uint64_t bytes_per_second, const SessionSettings& settings) {
    const std::uint64_t seconds = settings.pipeline_seconds;
    const std::uint64_t cap_bytes = static_cast<std::uint64_t>(settings.max_pipeline) * block_bytes;

    // Saturate instead of multiplying: a huge rate must not wrap around to a small depth.
    const std::uint64_t wanted_bytes =
        bytes_per_second > cap_bytes / seconds ? cap_bytes : bytes_per_second * seconds;
    const std::uint64_t blocks = (wanted_bytes + block_bytes - 1) / block_bytes;

    return static_cast<std::size_t>(
        std::clamp<std::uint64_t>(blocks, settings.min_pipeline, settings.max_pipeline));
}

Session::Session(PieceManager manager, SessionSettings settings, std::uint64_t seed)
    : settings_(validated(std::move(settings))),
      pieces_(std::move(manager)),
      availability_(pieces_.piece_count()),
      tracker_(settings_.tracker),
      picker_(settings_.picker),
      view_(pieces_, tracker_, availability_),
      rng_(seed) {}

template <typename Fn>
void Session::guarded(Fn&& fn) {
    if (failed()) {
        return;
    }
    try {
        fn();
    } catch (const std::exception& e) {
        failure_ = std::string("internal error: ") + e.what();
    } catch (...) {
        failure_ = "internal error: an unknown exception";
    }
}

Session::PeerEntry* Session::find(PeerHandle handle) {
    const auto it = peers_.find(handle);
    return it == peers_.end() ? nullptr : &it->second;
}

bool Session::has_useful_piece(const PeerState& state) const {
    const std::vector<bool>& has = state.peer_pieces();
    for (std::size_t i = 0; i < has.size(); ++i) {
        if (has[i] && !pieces_.has_piece(i)) {
            return true;
        }
    }
    return false;
}

void Session::refresh_endgame() {
    // The picker decides whether duplicates are wanted; the tracker must allow them.
    tracker_.set_max_copies(picker_.copies_allowed(view_));
}

PeerHandle Session::on_handshake(PeerLink& link, std::int64_t now_ms) {
    if (link.state().piece_count() != pieces_.piece_count()) {
        throw std::invalid_argument("the link belongs to a torrent with another piece count");
    }
    if (failed()) {
        return 0;
    }

    const PeerHandle handle = next_handle_++;
    guarded([&] {
        PeerEntry entry;
        entry.link = &link;
        entry.counted.assign(pieces_.piece_count(), false);
        peers_.emplace(handle, std::move(entry));

        // Our bitfield has to be the first message we send, and is skipped when it is empty.
        if (pieces_.verified_count() > 0) {
            const std::vector<std::uint8_t> bits = pieces_.bitfield();
            link.send_bitfield(bits);
        }

        count_new_pieces(handle);  // whatever the peer announced before this call
        update_interest(handle);
        refill(handle, now_ms);
        refresh_endgame();
    });
    return failed() ? 0 : handle;
}

void Session::on_message(PeerHandle peer, const Message& message, std::int64_t now_ms) {
    guarded([&] {
        if (find(peer) == nullptr) {
            return;  // it closed meanwhile
        }

        if (std::holds_alternative<BitfieldMessage>(message)) {
            count_new_pieces(peer);
            update_interest(peer);
            refill(peer, now_ms);
        } else if (const auto* have = std::get_if<Have>(&message)) {
            on_have(peer, have->piece, now_ms);
        } else if (std::holds_alternative<Choke>(message)) {
            tracker_.release_peer(peer, now_ms);  // its requests will not be answered
            refill_all(now_ms);                    // others may take over the freed blocks
        } else if (std::holds_alternative<Unchoke>(message)) {
            refill(peer, now_ms);
        }
        // Blocks, requests and the rest come in the next part.

        refresh_endgame();
    });
}

void Session::on_closed(PeerHandle peer, std::int64_t now_ms) {
    guarded([&] {
        const auto it = peers_.find(peer);
        if (it == peers_.end()) {
            return;  // a second report, or a peer that never registered
        }
        // Take the entry out FIRST: whatever happens below, this peer is gone.
        PeerEntry entry = std::move(it->second);
        peers_.erase(it);

        tracker_.release_peer(peer, now_ms);
        availability_.remove_peer(entry.counted);  // exactly what we added, nothing else
        refresh_endgame();
        refill_all(now_ms);  // the freed blocks can go to others
    });
}

void Session::count_new_pieces(PeerHandle handle) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    // Idempotent: it adds only what is not counted yet, whichever message brought it.
    const std::vector<bool>& has = entry->link->state().peer_pieces();
    for (std::size_t i = 0; i < has.size(); ++i) {
        if (has[i] && !entry->counted[i]) {
            availability_.add_piece(i);
            entry->counted[i] = true;
        }
    }
}

void Session::on_have(PeerHandle handle, std::uint32_t piece, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr || piece >= pieces_.piece_count()) {
        return;  // PeerState has already refused an index like this
    }

    const PeerState& state = entry->link->state();
    if (state.peer_has(piece) && !entry->counted[piece]) {
        availability_.add_piece(piece);
        entry->counted[piece] = true;
    }

    // A piece we lack is enough to be interested: no need to scan the rest.
    if (state.peer_has(piece) && !pieces_.has_piece(piece) && !state.am_interested()) {
        entry->link->send_interested();
    }
    refill(handle, now_ms);
}

void Session::update_interest(PeerHandle handle) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    PeerLink& link = *entry->link;
    const PeerState& state = link.state();

    const bool useful = has_useful_piece(state);
    if (useful && !state.am_interested()) {
        link.send_interested();
    } else if (!useful && state.am_interested()) {
        link.send_not_interested();
    }
}

void Session::refill(PeerHandle handle, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr || !entry->link->state().can_request()) {
        return;
    }

    const std::size_t depth = pipeline_depth(entry->rate_bytes_per_s, settings_);
    const std::size_t in_flight = tracker_.in_flight(handle);
    if (in_flight * std::size_t{100} >= depth * settings_.refill_below_percent) {
        return;  // still well filled
    }

    refresh_endgame();  // the picker may propose duplicates only if the tracker allows them
    const std::vector<BlockRequest> picks = picker_.pick(
        view_, handle, entry->link->state().peer_pieces(), depth - in_flight, rng_);

    for (const BlockRequest& request : picks) {
        // A link call can end the connection, and the owner then reports it to on_closed().
        // So the entry is looked up again each time, never kept across a call.
        PeerEntry* current = find(handle);
        if (current == nullptr) {
            return;
        }

        const BlockKey key{request.piece, static_cast<std::uint32_t>(request.begin / block_bytes)};
        if (!tracker_.add(handle, key, now_ms)) {
            continue;  // the tracker and the picker disagree: skip this block
        }
        if (!current->link->send_request(request.piece, request.begin, request.length)) {
            tracker_.forget(handle, key);  // nothing went on the wire
            break;                          // the link refuses: choked, or closing
        }
    }
    refresh_endgame();
}

void Session::refill_all(std::int64_t now_ms) {
    std::vector<PeerHandle> handles;
    handles.reserve(peers_.size());
    for (const auto& item : peers_) {
        handles.push_back(item.first);
    }
    for (const PeerHandle handle : handles) {  // a copy: refill() may end connections
        refill(handle, now_ms);
    }
}

}  // namespace mt