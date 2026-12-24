#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "engine/availability.hpp"
#include "engine/download_view.hpp"
#include "engine/peer_link.hpp"
#include "engine/piece_picker.hpp"
#include "engine/request_tracker.hpp"
#include "peer/messages.hpp"
#include "torrent/piece_manager.hpp"

namespace mt {

struct SessionSettings {
    PickerSettings picker{};
    TrackerSettings tracker{};

    // How many requests to keep in flight per peer: rate x pipeline_seconds, in blocks,
    // never below min_pipeline (so a new peer can ramp up) or above max_pipeline (peers drop
    // requests beyond a few hundred).
    std::size_t min_pipeline = 4;
    std::size_t max_pipeline = 250;
    std::uint32_t pipeline_seconds = 2;

    // Ask the picker for more only when a peer has fewer than this percentage of its depth
    // in flight. Each call scans the torrent, so asking after every block would be wasteful.
    std::uint32_t refill_below_percent = 50;
};

// The number of requests to keep in flight for a peer that delivers `bytes_per_second`:
// ceil(rate x seconds / 16384), clamped to [min_pipeline, max_pipeline]. A huge rate cannot
// overflow. `settings` must be valid (the Session constructor checks).
[[nodiscard]] std::size_t pipeline_depth(std::uint64_t bytes_per_second,
                                         const SessionSettings& settings);

// The decisions of a download: it owns everything that must stay consistent (what we have,
// what the swarm has, what is in flight) and reacts to what peers do. It performs no I/O: it
// talks to peers through PeerLink and takes the time as a parameter.
//
// THREADING: single threaded, like the event loop that calls it.
//
// FAILURE: an exception from a collaborator (a link, the tracker, the disk) is caught at the
// entry point and recorded; failed() is then true and every later call does nothing. The owner
// should stop the download and report failure().
//
// IN THIS PART: handshake, bitfield, have, choke, unchoke and close are handled. Incoming
// blocks, verification, cancels, ticks and completion come next.
class Session {
public:
    // Throws std::invalid_argument for settings that cannot work.
    explicit Session(PieceManager manager, SessionSettings settings = {}, std::uint64_t seed = 0);

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;

    // A peer's handshake has been accepted. `link` must stay valid until on_closed() for the
    // returned handle has run. Returns the peer's handle (never 0), or 0 if the session has
    // failed. Throws std::invalid_argument if the link belongs to a torrent with another
    // piece count.
    [[nodiscard]] PeerHandle on_handshake(PeerLink& link, std::int64_t now_ms);

    // A message passed the protocol rules (PeerConnection already updated link.state()).
    // Ignored for a peer that is not registered.
    void on_message(PeerHandle peer, const Message& message, std::int64_t now_ms);

    // The connection ended, for whatever reason. Safe to call twice, and for any handle.
    void on_closed(PeerHandle peer, std::int64_t now_ms);

    [[nodiscard]] bool failed() const noexcept { return !failure_.empty(); }
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] std::size_t peer_count() const noexcept { return peers_.size(); }

    [[nodiscard]] const PieceManager& pieces() const noexcept { return pieces_; }
    [[nodiscard]] const RequestTracker& tracker() const noexcept { return tracker_; }
    [[nodiscard]] const Availability& availability() const noexcept { return availability_; }

private:
    struct PeerEntry {
        PeerLink* link = nullptr;
        std::vector<bool> counted;  // the pieces we added to availability_ for this peer
        std::uint64_t rate_bytes_per_s = 0;
    };

    template <typename Fn>
    void guarded(Fn&& fn);

    [[nodiscard]] PeerEntry* find(PeerHandle handle);
    [[nodiscard]] bool has_useful_piece(const PeerState& state) const;

    void count_new_pieces(PeerHandle handle);
    void on_have(PeerHandle handle, std::uint32_t piece, std::int64_t now_ms);
    void update_interest(PeerHandle handle);
    void refill(PeerHandle handle, std::int64_t now_ms);
    void refill_all(std::int64_t now_ms);
    void refresh_endgame();

    // Declaration order matters: view_ refers to the three objects before it.
    SessionSettings settings_;
    PieceManager pieces_;
    Availability availability_;
    RequestTracker tracker_;
    PiecePicker picker_;
    DownloadView view_;
    std::mt19937_64 rng_;

    std::map<PeerHandle, PeerEntry> peers_;
    PeerHandle next_handle_ = 1;
    std::string failure_;
};

}  // namespace mt
