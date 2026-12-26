#include "engine/session.hpp"

#include <algorithm>
#include <exception>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

namespace mt {
namespace {

constexpr std::uint64_t block_bytes = static_cast<std::uint64_t>(PieceManager::block_size);
constexpr std::size_t max_pipeline_limit = 100000;

SessionSettings validated(SessionSettings s) {
    if (s.min_pipeline == 0 || s.max_pipeline < s.min_pipeline || s.max_pipeline > max_pipeline_limit ||
        s.pipeline_seconds == 0 || s.refill_below_percent == 0 || s.refill_below_percent > 100 ||
        s.rate_window_seconds == 0 || s.rate_window_seconds > 60 || s.request_timeout_ms <= 0 ||
        s.snub_ms <= 0 || s.keep_alive_ms <= 0 || s.unsolicited_limit == 0 || s.blame_limit <= 0 ||
        s.useless_ban_ms < 0 || s.misbehaviour_ban_ms < 0) {
        throw std::invalid_argument("invalid session settings");
    }
    return s;
}

std::int64_t second_of(std::int64_t ms) {
    return ms > 0 ? ms / 1000 : 0;
}

}  // namespace

std::size_t pipeline_depth(std::uint64_t bytes_per_second, const SessionSettings& settings) {
    const std::uint64_t seconds = settings.pipeline_seconds;
    const std::uint64_t cap_bytes = static_cast<std::uint64_t>(settings.max_pipeline) * block_bytes;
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

const Session::PeerEntry* Session::find(PeerHandle handle) const {
    const auto it = peers_.find(handle);
    return it == peers_.end() ? nullptr : &it->second;
}

std::vector<PeerHandle> Session::handles() const {
    std::vector<PeerHandle> out;
    out.reserve(peers_.size());
    for (const auto& item : peers_) {
        out.push_back(item.first);
    }
    return out;
}

std::uint64_t Session::rate_of(const PeerEntry& entry, std::int64_t now_ms) const {
    const std::int64_t oldest =
        second_of(now_ms) - static_cast<std::int64_t>(settings_.rate_window_seconds);
    std::uint64_t total = 0;
    for (const auto& sample : entry.samples) {
        if (sample.first > oldest) {
            total += sample.second;
        }
    }
    return total / settings_.rate_window_seconds;
}

std::uint64_t Session::download_rate(PeerHandle peer, std::int64_t now_ms) const {
    const PeerEntry* entry = find(peer);
    return entry == nullptr ? 0 : rate_of(*entry, now_ms);
}

std::uint32_t Session::unsolicited(PeerHandle peer) const {
    const PeerEntry* entry = find(peer);
    return entry == nullptr ? 0 : entry->unsolicited;
}

double Session::blame(PeerHandle peer) const {
    const PeerEntry* entry = find(peer);
    return entry == nullptr ? 0.0 : entry->blame;
}

bool Session::consistent() const {
    std::vector<std::uint32_t> expected(pieces_.piece_count(), 0);
    for (const auto& item : peers_) {
        const PeerEntry& entry = item.second;
        std::size_t useful = 0;
        for (std::size_t i = 0; i < entry.counted.size(); ++i) {
            if (entry.counted[i]) {
                ++expected[i];
                if (!pieces_.has_piece(i)) {
                    ++useful;
                }
            }
        }
        if (useful != entry.useful) {
            return false;
        }
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (availability_.count(i) != expected[i]) {
            return false;
        }
    }
    return tracker_.consistent();
}

void Session::refresh_endgame() {
    tracker_.set_max_copies(picker_.copies_allowed(view_));
}

void Session::note_write(PeerHandle handle, std::int64_t now_ms) {
    if (PeerEntry* entry = find(handle)) {
        entry->last_write_ms = now_ms;
    }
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
        entry.last_write_ms = now_ms;
        peers_.emplace(handle, std::move(entry));

        if (pieces_.verified_count() > 0) {  // our bitfield must be the first message we send
            const std::vector<std::uint8_t> bits = pieces_.bitfield();
            if (link.send_bitfield(bits)) {
                note_write(handle, now_ms);
            }
        }
        count_new_pieces(handle);
        update_interest(handle, now_ms);
        refill(handle, now_ms);
        refresh_endgame();
    });
    return failed() ? 0 : handle;
}

void Session::on_message(PeerHandle peer, const Message& message, std::int64_t now_ms) {
    guarded([&] {
        if (find(peer) == nullptr) {
            return;
        }
        if (std::holds_alternative<BitfieldMessage>(message)) {
            count_new_pieces(peer);
            update_interest(peer, now_ms);
            refill(peer, now_ms);
        } else if (const auto* have = std::get_if<Have>(&message)) {
            on_have(peer, have->piece, now_ms);
        } else if (std::holds_alternative<Choke>(message)) {
            if (PeerEntry* entry = find(peer)) {
                entry->waiting_since.reset();
            }
            tracker_.release_peer(peer, now_ms);
            refill_all(now_ms);
        } else if (std::holds_alternative<Unchoke>(message)) {
            refill(peer, now_ms);
        } else if (const auto* block = std::get_if<PieceMessage>(&message)) {
            on_block_message(peer, *block, now_ms);
        }
        refresh_endgame();
    });
}

void Session::on_closed(PeerHandle peer, std::int64_t now_ms) {
    guarded([&] { forget_peer(peer, now_ms); });
}

void Session::forget_peer(PeerHandle peer, std::int64_t now_ms) {
    const auto it = peers_.find(peer);
    if (it == peers_.end()) {
        return;
    }
    PeerEntry entry = std::move(it->second);  // take it out FIRST: this peer is gone
    peers_.erase(it);

    tracker_.release_peer(peer, now_ms);
    availability_.remove_peer(entry.counted);  // exactly what we added, nothing else
    refresh_endgame();
    refill_all(now_ms);
}

void Session::drop(PeerHandle handle, std::int64_t ban_ms, std::string_view reason,
                   std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    PeerLink* link = entry->link;
    if (observer_ != nullptr) {
        observer_->ban_peer(handle, now_ms + ban_ms);  // BEFORE the close
    }
    link->close(reason);  // the owner may report on_closed(handle) from inside
    if (find(handle) != nullptr) {
        forget_peer(handle, now_ms);
    }
}

void Session::count_piece(PeerEntry& entry, std::size_t piece) {
    availability_.add_piece(piece);
    entry.counted[piece] = true;
    if (!pieces_.has_piece(piece)) {
        ++entry.useful;
    }
}

void Session::count_new_pieces(PeerHandle handle) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    const std::vector<bool>& has = entry->link->state().peer_pieces();
    for (std::size_t i = 0; i < has.size(); ++i) {
        if (has[i] && !entry->counted[i]) {
            count_piece(*entry, i);
        }
    }
}

void Session::on_have(PeerHandle handle, std::uint32_t piece, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr || piece >= pieces_.piece_count()) {
        return;
    }
    const PeerState& state = entry->link->state();
    if (state.peer_has(piece) && !entry->counted[piece]) {
        count_piece(*entry, piece);
    }
    if (state.peer_has(piece) && !pieces_.has_piece(piece) && !state.am_interested()) {
        if (entry->link->send_interested()) {
            note_write(handle, now_ms);
        }
    }
    refill(handle, now_ms);
}

void Session::update_interest(PeerHandle handle, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    PeerLink& link = *entry->link;
    const bool useful = entry->useful > 0;
    const bool interested = link.state().am_interested();

    bool sent = false;
    if (useful && !interested) {
        sent = link.send_interested();
    } else if (!useful && interested) {
        sent = link.send_not_interested();
    }
    if (sent) {
        note_write(handle, now_ms);
    }
}

void Session::refill(PeerHandle handle, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr || !entry->link->state().can_request()) {
        return;
    }
    const std::size_t depth = pipeline_depth(rate_of(*entry, now_ms), settings_);
    const std::size_t in_flight = tracker_.in_flight(handle);
    if (in_flight * std::size_t{100} >= depth * settings_.refill_below_percent) {
        return;
    }

    refresh_endgame();
    const std::vector<BlockRequest> picks = picker_.pick(
        view_, handle, entry->link->state().peer_pieces(), depth - in_flight, rng_);

    for (const BlockRequest& request : picks) {
        PeerEntry* current = find(handle);  // a send may have ended the connection
        if (current == nullptr) {
            return;
        }
        const BlockKey key{request.piece, static_cast<std::uint32_t>(request.begin / block_bytes)};
        if (!tracker_.add(handle, key, now_ms)) {
            continue;
        }
        if (!current->link->send_request(request.piece, request.begin, request.length)) {
            tracker_.forget(handle, key);  // nothing went on the wire
            break;
        }
        if (PeerEntry* sent = find(handle)) {
            sent->last_write_ms = now_ms;
            if (!sent->waiting_since) {
                sent->waiting_since = now_ms;
            }
        }
    }
    refresh_endgame();
}

void Session::refill_all(std::int64_t now_ms) {
    for (const PeerHandle handle : handles()) {  // a copy: refill() may end connections
        refill(handle, now_ms);
    }
}

void Session::send_cancel_to(PeerHandle handle, BlockKey key, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    const auto length = static_cast<std::uint32_t>(pieces_.block_length(key.piece, key.block));
    const auto begin = static_cast<std::uint32_t>(key.block * block_bytes);
    if (entry->link->send_cancel(key.piece, begin, length)) {
        note_write(handle, now_ms);
    }
}

void Session::count_unsolicited(PeerHandle handle, std::int64_t now_ms) {
    PeerEntry* entry = find(handle);
    if (entry == nullptr) {
        return;
    }
    if (++entry->unsolicited >= settings_.unsolicited_limit) {
        drop(handle, settings_.misbehaviour_ban_ms, "it keeps sending blocks we did not ask for",
             now_ms);
    }
}

void Session::on_block_message(PeerHandle handle, const PieceMessage& m, std::int64_t now_ms) {
    if (find(handle) == nullptr) {
        return;
    }

    // Shape first: a block that cannot be one of ours must not touch the tracker.
    bool well_formed = m.piece < pieces_.piece_count() && m.begin % block_bytes == 0;
    const std::size_t block_index = static_cast<std::size_t>(m.begin / block_bytes);
    well_formed = well_formed && block_index < pieces_.block_count(m.piece) &&
                  m.block.size() ==
                      static_cast<std::size_t>(pieces_.block_length(m.piece, block_index));
    if (!well_formed) {
        count_unsolicited(handle, now_ms);
        return;
    }

    const BlockKey key{m.piece, static_cast<std::uint32_t>(block_index)};
    const ReceiveResult received = tracker_.received(handle, key, now_ms);
    if (received.outcome == ReceiveOutcome::unsolicited) {
        count_unsolicited(handle, now_ms);
        return;
    }

    PeerEntry* entry = find(handle);
    const std::int64_t second = second_of(now_ms);
    if (!entry->samples.empty() && entry->samples.back().first == second) {
        entry->samples.back().second += m.block.size();
    } else {
        entry->samples.emplace_back(second, m.block.size());
    }
    while (!entry->samples.empty() &&
           entry->samples.front().first <=
               second - static_cast<std::int64_t>(settings_.rate_window_seconds)) {
        entry->samples.pop_front();
    }
    if (received.outcome == ReceiveOutcome::expected) {
        if (tracker_.in_flight(handle) > 0) {
            entry->waiting_since = now_ms;
        } else {
            entry->waiting_since.reset();
        }
    }

    // STORE first. Everything that follows may rely on the block being on disk.
    const BlockResult result =
        pieces_.on_block(m.piece, static_cast<std::int64_t>(m.begin), m.block);
    if (result == BlockResult::accepted || result == BlockResult::piece_verified ||
        result == BlockResult::piece_failed) {
        ++contributors_[m.piece][handle];
    }

    for (const TrackedPeer other : received.cancel_to) {
        send_cancel_to(other, key, now_ms);  // only now: the block is stored
    }

    if (result == BlockResult::piece_verified) {
        on_piece_verified(m.piece, now_ms);
    } else if (result == BlockResult::piece_failed) {
        on_piece_failed(m.piece, now_ms);
    }
    refill(handle, now_ms);
}

void Session::on_piece_verified(std::uint32_t piece, std::int64_t now_ms) {
    contributors_.erase(piece);

    const std::vector<PeerHandle> all = handles();
    for (const PeerHandle handle : all) {  // no link calls here: only the counters
        PeerEntry* entry = find(handle);
        if (entry != nullptr && entry->counted[piece]) {
            --entry->useful;
        }
    }
    for (const PeerHandle handle : all) {
        PeerEntry* entry = find(handle);  // fresh each time: a send may end connections
        if (entry == nullptr) {
            continue;
        }
        if (!entry->link->state().peer_has(piece) && entry->link->send_have(piece)) {
            note_write(handle, now_ms);
        }
        update_interest(handle, now_ms);
    }

    if (pieces_.complete() && !completed_) {
        finish_download(now_ms);
    }
}

void Session::on_piece_failed(std::uint32_t piece, std::int64_t now_ms) {
    const auto it = contributors_.find(piece);
    if (it == contributors_.end()) {
        refill_all(now_ms);
        return;
    }
    const std::map<PeerHandle, std::uint32_t> senders = std::move(it->second);
    contributors_.erase(it);

    // We cannot tell which block was bad, so each sender is blamed by its share of the piece.
    const double blocks_in_piece = static_cast<double>(pieces_.block_count(piece));
    std::vector<PeerHandle> culprits;
    for (const auto& sender : senders) {
        PeerEntry* entry = find(sender.first);
        if (entry == nullptr) {
            continue;
        }
        entry->blame += static_cast<double>(sender.second) / blocks_in_piece;
        if (senders.size() == 1 || entry->blame >= settings_.blame_limit) {
            culprits.push_back(sender.first);
        }
    }
    for (const PeerHandle culprit : culprits) {
        drop(culprit, settings_.misbehaviour_ban_ms, "it sent a piece that failed verification",
             now_ms);
    }
    refill_all(now_ms);  // the whole piece is wanted again
}

void Session::finish_download(std::int64_t now_ms) {
    completed_ = true;
    for (const PeerHandle handle : handles()) {
        PeerEntry* entry = find(handle);
        if (entry != nullptr && entry->link->state().peer_is_seed()) {
            drop(handle, settings_.useless_ban_ms, "both sides have everything", now_ms);
        }
    }
    if (observer_ != nullptr) {
        observer_->download_complete();
    }
}

void Session::tick(std::int64_t now_ms) {
    guarded([&] {
        for (const ReleasedRequest& expired :
             tracker_.expire(now_ms, settings_.request_timeout_ms)) {
            send_cancel_to(expired.peer, expired.key, now_ms);
        }

        for (const PeerHandle handle : handles()) {
            PeerEntry* entry = find(handle);
            if (entry == nullptr) {
                continue;
            }
            if (entry->link->state().can_request() && entry->waiting_since &&
                now_ms - *entry->waiting_since >= settings_.snub_ms) {
                drop(handle, settings_.useless_ban_ms, "it stopped delivering", now_ms);
                continue;
            }
            if (now_ms - entry->last_write_ms >= settings_.keep_alive_ms &&
                entry->link->send_keep_alive()) {
                note_write(handle, now_ms);
            }
        }

        refresh_endgame();
        refill_all(now_ms);
    });
}

}  // namespace mt