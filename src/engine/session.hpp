#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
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

    std::size_t min_pipeline = 4;
    std::size_t max_pipeline = 250;
    std::uint32_t pipeline_seconds = 2;
    std::uint32_t refill_below_percent = 50;

    // A peer's rate: bytes delivered in the last rate_window_seconds whole seconds (the
    // current one included), divided by that number.
    std::uint32_t rate_window_seconds = 5;

    std::int64_t request_timeout_ms = 30'000;  // an unanswered request is cancelled and re-asked
    std::int64_t snub_ms = 60'000;             // asked, unchoked, nothing delivered for this long
    std::int64_t keep_alive_ms = 60'000;       // peers drop a silent connection after ~120 s

    std::uint32_t unsolicited_limit = 20;  // blocks we did not ask for, from one peer
    double blame_limit = 2.0;              // summed shares of failed pieces

    std::int64_t useless_ban_ms = 600'000;        // snubbed, or a seed once we are complete
    std::int64_t misbehaviour_ban_ms = 3'600'000;  // junk blocks, poisoned pieces
};

[[nodiscard]] std::size_t pipeline_depth(std::uint64_t bytes_per_second,
                                         const SessionSettings& settings);

// What the session cannot decide itself: it knows peers by handle, not by address.
class SessionObserver {
public:
    SessionObserver() = default;
    virtual ~SessionObserver() = default;
    SessionObserver(const SessionObserver&) = delete;
    SessionObserver& operator=(const SessionObserver&) = delete;

    // The session is about to close this peer on purpose: leave its address alone until
    // `until_ms`. Called BEFORE the close, so the address book refuses it when a slot frees.
    virtual void ban_peer(PeerHandle peer, std::int64_t until_ms) = 0;

    // The last piece has been verified. Called once.
    virtual void download_complete() = 0;
};

// The decisions of a download. No I/O: peers are reached through PeerLink, and time is a
// parameter (monotonic milliseconds). Single threaded. An exception from a collaborator
// (link, tracker, disk) is caught at the entry point and latched in failure().
class Session {
public:
    explicit Session(PieceManager manager, SessionSettings settings = {}, std::uint64_t seed = 0);

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;

    void set_observer(SessionObserver* observer) noexcept { observer_ = observer; }

    // Returns the peer's handle (never 0), or 0 if the session has failed. Throws
    // std::invalid_argument if the link has another piece count.
    [[nodiscard]] PeerHandle on_handshake(PeerLink& link, std::int64_t now_ms);

    // A message passed the protocol rules. A PieceMessage's block is stored before this returns.
    void on_message(PeerHandle peer, const Message& message, std::int64_t now_ms);

    // The connection ended. Safe to call twice, and for any handle.
    void on_closed(PeerHandle peer, std::int64_t now_ms);

    // About once a second: cancels and re-asks unanswered requests, drops snubbing peers,
    // sends keep-alives, fills the pipelines.
    void tick(std::int64_t now_ms);

    [[nodiscard]] bool failed() const noexcept { return !failure_.empty(); }
    [[nodiscard]] const std::string& failure() const noexcept { return failure_; }
    [[nodiscard]] std::size_t peer_count() const noexcept { return peers_.size(); }

    // 0 for an unknown peer.
    [[nodiscard]] std::uint64_t download_rate(PeerHandle peer, std::int64_t now_ms) const;
    [[nodiscard]] std::uint32_t unsolicited(PeerHandle peer) const;
    [[nodiscard]] double blame(PeerHandle peer) const;

    // For tests: availability equals what the peers were counted for, every "useful" counter
    // equals a plain scan, and the tracker is consistent.
    [[nodiscard]] bool consistent() const;

    [[nodiscard]] const PieceManager& pieces() const noexcept { return pieces_; }
    [[nodiscard]] const RequestTracker& tracker() const noexcept { return tracker_; }
    [[nodiscard]] const Availability& availability() const noexcept { return availability_; }

private:
    struct PeerEntry {
        PeerLink* link = nullptr;
        std::vector<bool> counted;  // what we added to availability_ for this peer
        std::size_t useful = 0;     // counted pieces we still lack: interested iff > 0
        std::deque<std::pair<std::int64_t, std::uint64_t>> samples;  // (second, bytes)
        std::int64_t last_write_ms = 0;
        std::optional<std::int64_t> waiting_since;
        std::uint32_t unsolicited = 0;
        double blame = 0;
    };

    template <typename Fn>
    void guarded(Fn&& fn);

    [[nodiscard]] PeerEntry* find(PeerHandle handle);
    [[nodiscard]] const PeerEntry* find(PeerHandle handle) const;
    [[nodiscard]] std::vector<PeerHandle> handles() const;
    [[nodiscard]] std::uint64_t rate_of(const PeerEntry& entry, std::int64_t now_ms) const;

    void note_write(PeerHandle handle, std::int64_t now_ms);
    void count_piece(PeerEntry& entry, std::size_t piece);
    void count_new_pieces(PeerHandle handle);
    void on_have(PeerHandle handle, std::uint32_t piece, std::int64_t now_ms);
    void update_interest(PeerHandle handle, std::int64_t now_ms);
    void refill(PeerHandle handle, std::int64_t now_ms);
    void refill_all(std::int64_t now_ms);
    void refresh_endgame();

    void on_block_message(PeerHandle handle, const PieceMessage& message, std::int64_t now_ms);
    void count_unsolicited(PeerHandle handle, std::int64_t now_ms);
    void send_cancel_to(PeerHandle handle, BlockKey key, std::int64_t now_ms);
    void on_piece_verified(std::uint32_t piece, std::int64_t now_ms);
    void on_piece_failed(std::uint32_t piece, std::int64_t now_ms);
    void finish_download(std::int64_t now_ms);

    // Announces the ban, closes the link, and removes the peer whether or not the owner
    // reported the close from inside link->close().
    void drop(PeerHandle handle, std::int64_t ban_ms, std::string_view reason,
              std::int64_t now_ms);
    void forget_peer(PeerHandle handle, std::int64_t now_ms);

    // Declaration order matters: view_ refers to the three objects before it.
    SessionSettings settings_;
    PieceManager pieces_;
    Availability availability_;
    RequestTracker tracker_;
    PiecePicker picker_;
    DownloadView view_;
    std::mt19937_64 rng_;

    std::map<PeerHandle, PeerEntry> peers_;
    std::map<std::uint32_t, std::map<PeerHandle, std::uint32_t>> contributors_;  // piece -> blocks sent
    PeerHandle next_handle_ = 1;
    SessionObserver* observer_ = nullptr;
    bool completed_ = false;
    std::string failure_;
};

}  // namespace mt