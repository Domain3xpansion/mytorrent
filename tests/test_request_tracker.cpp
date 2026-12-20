#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "engine/request_tracker.hpp"

using mt::BlockKey;
using mt::ReceiveOutcome;
using mt::ReceiveResult;
using mt::ReleasedRequest;
using mt::RequestTracker;
using mt::TrackedPeer;
using mt::TrackerSettings;

namespace {

constexpr TrackedPeer A = 1;
constexpr TrackedPeer B = 2;
constexpr TrackedPeer C = 3;

BlockKey key(std::uint32_t piece, std::uint32_t block) {
    return BlockKey{piece, block};
}

std::vector<TrackedPeer> sorted(std::vector<TrackedPeer> peers) {
    std::sort(peers.begin(), peers.end());
    return peers;
}

std::vector<BlockKey> sorted_keys(std::vector<BlockKey> keys) {
    std::sort(keys.begin(), keys.end());
    return keys;
}

}  // namespace

TEST_CASE("add records a request, and refuses duplicates", "[engine][tracker]") {
    RequestTracker t;

    REQUIRE(t.add(A, key(5, 0), 0));
    REQUIRE(t.is_requested(key(5, 0)));
    REQUIRE(t.in_flight(A) == 1);
    REQUIRE(t.total_in_flight() == 1);

    // Exercise 5: the same block to ANOTHER peer, outside endgame (one copy only).
    REQUIRE_FALSE(t.add(B, key(5, 0), 10));
    REQUIRE(t.in_flight(B) == 0);

    // Exercise 4: the same block to the SAME peer again.
    REQUIRE_FALSE(t.add(A, key(5, 0), 10));
    REQUIRE(t.in_flight(A) == 1);

    REQUIRE(t.consistent());
}

TEST_CASE("exercise 1 of the lesson: accepted, unsolicited, duplicate, from the wrong peer",
          "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(5, 0), 0);
    t.add(A, key(5, 1), 0);
    t.add(A, key(5, 2), 0);

    // (a) from the peer asked, in flight
    ReceiveResult r = t.received(A, key(5, 1), 100);
    REQUIRE(r.outcome == ReceiveOutcome::expected);
    REQUIRE(r.cancel_to.empty());
    REQUIRE_FALSE(t.is_requested(key(5, 1)));
    REQUIRE(t.in_flight(A) == 2);

    // (b) a block we never asked for
    REQUIRE(t.received(A, key(5, 3), 110).outcome == ReceiveOutcome::unsolicited);

    // (c) a block we asked A for, delivered by B
    REQUIRE(t.received(B, key(5, 0), 120).outcome == ReceiveOutcome::unsolicited);
    REQUIRE(t.is_requested(key(5, 0)));  // A still owes it
    REQUIRE(t.in_flight(A) == 2);

    // (d) the same block twice
    REQUIRE(t.received(A, key(5, 1), 130).outcome == ReceiveOutcome::unsolicited);

    REQUIRE(t.consistent());
}

TEST_CASE("last_received follows expected blocks only", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 0);
    t.add(A, key(0, 1), 0);

    REQUIRE_FALSE(t.last_received(A).has_value());

    t.received(A, key(0, 0), 100);
    REQUIRE(t.last_received(A) == 100);

    t.received(A, key(0, 9), 200);  // unsolicited: does not count as a delivery
    REQUIRE(t.last_received(A) == 100);

    t.received(A, key(0, 1), 300);
    REQUIRE(t.last_received(A) == 300);
}

TEST_CASE("exercise 1 (e) and (f): a block after a choke is late, then unsolicited",
          "[engine][tracker]") {
    RequestTracker t;  // grace: 5000 ms
    t.add(A, key(5, 0), 0);
    t.add(A, key(5, 1), 0);
    t.add(A, key(5, 2), 0);

    const std::vector<BlockKey> released = t.release_peer(A, 200);

    REQUIRE(sorted_keys(released) == std::vector<BlockKey>{key(5, 0), key(5, 1), key(5, 2)});
    REQUIRE(t.in_flight(A) == 0);
    REQUIRE_FALSE(t.is_requested(key(5, 2)));  // free for the picker

    // 50 ms later: a block that was already on the wire.
    ReceiveResult r = t.received(A, key(5, 2), 250);
    REQUIRE(r.outcome == ReceiveOutcome::late);
    REQUIRE(t.last_received(A) == 250);

    // It is a one-time allowance: the same block again is not "late".
    REQUIRE(t.received(A, key(5, 2), 260).outcome == ReceiveOutcome::unsolicited);

    // 20 seconds later the window is long gone.
    REQUIRE(t.received(A, key(5, 1), 20000).outcome == ReceiveOutcome::unsolicited);
    REQUIRE(t.consistent());
}

TEST_CASE("the grace window has exact edges", "[engine][tracker]") {
    TrackerSettings settings;
    settings.grace_ms = 1000;

    SECTION("just inside") {
        RequestTracker t(settings);
        t.add(A, key(1, 0), 0);
        t.release_peer(A, 100);
        REQUIRE(t.received(A, key(1, 0), 1099).outcome == ReceiveOutcome::late);
    }
    SECTION("exactly at the end: expired") {
        RequestTracker t(settings);
        t.add(A, key(1, 0), 0);
        t.release_peer(A, 100);
        REQUIRE(t.received(A, key(1, 0), 1100).outcome == ReceiveOutcome::unsolicited);
    }
    SECTION("a block is late only from the peer it was released from") {
        RequestTracker t(settings);
        t.add(A, key(1, 0), 0);
        t.release_peer(A, 100);
        REQUIRE(t.received(B, key(1, 0), 200).outcome == ReceiveOutcome::unsolicited);
        REQUIRE(t.received(A, key(1, 0), 200).outcome == ReceiveOutcome::late);
    }
}

TEST_CASE("released blocks are free for other peers at once", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(2, 0), 0);
    REQUIRE_FALSE(t.add(B, key(2, 0), 10));

    t.release_peer(A, 20);

    REQUIRE(t.add(B, key(2, 0), 30));  // the picker may hand it out again
    REQUIRE(t.in_flight(B) == 1);
    REQUIRE(t.consistent());
}

TEST_CASE("exercise 2: only the requests that are too old are released", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 0);
    t.add(A, key(0, 1), 10000);
    t.add(A, key(0, 2), 20000);
    t.add(A, key(0, 3), 40000);

    const std::vector<ReleasedRequest> released = t.expire(45000, 30000);

    // Ages at 45 s: 45 s, 35 s, 25 s, 5 s.
    REQUIRE(released.size() == 2);
    std::vector<BlockKey> keys;
    for (const ReleasedRequest& r : released) {
        REQUIRE(r.peer == A);
        keys.push_back(r.key);
    }
    REQUIRE(sorted_keys(keys) == std::vector<BlockKey>{key(0, 0), key(0, 1)});

    REQUIRE(t.in_flight(A) == 2);
    REQUIRE(t.is_requested(key(0, 2)));
    REQUIRE(t.is_requested(key(0, 3)));
    REQUIRE_FALSE(t.is_requested(key(0, 0)));
    REQUIRE(t.oldest_request(A) == 20000);
    REQUIRE(t.consistent());
}

TEST_CASE("a request is expired when its age equals the timeout, not before", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 1000);

    REQUIRE(t.expire(30999, 30000).empty());   // age 29999
    REQUIRE(t.expire(31000, 30000).size() == 1);  // age 30000
}

TEST_CASE("an expired request is still accepted when it arrives in the grace window",
          "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 0);
    REQUIRE(t.expire(30000, 30000).size() == 1);

    REQUIRE(t.received(A, key(0, 0), 31000).outcome == ReceiveOutcome::late);
}

TEST_CASE("exercise 3 of the lesson: endgame copies", "[engine][tracker]") {
    TrackerSettings settings;
    settings.max_copies = 3;
    RequestTracker t(settings);

    REQUIRE(t.add(A, key(9, 0), 0));
    REQUIRE(t.add(B, key(9, 0), 10));
    REQUIRE(t.add(C, key(9, 0), 20));
    REQUIRE_FALSE(t.add(4, key(9, 0), 30));  // a fourth copy: over the limit
    REQUIRE_FALSE(t.add(B, key(9, 0), 30));  // exercise 4: the same peer twice
    REQUIRE(t.total_in_flight() == 3);

    // A delivers it first.
    const ReceiveResult r = t.received(A, key(9, 0), 100);
    REQUIRE(r.outcome == ReceiveOutcome::expected);
    REQUIRE(sorted(r.cancel_to) == std::vector<TrackedPeer>{B, C});

    REQUIRE_FALSE(t.is_requested(key(9, 0)));
    REQUIRE(t.in_flight(A) == 0);
    REQUIRE(t.in_flight(B) == 0);
    REQUIRE(t.in_flight(C) == 0);
    REQUIRE(t.total_in_flight() == 0);
    REQUIRE_FALSE(t.last_received(B).has_value());  // B has not delivered anything

    // B's copy arrives a moment later: late, not unsolicited, and nothing to cancel.
    const ReceiveResult later = t.received(B, key(9, 0), 130);
    REQUIRE(later.outcome == ReceiveOutcome::late);
    REQUIRE(later.cancel_to.empty());
    REQUIRE(t.consistent());
}

TEST_CASE("releasing a peer leaves the copies that other peers hold", "[engine][tracker]") {
    TrackerSettings settings;
    settings.max_copies = 2;
    RequestTracker t(settings);

    t.add(A, key(1, 0), 0);
    t.add(B, key(1, 0), 0);
    t.add(A, key(1, 1), 0);

    const std::vector<BlockKey> released = t.release_peer(A, 50);

    REQUIRE(sorted_keys(released) == std::vector<BlockKey>{key(1, 0), key(1, 1)});
    REQUIRE(t.is_requested(key(1, 0)));        // B still has its copy
    REQUIRE_FALSE(t.is_requested(key(1, 1)));  // nobody does
    REQUIRE(t.in_flight(B) == 1);
    REQUIRE(t.total_in_flight() == 1);
    REQUIRE(t.consistent());
}

TEST_CASE("release_peer of an unknown or idle peer is harmless", "[engine][tracker]") {
    RequestTracker t;
    REQUIRE(t.release_peer(A, 0).empty());

    t.add(A, key(0, 0), 0);
    t.received(A, key(0, 0), 10);
    REQUIRE(t.release_peer(A, 20).empty());
    REQUIRE(t.consistent());
}

TEST_CASE("the oldest request and the pipeline depth", "[engine][tracker]") {
    RequestTracker t;
    REQUIRE_FALSE(t.oldest_request(A).has_value());

    t.add(A, key(0, 0), 500);
    t.add(A, key(0, 1), 100);
    t.add(A, key(0, 2), 900);
    REQUIRE(t.oldest_request(A) == 100);
    REQUIRE(t.in_flight(A) == 3);

    t.received(A, key(0, 1), 1000);
    REQUIRE(t.oldest_request(A) == 500);
    REQUIRE(t.in_flight(A) == 2);
}

TEST_CASE("exercise 5 of the lesson: a clock that goes backwards releases nothing",
          "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 10000);

    // The caller's clock jumps back by 5 seconds: the age would be negative.
    REQUIRE(t.expire(5000, 30000).empty());
    REQUIRE(t.is_requested(key(0, 0)));

    // And a huge timeout does not wrap around either.
    REQUIRE(t.expire(5000, 0).empty());
    REQUIRE(t.consistent());
}

TEST_CASE("a clock that goes backwards does not make a delivery look old", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 1000);
    t.received(A, key(0, 0), 2000);
    REQUIRE(t.last_received(A) == 2000);

    t.add(A, key(0, 1), 2100);
    t.received(A, key(0, 1), 1500);  // the clock went back
    REQUIRE(t.last_received(A) == 2000);  // never lowered
}

TEST_CASE("expiring with a timeout of zero releases everything that exists", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(0, 0), 100);
    t.add(B, key(0, 1), 100);

    REQUIRE(t.expire(100, 0).size() == 2);  // age 0 >= timeout 0
    REQUIRE(t.total_in_flight() == 0);
}

TEST_CASE("the picker's view: a block is requested exactly while it is in flight",
          "[engine][tracker]") {
    RequestTracker t;
    REQUIRE_FALSE(t.is_requested(key(3, 3)));

    t.add(A, key(3, 3), 0);
    REQUIRE(t.is_requested(key(3, 3)));

    t.received(A, key(3, 3), 1);
    REQUIRE_FALSE(t.is_requested(key(3, 3)));

    t.add(B, key(3, 3), 2);  // free again: for instance after a failed piece
    REQUIRE(t.is_requested(key(3, 3)));
    t.release_peer(B, 3);
    REQUIRE_FALSE(t.is_requested(key(3, 3)));
}

TEST_CASE("many peers, many blocks: the two views never drift apart", "[engine][tracker]") {
    RequestTracker t;
    std::int64_t now = 0;

    // A deterministic mix of every operation.
    for (std::uint32_t round = 0; round < 300; ++round) {
        const TrackedPeer peer = 1 + round % 7;
        const BlockKey k = key(round % 13, round % 5);
        now += 7;

        switch (round % 5) {
            case 0:
            case 1:
                static_cast<void>(t.add(peer, k, now));
                break;
            case 2:
                static_cast<void>(t.received(peer, k, now));
                break;
            case 3:
                if (round % 25 == 3) {
                    static_cast<void>(t.release_peer(peer, now));
                }
                break;
            default:
                static_cast<void>(t.expire(now, 100));
                break;
        }
        REQUIRE(t.consistent());
    }

    // The total is the sum over the peers.
    std::size_t sum = 0;
    for (TrackedPeer p = 1; p <= 7; ++p) {
        sum += t.in_flight(p);
    }
    REQUIRE(sum == t.total_in_flight());
}


TEST_CASE("copy_count and asked describe who was asked", "[engine][tracker]") {
    TrackerSettings settings;
    settings.max_copies = 3;
    RequestTracker t(settings);

    REQUIRE(t.copy_count(key(1, 0)) == 0);
    REQUIRE_FALSE(t.asked(A, key(1, 0)));

    t.add(A, key(1, 0), 0);
    t.add(B, key(1, 0), 0);
    REQUIRE(t.copy_count(key(1, 0)) == 2);
    REQUIRE(t.asked(A, key(1, 0)));
    REQUIRE(t.asked(B, key(1, 0)));
    REQUIRE_FALSE(t.asked(C, key(1, 0)));
    REQUIRE_FALSE(t.asked(A, key(1, 1)));

    t.received(A, key(1, 0), 10);
    REQUIRE(t.copy_count(key(1, 0)) == 0);
    REQUIRE_FALSE(t.asked(B, key(1, 0)));
}

TEST_CASE("forget takes back a request that was never sent", "[engine][tracker]") {
    RequestTracker t;
    t.add(A, key(2, 0), 0);
    t.add(A, key(2, 1), 0);

    REQUIRE(t.forget(A, key(2, 0)));
    REQUIRE_FALSE(t.is_requested(key(2, 0)));
    REQUIRE(t.in_flight(A) == 1);
    REQUIRE(t.total_in_flight() == 1);
    REQUIRE(t.consistent());

    // Nothing went on the wire, so no block can be "late": it is simply unsolicited.
    REQUIRE(t.received(A, key(2, 0), 5).outcome == ReceiveOutcome::unsolicited);

    // The block is free for anybody.
    REQUIRE(t.add(B, key(2, 0), 6));

    // Forgetting what was asked of somebody else, or of nobody, does nothing.
    REQUIRE_FALSE(t.forget(A, key(2, 0)));
    REQUIRE_FALSE(t.forget(C, key(9, 9)));
    REQUIRE(t.consistent());
}

TEST_CASE("forget leaves the copies other peers hold", "[engine][tracker]") {
    TrackerSettings settings;
    settings.max_copies = 2;
    RequestTracker t(settings);
    t.add(A, key(3, 0), 0);
    t.add(B, key(3, 0), 0);

    REQUIRE(t.forget(A, key(3, 0)));

    REQUIRE(t.copy_count(key(3, 0)) == 1);
    REQUIRE(t.is_requested(key(3, 0)));
    REQUIRE(t.asked(B, key(3, 0)));
    REQUIRE_FALSE(t.asked(A, key(3, 0)));
    REQUIRE(t.total_in_flight() == 1);
    REQUIRE(t.consistent());
}