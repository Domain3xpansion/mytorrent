#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace mt {

// Which blocks have been asked for, from whom, and when. The picker reads it as "in
// flight"; the connection layer asks it whether an arriving block was expected.
//
// Time is a plain number of milliseconds, passed to every call. The caller must use a
// monotonic clock. A time that goes backwards is tolerated: it is treated as no time
// having passed, never as a huge age.

using TrackedPeer = std::uint64_t;  // an id the session assigns; not the 20-byte peer id

struct BlockKey {
    std::uint32_t piece = 0;
    std::uint32_t block = 0;  // the index of the block inside the piece

    auto operator<=>(const BlockKey&) const = default;
};

struct TrackerSettings {
    // How long after a release a block is still accepted as "late": the block may have
    // been on the wire already when we gave up on the request.
    std::int64_t grace_ms = 5000;

    // How many peers may be asked for the same block at once. 1 normally; endgame raises it.
    std::size_t max_copies = 1;
};

enum class ReceiveOutcome {
    expected,     // we asked this peer for this block
    late,         // we released the request a moment ago: accept the data, do not punish
    unsolicited,  // we never asked this peer, or too long ago: ignore the data
};

struct ReceiveResult {
    ReceiveOutcome outcome = ReceiveOutcome::unsolicited;

    // Other peers that were asked for the same block (endgame): send them a "cancel".
    std::vector<TrackedPeer> cancel_to;
};

struct ReleasedRequest {
    TrackedPeer peer = 0;
    BlockKey key;
};

class RequestTracker {
public:
    explicit RequestTracker(TrackerSettings settings = {}) noexcept : settings_(settings) {}

    // Records a request. Returns false, and changes nothing, if this peer already has the
    // block in flight, or if max_copies peers have it. The caller must then not send it.
    bool add(TrackedPeer peer, BlockKey key, std::int64_t now_ms);

    // A block arrived from `peer`. For "expected", every copy of the request is cleared
    // and the other peers that held one are returned in cancel_to (and move to the grace
    // list, since their block may already be on its way).
    ReceiveResult received(TrackedPeer peer, BlockKey key, std::int64_t now_ms);

    // The peer choked us, or disconnected: all its requests are released. Returns the
    // keys released, so the caller can log or react. Released requests enter the grace
    // list. Blocks that also have a copy in flight to another peer stay in flight there.
    std::vector<BlockKey> release_peer(TrackedPeer peer, std::int64_t now_ms);

    // Releases every request older than timeout_ms and returns them, so the caller can
    // send a "cancel" to each peer. Only the requests that are too old are released, not
    // the whole pipeline of the peer.
    std::vector<ReleasedRequest> expire(std::int64_t now_ms, std::int64_t timeout_ms);

    // True if at least one peer has this block in flight: the picker's "block_requested".
    [[nodiscard]] bool is_requested(BlockKey key) const;

    // How many peers have been asked for this block and have not answered.
    [[nodiscard]] std::size_t copy_count(BlockKey key) const;

    // True if this peer has been asked for this block and has not answered yet.
    [[nodiscard]] bool asked(TrackedPeer peer, BlockKey key) const;

    // Takes back a request that add() recorded but that was never sent (for instance the
    // connection refused it). Unlike release_peer() and expire() it leaves no grace entry,
    // because nothing went on the wire. Returns false if the peer had no such request.
    bool forget(TrackedPeer peer, BlockKey key);

    // How many requests this peer has in flight: the pipeline depth in use.
    [[nodiscard]] std::size_t in_flight(TrackedPeer peer) const;

    // The time a block last arrived from this peer (an "expected" or "late" one), or
    // nullopt if none has. With in_flight(peer), this is the evidence for "snubbed".
    [[nodiscard]] std::optional<std::int64_t> last_received(TrackedPeer peer) const;

    // The time the OLDEST request of this peer was sent, or nullopt if none is in flight.
    [[nodiscard]] std::optional<std::int64_t> oldest_request(TrackedPeer peer) const;

    // Changes how many copies of a block may be in flight (endgame raises it).
    void set_max_copies(std::size_t copies) noexcept { settings_.max_copies = copies; }

    // Total requests in flight, over all peers.
    [[nodiscard]] std::size_t total_in_flight() const noexcept { return total_; }

    // Debug aid for tests: true if the two views of the data agree and no container is empty.
    [[nodiscard]] bool consistent() const;

private:
    struct Copy {
        TrackedPeer peer = 0;
        std::int64_t sent_ms = 0;
    };

    struct Graced {
        TrackedPeer peer = 0;
        BlockKey key;
        std::int64_t released_ms = 0;
    };

    void prune_grace(std::int64_t now_ms);
    void add_to_grace(TrackedPeer peer, BlockKey key, std::int64_t now_ms);
    bool take_from_grace(TrackedPeer peer, BlockKey key);
    void erase_from_peer(TrackedPeer peer, BlockKey key);

    TrackerSettings settings_;
    std::map<BlockKey, std::vector<Copy>> by_block_;
    std::map<TrackedPeer, std::set<BlockKey>> by_peer_;
    std::map<TrackedPeer, std::int64_t> last_received_;
    std::deque<Graced> grace_;  // in release order, oldest first
    std::int64_t newest_time_ = 0;  // the largest time seen: a backwards clock cannot lower it
    std::size_t total_ = 0;
};

}  // namespace mt