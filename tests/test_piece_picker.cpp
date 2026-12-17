#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "engine/availability.hpp"
#include "engine/piece_picker.hpp"

using mt::Availability;
using mt::BlockRequest;
using mt::PickerSettings;
using mt::PickerView;
using mt::PiecePicker;
using mt::PeerHandle;

namespace {

constexpr std::uint32_t full = 16384;

// A hand-written download state for the tests.
class FakeView : public PickerView {
public:
    explicit FakeView(std::vector<std::uint32_t> sizes)
        : sizes_(std::move(sizes)),
          verified_(sizes_.size(), false),
          received_(sizes_.size()),
          requested_(sizes_.size()),
          copies_(sizes_.size()),
          availability_(sizes_.size()) {
        for (std::size_t p = 0; p < sizes_.size(); ++p) {
            received_[p].assign(block_count(p), false);
            requested_[p].assign(block_count(p), false);
            copies_[p].assign(block_count(p), {});
        }
    }

    static FakeView uniform(std::size_t pieces, std::size_t blocks) {
        return FakeView(std::vector<std::uint32_t>(pieces, static_cast<std::uint32_t>(blocks) * full));
    }

    std::size_t piece_count() const override { return sizes_.size(); }
    std::size_t verified_count() const override {
        return static_cast<std::size_t>(std::count(verified_.begin(), verified_.end(), true));
    }
    bool have_piece(std::size_t p) const override { return verified_[p]; }
    std::size_t block_count(std::size_t p) const override { return (sizes_[p] + full - 1) / full; }
    std::uint32_t block_length(std::size_t p, std::size_t b) const override {
        const std::uint32_t begin = static_cast<std::uint32_t>(b) * full;
        return std::min<std::uint32_t>(full, sizes_[p] - begin);
    }
    bool block_received(std::size_t p, std::size_t b) const override { return received_[p][b]; }
    bool block_requested(std::size_t p, std::size_t b) const override { return requested_[p][b]; }
    std::size_t block_copies(std::size_t p, std::size_t b) const override {
        return copies_[p][b].size();
    }
    bool block_asked_of(std::size_t p, std::size_t b, mt::PeerHandle peer) const override {
        const auto& who = copies_[p][b];
        return std::find(who.begin(), who.end(), peer) != who.end();
    }
    const Availability& availability() const override { return availability_; }

    void verify(std::size_t p) { verified_[p] = true; }
    void receive(std::size_t p, std::initializer_list<std::size_t> blocks) {
        for (const std::size_t b : blocks) {
            received_[p][b] = true;
        }
    }
    void request(std::size_t p, std::initializer_list<std::size_t> blocks, mt::PeerHandle peer = 100) {
        for (const std::size_t b : blocks) {
            requested_[p][b] = true;
            copies_[p][b].push_back(peer);
        }
    }
    void mark_requested(const std::vector<BlockRequest>& requests, mt::PeerHandle peer = 100) {
        for (const BlockRequest& r : requests) {
            requested_[r.piece][r.begin / full].operator=(true);
            copies_[r.piece][r.begin / full].push_back(peer);
        }
    }
    void add_peer(const std::vector<bool>& pieces) { availability_.add_peer(pieces); }
    void set_counts(const std::vector<std::uint32_t>& counts) {
        const std::uint32_t most = *std::max_element(counts.begin(), counts.end());
        for (std::uint32_t k = 0; k < most; ++k) {
            std::vector<bool> peer(counts.size(), false);
            for (std::size_t p = 0; p < counts.size(); ++p) {
                peer[p] = counts[p] > k;
            }
            availability_.add_peer(peer);
        }
    }

private:
    std::vector<std::uint32_t> sizes_;
    std::vector<bool> verified_;
    std::vector<std::vector<bool>> received_;
    std::vector<std::vector<bool>> requested_;
    std::vector<std::vector<std::vector<mt::PeerHandle>>> copies_;
    Availability availability_;
};

std::vector<bool> set_of(const std::vector<int>& flags) {
    std::vector<bool> out;
    for (const int flag : flags) {
        out.push_back(flag != 0);
    }
    return out;
}

using Requests = std::vector<BlockRequest>;

BlockRequest req(std::uint32_t piece, std::uint32_t block, std::uint32_t length = full) {
    return BlockRequest{piece, block * full, length};
}

PiecePicker rarest_first() {
    return PiecePicker(PickerSettings{0, 0, 3});  // no random start, endgame off
}

// The old tests do not care which peer asks.
Requests pick_for(const PiecePicker& picker, const PickerView& view, const std::vector<bool>& peer,
                  std::size_t depth, std::mt19937_64& rng) {
    return picker.pick(view, /*peer=*/1, peer, depth, rng);
}

}  // namespace

TEST_CASE("exercise 1 (a): started pieces first, then the rarest new piece", "[engine][picker]") {
    FakeView view = FakeView::uniform(6, 4);
    view.verify(0);
    view.receive(1, {0, 1});
    view.receive(3, {2});
    view.request(3, {3});
    view.set_counts({3, 2, 1, 4, 2, 0});

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, set_of({0, 1, 1, 1, 1, 0}), 6, rng);

    REQUIRE(got == Requests{req(1, 2), req(1, 3), req(3, 0), req(3, 1), req(2, 0), req(2, 1)});
}

TEST_CASE("exercise 1 (b): blocks in flight to someone else are skipped", "[engine][picker]") {
    FakeView view = FakeView::uniform(6, 4);
    view.verify(0);
    view.receive(1, {0, 1});
    view.request(1, {2, 3});
    view.receive(3, {2});
    view.request(3, {3});
    view.set_counts({3, 2, 1, 4, 2, 0});

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, set_of({0, 1, 1, 1, 1, 0}), 6, rng);

    REQUIRE(got == Requests{req(3, 0), req(3, 1), req(2, 0), req(2, 1), req(2, 2), req(2, 3)});
}

TEST_CASE("the more progressed started piece comes first, then the lower index",
          "[engine][picker]") {
    FakeView view = FakeView::uniform(4, 4);
    view.receive(0, {0});
    view.receive(2, {0, 1, 2});
    view.receive(3, {0});
    view.set_counts({1, 1, 1, 1});

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, set_of({1, 1, 1, 1}), 5, rng);

    REQUIRE(got == Requests{req(2, 3), req(0, 1), req(0, 2), req(0, 3), req(3, 1)});
}

TEST_CASE("exercise 3: the last block of a piece is shorter", "[engine][picker]") {
    FakeView view(std::vector<std::uint32_t>(10, 40000));
    view.set_counts({1, 1, 1, 1, 1, 1, 1, 1, 1, 1});

    std::vector<bool> only_7_and_8(10, false);
    only_7_and_8[7] = true;
    only_7_and_8[8] = true;

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, only_7_and_8, 5, rng);

    REQUIRE(got.size() == 5);
    const std::uint32_t first = got[0].piece;
    const std::uint32_t second = (first == 7) ? 8 : 7;
    REQUIRE(got == Requests{BlockRequest{first, 0, 16384}, BlockRequest{first, 16384, 16384},
                            BlockRequest{first, 32768, 7232}, BlockRequest{second, 0, 16384},
                            BlockRequest{second, 16384, 16384}});
}

TEST_CASE("exercise 4: two peers share a piece without sharing a block", "[engine][picker]") {
    FakeView view = FakeView::uniform(6, 8);
    view.set_counts({0, 0, 0, 0, 0, 2});

    std::vector<bool> has_5(6, false);
    has_5[5] = true;

    std::mt19937_64 rng(1);
    const Requests for_a = pick_for(rarest_first(), view, has_5, 4, rng);
    REQUIRE(for_a == Requests{req(5, 0), req(5, 1), req(5, 2), req(5, 3)});

    view.mark_requested(for_a, 1);
    const Requests for_b = pick_for(rarest_first(), view, has_5, 4, rng);
    REQUIRE(for_b == Requests{req(5, 4), req(5, 5), req(5, 6), req(5, 7)});

    view.mark_requested(for_b, 2);
    REQUIRE(pick_for(rarest_first(), view, has_5, 4, rng).empty());
}

TEST_CASE("rarest first among new pieces", "[engine][picker]") {
    FakeView view = FakeView::uniform(6, 2);
    view.set_counts({5, 3, 1, 3, 9, 4});

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, set_of({1, 1, 1, 1, 1, 1}), 6, rng);

    REQUIRE(got.size() == 6);
    REQUIRE(got[0] == req(2, 0));
    REQUIRE(got[1] == req(2, 1));
    const std::set<std::uint32_t> middle = {got[2].piece, got[4].piece};
    REQUIRE(middle == std::set<std::uint32_t>{1, 3});
    REQUIRE(got[2].piece == got[3].piece);
    REQUIRE(got[4].piece == got[5].piece);
}

TEST_CASE("ties are broken at random: every tied piece gets its turn", "[engine][picker]") {
    FakeView view = FakeView::uniform(4, 1);
    view.set_counts({2, 2, 2, 2});

    std::map<std::uint32_t, int> first_choice;
    std::mt19937_64 rng(12345);
    for (int round = 0; round < 400; ++round) {
        const Requests got = pick_for(rarest_first(), view, set_of({1, 1, 1, 1}), 1, rng);
        REQUIRE(got.size() == 1);
        ++first_choice[got[0].piece];
    }

    REQUIRE(first_choice.size() == 4);
    for (const auto& entry : first_choice) {
        REQUIRE(entry.second > 50);
        REQUIRE(entry.second < 160);
    }
}

TEST_CASE("exercise 2: random while we have few pieces, then rarest first", "[engine][picker]") {
    SECTION("below the threshold: any candidate can be chosen") {
        FakeView view = FakeView::uniform(6, 1);
        view.verify(0);
        view.verify(1);
        view.set_counts({5, 5, 1, 3, 3, 9});

        const PiecePicker picker(PickerSettings{4});
        const std::vector<bool> peer = set_of({0, 0, 1, 1, 1, 1});

        std::set<std::uint32_t> chosen;
        std::mt19937_64 rng(777);
        for (int round = 0; round < 400; ++round) {
            chosen.insert(pick_for(picker, view, peer, 1, rng).at(0).piece);
        }
        REQUIRE(chosen == std::set<std::uint32_t>{2, 3, 4, 5});
    }

    SECTION("at the threshold: the rarest piece") {
        FakeView view = FakeView::uniform(6, 1);
        view.verify(0);
        view.verify(1);
        view.set_counts({5, 5, 1, 3, 3, 9});

        const PiecePicker picker(PickerSettings{2});
        const std::vector<bool> peer = set_of({0, 0, 1, 1, 1, 1});

        std::mt19937_64 rng(777);
        for (int round = 0; round < 50; ++round) {
            REQUIRE(pick_for(picker, view, peer, 1, rng).at(0) == req(2, 0));
        }
    }
}

TEST_CASE("pieces the peer does not have, or we do, are never chosen", "[engine][picker]") {
    FakeView view = FakeView::uniform(5, 2);
    view.verify(1);
    view.set_counts({1, 1, 1, 1, 1});

    const std::vector<bool> peer = set_of({1, 1, 0, 1, 0});

    std::mt19937_64 rng(5);
    const Requests got = pick_for(rarest_first(), view, peer, 100, rng);

    REQUIRE(got.size() == 4);
    for (const BlockRequest& r : got) {
        REQUIRE((r.piece == 0 || r.piece == 3));
    }
}

TEST_CASE("the depth is a limit, and the result may be shorter", "[engine][picker]") {
    FakeView view = FakeView::uniform(3, 4);
    view.set_counts({1, 1, 1});
    const std::vector<bool> all = set_of({1, 1, 1});
    std::mt19937_64 rng(1);

    REQUIRE(pick_for(rarest_first(), view, all, 0, rng).empty());
    REQUIRE(pick_for(rarest_first(), view, all, 1, rng).size() == 1);
    REQUIRE(pick_for(rarest_first(), view, all, 7, rng).size() == 7);
    REQUIRE(pick_for(rarest_first(), view, all, 12, rng).size() == 12);
    REQUIRE(pick_for(rarest_first(), view, all, 13, rng).size() == 12);
    REQUIRE(pick_for(rarest_first(), view, all, 1000, rng).size() == 12);
}

TEST_CASE("exercise 5: four situations with nothing to request", "[engine][picker]") {
    std::mt19937_64 rng(1);

    SECTION("the peer has only pieces we already have") {
        FakeView view = FakeView::uniform(3, 2);
        view.verify(0);
        view.set_counts({1, 1, 1});
        REQUIRE(pick_for(rarest_first(), view, set_of({1, 0, 0}), 8, rng).empty());
    }
    SECTION("the peer has no pieces at all") {
        FakeView view = FakeView::uniform(3, 2);
        view.set_counts({1, 1, 1});
        REQUIRE(pick_for(rarest_first(), view, set_of({0, 0, 0}), 8, rng).empty());
    }
    SECTION("everything the peer has is received or in flight") {
        FakeView view = FakeView::uniform(2, 2);
        view.receive(0, {0});
        view.request(0, {1});
        view.request(1, {0, 1});
        view.set_counts({1, 1});
        REQUIRE(pick_for(rarest_first(), view, set_of({1, 1}), 8, rng).empty());
    }
    SECTION("we have everything") {
        FakeView view = FakeView::uniform(3, 2);
        view.verify(0);
        view.verify(1);
        view.verify(2);
        view.set_counts({1, 1, 1});
        REQUIRE(pick_for(rarest_first(), view, set_of({1, 1, 1}), 8, rng).empty());
    }
}

TEST_CASE("a started piece the peer lacks is skipped, not blocked on", "[engine][picker]") {
    FakeView view = FakeView::uniform(3, 2);
    view.receive(0, {0});
    view.set_counts({1, 1, 1});

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, set_of({0, 1, 1}), 2, rng);

    REQUIRE(got.size() == 2);
    REQUIRE(got[0].piece == got[1].piece);
    REQUIRE(got[0].piece != 0);
}

TEST_CASE("a piece nobody has is not requested even if the peer claims it", "[engine][picker]") {
    FakeView view = FakeView::uniform(3, 1);
    view.set_counts({1, 1, 0});

    std::mt19937_64 rng(1);
    const Requests got = pick_for(rarest_first(), view, set_of({0, 0, 1}), 5, rng);

    REQUIRE(got.empty());
}

TEST_CASE("the same inputs and seed give the same choice", "[engine][picker]") {
    FakeView view = FakeView::uniform(20, 4);
    view.set_counts(std::vector<std::uint32_t>(20, 3));
    const std::vector<bool> all(20, true);

    std::mt19937_64 first(2024);
    std::mt19937_64 second(2024);
    REQUIRE(pick_for(rarest_first(), view, all, 30, first) ==
            pick_for(rarest_first(), view, all, 30, second));
}

TEST_CASE("a peer set of the wrong size is a programming error", "[engine][picker]") {
    FakeView view = FakeView::uniform(4, 2);
    std::mt19937_64 rng(1);

    REQUIRE_THROWS_AS(pick_for(rarest_first(), view, set_of({1, 1, 1}), 4, rng),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(pick_for(rarest_first(), view, set_of({1, 1, 1, 1, 1}), 4, rng),
                      std::invalid_argument);
}

TEST_CASE("a big torrent is picked quickly", "[engine][picker]") {
    constexpr std::size_t pieces = 20000;
    FakeView view = FakeView::uniform(pieces, 16);
    view.set_counts(std::vector<std::uint32_t>(pieces, 2));
    const std::vector<bool> all(pieces, true);

    std::mt19937_64 rng(3);
    const Requests got = pick_for(rarest_first(), view, all, 64, rng);

    REQUIRE(got.size() == 64);
    REQUIRE(got[0].piece == got[15].piece);
    REQUIRE(got[16].piece == got[31].piece);
    REQUIRE(got[0].piece != got[16].piece);
}



// ---------------------------------------------------------------------------
// Endgame (8.4)
// ---------------------------------------------------------------------------

namespace {

PiecePicker endgame_picker(std::size_t endgame_blocks = 20, std::size_t copies = 3) {
    return PiecePicker(PickerSettings{0, endgame_blocks, copies});
}

}  // namespace

TEST_CASE("exercise 1: when endgame starts", "[engine][picker][endgame]") {
    SECTION("30 blocks remain, all in flight: too many") {
        FakeView view = FakeView::uniform(2, 15);  // 30 blocks
        view.request(0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14}, 1);
        view.request(1, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14}, 2);
        REQUIRE_FALSE(endgame_picker(20).in_endgame(view));
    }
    SECTION("18 blocks remain, 5 of them not yet requested: not yet") {
        FakeView view = FakeView::uniform(2, 9);  // 18 blocks
        view.request(0, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 1);
        view.request(1, {0, 1, 2, 3}, 2);  // 5 blocks of piece 1 are untouched
        REQUIRE_FALSE(endgame_picker(20).in_endgame(view));
    }
    SECTION("18 blocks remain, all in flight: endgame") {
        FakeView view = FakeView::uniform(2, 9);
        view.request(0, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 1);
        view.request(1, {0, 1, 2, 3, 4, 5, 6, 7, 8}, 2);
        REQUIRE(endgame_picker(20).in_endgame(view));
    }
    SECTION("blocks we already have do not count as missing") {
        FakeView view = FakeView::uniform(2, 20);  // 40 blocks
        view.receive(0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19});
        view.request(1, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}, 1);
        REQUIRE(endgame_picker(20).in_endgame(view));  // exactly 20 missing: the limit is inclusive
        REQUIRE_FALSE(endgame_picker(19).in_endgame(view));
    }
    SECTION("verified pieces do not count either") {
        FakeView view = FakeView::uniform(3, 4);
        view.verify(0);
        view.verify(1);
        view.request(2, {0, 1, 2, 3}, 1);
        REQUIRE(endgame_picker(20).in_endgame(view));
    }
    SECTION("nothing is missing: the download is complete, not in endgame") {
        FakeView view = FakeView::uniform(2, 4);
        view.verify(0);
        view.verify(1);
        REQUIRE_FALSE(endgame_picker(20).in_endgame(view));
    }
    SECTION("endgame_blocks = 0 switches it off") {
        FakeView view = FakeView::uniform(1, 2);
        view.request(0, {0, 1}, 1);
        REQUIRE_FALSE(endgame_picker(0).in_endgame(view));
    }
}

TEST_CASE("copies_allowed follows the endgame state", "[engine][picker][endgame]") {
    FakeView view = FakeView::uniform(1, 2);
    view.request(0, {0}, 1);
    REQUIRE(endgame_picker(20, 3).copies_allowed(view) == 1);  // block 1 is still unrequested

    view.request(0, {1}, 1);
    REQUIRE(endgame_picker(20, 3).copies_allowed(view) == 3);
    REQUIRE(endgame_picker(20, 4).copies_allowed(view) == 4);
}

TEST_CASE("exercise 2: which blocks D and A get in endgame", "[engine][picker][endgame]") {
    // Blocks w, x, y, z are blocks 0..3 of the only piece.
    FakeView view = FakeView::uniform(1, 4);
    view.set_counts({4});
    const PeerHandle A = 1, B = 2, C = 3, D = 4;
    view.request(0, {0}, A);        // w: A
    view.request(0, {1}, A);        // x: A and B
    view.request(0, {1}, B);
    view.request(0, {2}, B);        // y: B
    view.request(0, {3}, C);        // z: C

    const PiecePicker picker = endgame_picker();
    REQUIRE(picker.in_endgame(view));

    std::mt19937_64 rng(1);
    const std::vector<bool> all(1, true);

    // D has no requests: the blocks with the fewest copies first (w, y, z), x last.
    const Requests for_d = picker.pick(view, D, all, 3, rng);
    REQUIRE(for_d == Requests{req(0, 0), req(0, 2), req(0, 3)});

    // The tracker records D's three requests.
    view.request(0, {0}, D);
    view.request(0, {2}, D);
    view.request(0, {3}, D);

    // A already holds w and x: only y and z are left for it, and the third slot stays empty.
    const Requests for_a = picker.pick(view, A, all, 3, rng);
    REQUIRE(for_a == Requests{req(0, 2), req(0, 3)});
}

TEST_CASE("the copy limit is respected in endgame", "[engine][picker][endgame]") {
    FakeView view = FakeView::uniform(1, 2);
    view.set_counts({4});
    view.request(0, {0}, 1);
    view.request(0, {0}, 2);
    view.request(0, {0}, 3);  // block 0: three copies, the limit
    view.request(0, {1}, 1);  // block 1: one copy

    const PiecePicker picker = endgame_picker(20, 3);
    std::mt19937_64 rng(1);

    // Peer 4 may have block 1 (one copy) but not block 0 (three copies).
    REQUIRE(picker.pick(view, 4, std::vector<bool>(1, true), 5, rng) == Requests{req(0, 1)});

    // With a limit of 4, block 0 is allowed again, after block 1 (fewest copies first).
    REQUIRE(endgame_picker(20, 4).pick(view, 4, std::vector<bool>(1, true), 5, rng) ==
            Requests{req(0, 1), req(0, 0)});
}

TEST_CASE("a peer is never asked twice for the same block", "[engine][picker][endgame]") {
    FakeView view = FakeView::uniform(1, 3);
    view.set_counts({3});
    view.request(0, {0, 1, 2}, 1);  // peer 1 holds everything

    std::mt19937_64 rng(1);
    REQUIRE(endgame_picker().pick(view, 1, std::vector<bool>(1, true), 5, rng).empty());
    REQUIRE(endgame_picker().pick(view, 2, std::vector<bool>(1, true), 5, rng).size() == 3);
}

TEST_CASE("endgame only offers pieces the peer has", "[engine][picker][endgame]") {
    FakeView view = FakeView::uniform(2, 2);
    view.set_counts({2, 2});
    view.request(0, {0, 1}, 1);
    view.request(1, {0, 1}, 1);

    std::mt19937_64 rng(1);
    const Requests got = endgame_picker().pick(view, 2, set_of({0, 1}), 10, rng);

    REQUIRE(got == Requests{req(1, 0), req(1, 1)});
}

TEST_CASE("the fewest copies come first, then piece and block", "[engine][picker][endgame]") {
    FakeView view = FakeView::uniform(2, 2);  // blocks: (0,0) (0,1) (1,0) (1,1)
    view.set_counts({3, 3});
    view.request(0, {0}, 1);
    view.request(0, {0}, 2);  // (0,0): 2 copies
    view.request(0, {1}, 1);  // (0,1): 1 copy
    view.request(1, {0}, 1);  // (1,0): 1 copy
    view.request(1, {1}, 1);
    view.request(1, {1}, 2);  // (1,1): 2 copies

    std::mt19937_64 rng(1);
    const Requests got = endgame_picker().pick(view, 3, std::vector<bool>(2, true), 4, rng);

    REQUIRE(got == Requests{req(0, 1), req(1, 0), req(0, 0), req(1, 1)});
}

TEST_CASE("outside endgame the picker still never returns blocks in flight", "[engine][picker][endgame]") {
    // One block is still unrequested, so this is not endgame.
    FakeView view = FakeView::uniform(1, 3);
    view.set_counts({2});
    view.request(0, {0, 1}, 1);

    std::mt19937_64 rng(1);
    REQUIRE(endgame_picker().pick(view, 2, std::vector<bool>(1, true), 5, rng) == Requests{req(0, 2)});
}

TEST_CASE("exercise 5: a peer leaves, and the block it shared is offered again", "[engine][picker][endgame]") {
    // Block x is in flight to A (1) and B (2). A disconnects: only B's copy is left.
    FakeView view = FakeView::uniform(1, 1);
    view.set_counts({3});
    view.request(0, {0}, 2);  // after the release, only B holds it

    std::mt19937_64 rng(1);
    const PiecePicker picker = endgame_picker();

    REQUIRE(picker.in_endgame(view));
    REQUIRE(picker.pick(view, 3, std::vector<bool>(1, true), 2, rng) == Requests{req(0, 0)});  // a new helper
    REQUIRE(picker.pick(view, 2, std::vector<bool>(1, true), 2, rng).empty());                   // not B again
}

TEST_CASE("the endgame waste is bounded by the settings", "[engine][picker][endgame]") {
    // 20 blocks missing, all in flight to peer 1. Ten more peers ask for as many as they like.
    FakeView view = FakeView::uniform(1, 20);
    view.set_counts({12});
    for (std::size_t b = 0; b < 20; ++b) {
        view.request(0, {b}, 1);
    }

    const PiecePicker picker = endgame_picker(20, 3);
    std::mt19937_64 rng(1);

    std::size_t duplicates = 0;
    for (mt::PeerHandle peer = 2; peer <= 11; ++peer) {
        const Requests got = picker.pick(view, peer, std::vector<bool>(1, true), 100, rng);
        duplicates += got.size();
        for (const BlockRequest& r : got) {
            view.request(0, {r.begin / full}, peer);
        }
    }

    // 20 blocks x (3 copies - 1 original) = 40 duplicate requests, and not one more.
    REQUIRE(duplicates == 40);
}