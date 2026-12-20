#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "engine/availability.hpp"
#include "engine/download_view.hpp"
#include "engine/piece_picker.hpp"
#include "engine/request_tracker.hpp"
#include "support.hpp"
#include "torrent/metainfo.hpp"
#include "torrent/piece_manager.hpp"
#include "torrent/storage.hpp"
#include "util/sha1.hpp"

using mt::BlockKey;
using mt::BlockRequest;
using mt::BlockResult;
using mt::PickerSettings;
using mt::PiecePicker;
using mt::ReceiveOutcome;
using support::Bytes;

namespace {

constexpr std::uint32_t block_bytes = 16384;
using Requests = std::vector<BlockRequest>;

// A single-file torrent whose piece hashes are the real SHA-1 of `stream`.
mt::Metainfo make_meta(const Bytes& stream, std::int64_t piece_length) {
    mt::Metainfo m;
    m.name = "test";
    m.piece_length = piece_length;
    m.total_length = static_cast<std::int64_t>(stream.size());
    m.files.push_back(mt::FileEntry{"single.bin", m.total_length, 0});
    for (std::int64_t pos = 0; pos < m.total_length; pos += piece_length) {
        const std::int64_t size = std::min(piece_length, m.total_length - pos);
        m.piece_hashes.push_back(mt::sha1(
            std::span<const std::uint8_t>(stream.data() + pos, static_cast<std::size_t>(size))));
    }
    return m;
}

// Everything a download needs, real, over a temporary folder.
struct World {
    World(const std::string& name, Bytes stream_bytes, std::int64_t piece_length)
        : dir(name),
          stream(std::move(stream_bytes)),
          meta(make_meta(stream, piece_length)),
          pm(meta, mt::Storage(meta, dir.path())),
          availability(meta.piece_count()),
          view(pm, tracker, availability) {}

    support::TempDir dir;
    Bytes stream;
    mt::Metainfo meta;
    mt::PieceManager pm;
    mt::RequestTracker tracker;
    mt::Availability availability;
    mt::DownloadView view;
};

BlockKey key_of(const BlockRequest& r) {
    return BlockKey{r.piece, r.begin / block_bytes};
}

// The correct bytes of a block, a view into the world's source data.
std::span<const std::uint8_t> slice_of(const World& w, std::uint32_t piece, std::uint32_t begin,
                                       std::uint32_t length) {
    const std::size_t position = static_cast<std::size_t>(w.meta.piece_length) * piece + begin;
    return std::span<const std::uint8_t>(w.stream.data() + position, length);
}

struct Answer {
    mt::ReceiveResult tracked;
    BlockResult stored = BlockResult::invalid;
};

// What the session will do when a perfect peer answers a request: ask the tracker, and
// hand the data to PieceManager unless the tracker says it was unsolicited.
Answer answer(World& w, mt::PeerHandle peer, const BlockRequest& r, std::int64_t now) {
    Answer a;
    a.tracked = w.tracker.received(peer, key_of(r), now);
    if (a.tracked.outcome == ReceiveOutcome::unsolicited) {
        return a;
    }
    a.stored = w.pm.on_block(r.piece, r.begin, slice_of(w, r.piece, r.begin, r.length));
    return a;
}

}  // namespace

TEST_CASE("the view reports the geometry of the pieces", "[engine][view]") {
    World w("view_geometry", support::pattern(100000), 40000);  // pieces of 40000, 40000, 20000

    REQUIRE(w.view.piece_count() == 3);
    REQUIRE(w.view.verified_count() == 0);
    REQUIRE_FALSE(w.view.have_piece(0));
    REQUIRE(w.view.block_count(0) == 3);
    REQUIRE(w.view.block_count(2) == 2);
    REQUIRE(w.view.block_length(0, 0) == 16384);
    REQUIRE(w.view.block_length(0, 2) == 7232);
    REQUIRE(w.view.block_length(2, 0) == 16384);
    REQUIRE(w.view.block_length(2, 1) == 3616);
}

TEST_CASE("the view sees blocks arrive, verify and fail", "[engine][view]") {
    World w("view_blocks", support::pattern(100000), 40000);

    REQUIRE_FALSE(w.view.block_received(0, 0));

    REQUIRE(w.pm.on_block(0, 0, slice_of(w, 0, 0, 16384)) == BlockResult::accepted);
    REQUIRE(w.view.block_received(0, 0));
    REQUIRE_FALSE(w.view.block_received(0, 1));
    REQUIRE_FALSE(w.view.block_received(1, 0));

    // The piece completes and verifies: it is ours, and all its blocks count as received.
    REQUIRE(w.pm.on_block(0, 16384, slice_of(w, 0, 16384, 16384)) == BlockResult::accepted);
    REQUIRE(w.pm.on_block(0, 32768, slice_of(w, 0, 32768, 7232)) == BlockResult::piece_verified);
    REQUIRE(w.view.have_piece(0));
    REQUIRE(w.view.verified_count() == 1);
    for (std::size_t b = 0; b < 3; ++b) {
        REQUIRE(w.view.block_received(0, b));
    }

    // A piece that fails its hash starts over.
    REQUIRE(w.pm.on_block(1, 0, slice_of(w, 1, 0, 16384)) == BlockResult::accepted);
    REQUIRE(w.pm.on_block(1, 16384, slice_of(w, 1, 16384, 16384)) == BlockResult::accepted);
    const Bytes wrong(7232, 0x55);
    REQUIRE(w.pm.on_block(1, 32768, wrong) == BlockResult::piece_failed);
    REQUIRE_FALSE(w.view.have_piece(1));
    for (std::size_t b = 0; b < 3; ++b) {
        REQUIRE_FALSE(w.view.block_received(1, b));
    }

    REQUIRE_THROWS_AS(w.view.block_received(3, 0), std::out_of_range);
    REQUIRE_THROWS_AS(w.view.block_received(0, 3), std::out_of_range);
}

TEST_CASE("the view reads the tracker and the availability", "[engine][view]") {
    World w("view_tracker", support::pattern(100000), 40000);
    w.tracker.add(5, BlockKey{1, 2}, 0);

    REQUIRE(w.view.block_requested(1, 2));
    REQUIRE(w.view.block_copies(1, 2) == 1);
    REQUIRE(w.view.block_asked_of(1, 2, 5));
    REQUIRE_FALSE(w.view.block_asked_of(1, 2, 6));
    REQUIRE_FALSE(w.view.block_requested(1, 1));
    REQUIRE(w.view.block_copies(1, 1) == 0);

    REQUIRE(w.view.availability().count(0) == 0);
    w.availability.add_peer(std::vector<bool>{true, false, true});
    REQUIRE(w.view.availability().count(0) == 1);
    REQUIRE(w.view.availability().count(1) == 0);
    REQUIRE(&w.view.availability() == &w.availability);
}

TEST_CASE("a whole download from one perfect peer, through the real objects", "[engine][view]") {
    World w("view_whole", support::pattern(100000), 40000);
    const PiecePicker picker(PickerSettings{0, 0, 3});
    std::mt19937_64 rng(1);
    const std::vector<bool> all(3, true);
    w.availability.add_peer(all);

    std::int64_t now = 0;
    int rounds = 0;
    while (!w.pm.complete()) {
        REQUIRE(++rounds < 20);  // 8 blocks, 4 per round: a handful at most
        const Requests picks = picker.pick(w.view, 1, all, 4, rng);
        REQUIRE_FALSE(picks.empty());
        for (const BlockRequest& r : picks) {
            REQUIRE(w.tracker.add(1, key_of(r), now));
        }
        for (const BlockRequest& r : picks) {
            now += 10;
            static_cast<void>(answer(w, 1, r, now));
        }
    }

    REQUIRE(w.pm.verified_bytes() == 100000);
    REQUIRE(w.tracker.total_in_flight() == 0);
    REQUIRE(support::same(support::disk_bytes(w.dir.path() / "single.bin"), w.stream));
}

TEST_CASE("two peers never ask for the same block", "[engine][view]") {
    World w("view_two_peers", support::pattern(100000), 40000);
    const PiecePicker picker(PickerSettings{0, 0, 3});
    std::mt19937_64 rng(2);
    const std::vector<bool> all(3, true);
    w.availability.add_peer(all);
    w.availability.add_peer(all);

    const Requests for_1 = picker.pick(w.view, 1, all, 4, rng);
    for (const BlockRequest& r : for_1) {
        REQUIRE(w.tracker.add(1, key_of(r), 0));
    }
    const Requests for_2 = picker.pick(w.view, 2, all, 4, rng);
    for (const BlockRequest& r : for_2) {
        REQUIRE(w.tracker.add(2, key_of(r), 0));
    }

    std::set<std::pair<std::uint32_t, std::uint32_t>> blocks;
    for (const BlockRequest& r : for_1) {
        blocks.insert({r.piece, r.begin});
    }
    for (const BlockRequest& r : for_2) {
        blocks.insert({r.piece, r.begin});
    }
    REQUIRE(for_1.size() == 4);
    REQUIRE(for_2.size() == 4);
    REQUIRE(blocks.size() == 8);  // all eight blocks, none twice

    // Everything is in flight now: a third peer gets nothing (endgame is off).
    w.availability.add_peer(all);
    REQUIRE(picker.pick(w.view, 3, all, 4, rng).empty());

    for (const BlockRequest& r : for_1) {
        static_cast<void>(answer(w, 1, r, 10));
    }
    for (const BlockRequest& r : for_2) {
        static_cast<void>(answer(w, 2, r, 20));
    }
    REQUIRE(w.pm.complete());
}

TEST_CASE("endgame: duplicates are requested, cancelled and absorbed", "[engine][view]") {
    World w("view_endgame", support::pattern(32768), 32768);  // one piece, two blocks
    const PiecePicker picker(PickerSettings{0, 20, 3});
    std::mt19937_64 rng(3);
    const std::vector<bool> all(1, true);
    w.availability.add_peer(all);
    w.availability.add_peer(all);

    // Peer 1 takes both blocks. Nothing is left to ask for, and two blocks are missing.
    const Requests for_1 = picker.pick(w.view, 1, all, 2, rng);
    REQUIRE(for_1.size() == 2);
    for (const BlockRequest& r : for_1) {
        REQUIRE(w.tracker.add(1, key_of(r), 0));
    }
    REQUIRE(picker.in_endgame(w.view));

    // The tracker refuses a second copy until the session raises its limit.
    REQUIRE_FALSE(w.tracker.add(2, key_of(for_1[0]), 1));
    w.tracker.set_max_copies(picker.copies_allowed(w.view));

    const Requests for_2 = picker.pick(w.view, 2, all, 2, rng);
    REQUIRE(for_2 == for_1);
    for (const BlockRequest& r : for_2) {
        REQUIRE(w.tracker.add(2, key_of(r), 2));
    }

    // Peer 1 delivers block 0 first: peer 2 must be cancelled.
    const Answer first = answer(w, 1, for_1[0], 10);
    REQUIRE(first.tracked.outcome == ReceiveOutcome::expected);
    REQUIRE(first.tracked.cancel_to == std::vector<mt::TrackedPeer>{2});
    REQUIRE(first.stored == BlockResult::accepted);

    // Peer 2's copy of that block was already on the wire: late, and already ours.
    const Answer duplicate = answer(w, 2, for_1[0], 12);
    REQUIRE(duplicate.tracked.outcome == ReceiveOutcome::late);
    REQUIRE(duplicate.stored == BlockResult::already_have);

    // Block 1 comes from peer 2 this time, and completes the piece.
    const Answer last = answer(w, 2, for_1[1], 20);
    REQUIRE(last.tracked.outcome == ReceiveOutcome::expected);
    REQUIRE(last.tracked.cancel_to == std::vector<mt::TrackedPeer>{1});
    REQUIRE(last.stored == BlockResult::piece_verified);
    REQUIRE(w.pm.complete());
}

TEST_CASE("a failed piece is offered again", "[engine][view]") {
    World w("view_failed", support::pattern(32768), 32768);  // one piece, two blocks
    const PiecePicker picker(PickerSettings{0, 0, 3});
    std::mt19937_64 rng(4);
    const std::vector<bool> all(1, true);
    w.availability.add_peer(all);

    const Requests first = picker.pick(w.view, 1, all, 2, rng);
    REQUIRE(first == Requests{BlockRequest{0, 0, 16384}, BlockRequest{0, 16384, 16384}});
    for (const BlockRequest& r : first) {
        REQUIRE(w.tracker.add(1, key_of(r), 0));
    }

    REQUIRE(answer(w, 1, first[0], 10).stored == BlockResult::accepted);

    // The second block arrives with wrong bytes: the tracker accepts it (we did ask),
    // and the piece fails its hash.
    REQUIRE(w.tracker.received(1, key_of(first[1]), 20).outcome == ReceiveOutcome::expected);
    const Bytes bad(16384, 0x55);
    REQUIRE(w.pm.on_block(0, 16384, bad) == BlockResult::piece_failed);

    // Nothing is received and nothing is in flight: the whole piece is offered again.
    REQUIRE(w.tracker.total_in_flight() == 0);
    REQUIRE(picker.pick(w.view, 1, all, 4, rng) == first);
}