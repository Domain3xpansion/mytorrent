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

namespace {

constexpr std::uint32_t full = 16384;

// A hand-written download state for the tests.
class FakeView : public PickerView {
public:
    // `sizes[p]` is the size of piece p in bytes.
    explicit FakeView(std::vector<std::uint32_t> sizes)
        : sizes_(std::move(sizes)),
          verified_(sizes_.size(), false),
          received_(sizes_.size()),
          requested_(sizes_.size()),
          availability_(sizes_.size()) {
        for (std::size_t p = 0; p < sizes_.size(); ++p) {
            received_[p].assign(block_count(p), false);
            requested_[p].assign(block_count(p), false);
        }
    }

    // A torrent of `pieces` pieces of `blocks` full blocks each.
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
    const Availability& availability() const override { return availability_; }

    // ---- setting the scene ----
    void verify(std::size_t p) { verified_[p] = true; }
    void receive(std::size_t p, std::initializer_list<std::size_t> blocks) {
        for (const std::size_t b : blocks) {
            received_[p][b] = true;
        }
    }
    void request(std::size_t p, std::initializer_list<std::size_t> blocks) {
        for (const std::size_t b : blocks) {
            requested_[p][b] = true;
        }
    }
    void mark_requested(const std::vector<BlockRequest>& requests) {
        for (const BlockRequest& r : requests) {
            requested_[r.piece][r.begin / full] = true;
        }
    }
    void add_peer(const std::vector<bool>& pieces) { availability_.add_peer(pieces); }
    void set_counts(const std::vector<std::uint32_t>& counts) {
        // Build the counts with peers: peer k has every piece whose count is above k.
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

// Settings that always use rarest-first, with a fixed seed.
PiecePicker rarest_first() {
    return PiecePicker(PickerSettings{0});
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
    const Requests got = rarest_first().pick(view, set_of({0, 1, 1, 1, 1, 0}), 6, rng);

    REQUIRE(got == Requests{req(1, 2), req(1, 3), req(3, 0), req(3, 1), req(2, 0), req(2, 1)});
}

TEST_CASE("exercise 1 (b): blocks in flight to someone else are skipped", "[engine][picker]") {
    FakeView view = FakeView::uniform(6, 4);
    view.verify(0);
    view.receive(1, {0, 1});
    view.request(1, {2, 3});  // in flight to another peer
    view.receive(3, {2});
    view.request(3, {3});
    view.set_counts({3, 2, 1, 4, 2, 0});

    std::mt19937_64 rng(1);
    const Requests got = rarest_first().pick(view, set_of({0, 1, 1, 1, 1, 0}), 6, rng);

    REQUIRE(got == Requests{req(3, 0), req(3, 1), req(2, 0), req(2, 1), req(2, 2), req(2, 3)});
}

TEST_CASE("the more progressed started piece comes first, then the lower index",
          "[engine][picker]") {
    FakeView view = FakeView::uniform(4, 4);
    view.receive(0, {0});         // 1 received
    view.receive(2, {0, 1, 2});   // 3 received
    view.receive(3, {0});         // 1 received
    view.set_counts({1, 1, 1, 1});

    std::mt19937_64 rng(1);
    const Requests got = rarest_first().pick(view, set_of({1, 1, 1, 1}), 5, rng);

    // Piece 2 (3 received), then 0 and 3 (1 each, lower index first).
    REQUIRE(got == Requests{req(2, 3), req(0, 1), req(0, 2), req(0, 3), req(3, 1)});
}

TEST_CASE("exercise 3: the last block of a piece is shorter", "[engine][picker]") {
    FakeView view(std::vector<std::uint32_t>(10, 40000));  // pieces of 40000 bytes
    view.set_counts({1, 1, 1, 1, 1, 1, 1, 1, 1, 1});

    std::vector<bool> only_7_and_8(10, false);
    only_7_and_8[7] = true;
    only_7_and_8[8] = true;

    std::mt19937_64 rng(1);
    const Requests got = rarest_first().pick(view, only_7_and_8, 5, rng);

    // The tie between pieces 7 and 8 is broken at random: whichever comes first, its three
    // blocks are 16384, 16384 and 7232 long, and the second piece starts at begin 0.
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
    const Requests for_a = rarest_first().pick(view, has_5, 4, rng);
    REQUIRE(for_a == Requests{req(5, 0), req(5, 1), req(5, 2), req(5, 3)});

    view.mark_requested(for_a);  // what the tracker would do
    const Requests for_b = rarest_first().pick(view, has_5, 4, rng);
    REQUIRE(for_b == Requests{req(5, 4), req(5, 5), req(5, 6), req(5, 7)});

    view.mark_requested(for_b);
    REQUIRE(rarest_first().pick(view, has_5, 4, rng).empty());  // everything is in flight
}

TEST_CASE("rarest first among new pieces", "[engine][picker]") {
    FakeView view = FakeView::uniform(6, 2);
    view.set_counts({5, 3, 1, 3, 9, 4});

    std::mt19937_64 rng(1);
    const Requests got = rarest_first().pick(view, set_of({1, 1, 1, 1, 1, 1}), 6, rng);

    // Piece 2 (count 1), then 1 and 3 (count 3, in random order), then 5 (count 4).
    REQUIRE(got.size() == 6);
    REQUIRE(got[0] == req(2, 0));
    REQUIRE(got[1] == req(2, 1));
    const std::set<std::uint32_t> middle = {got[2].piece, got[4].piece};
    REQUIRE(middle == std::set<std::uint32_t>{1, 3});
    REQUIRE(got[2].piece == got[3].piece);  // a piece's blocks stay together
    REQUIRE(got[4].piece == got[5].piece);
}

TEST_CASE("ties are broken at random: every tied piece gets its turn", "[engine][picker]") {
    FakeView view = FakeView::uniform(4, 1);
    view.set_counts({2, 2, 2, 2});

    std::map<std::uint32_t, int> first_choice;
    std::mt19937_64 rng(12345);
    for (int round = 0; round < 400; ++round) {
        const Requests got = rarest_first().pick(view, set_of({1, 1, 1, 1}), 1, rng);
        REQUIRE(got.size() == 1);
        ++first_choice[got[0].piece];
    }

    // Four equal pieces, 400 rounds: each is expected about 100 times. The limits are
    // wide enough to be certain, and narrow enough to notice a picker that always
    // takes the first one.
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
        view.verify(1);  // 2 verified, the threshold is 4
        view.set_counts({5, 5, 1, 3, 3, 9});

        const PiecePicker picker(PickerSettings{4});
        const std::vector<bool> peer = set_of({0, 0, 1, 1, 1, 1});

        std::set<std::uint32_t> chosen;
        std::mt19937_64 rng(777);
        for (int round = 0; round < 400; ++round) {
            chosen.insert(picker.pick(view, peer, 1, rng).at(0).piece);
        }
        // Piece 5 (count 9) too: the choice is random, not rarest.
        REQUIRE(chosen == std::set<std::uint32_t>{2, 3, 4, 5});
    }

    SECTION("at the threshold: the rarest piece") {
        FakeView view = FakeView::uniform(6, 1);
        view.verify(0);
        view.verify(1);
        view.set_counts({5, 5, 1, 3, 3, 9});

        const PiecePicker picker(PickerSettings{2});  // 2 verified: the threshold is reached
        const std::vector<bool> peer = set_of({0, 0, 1, 1, 1, 1});

        std::mt19937_64 rng(777);
        for (int round = 0; round < 50; ++round) {
            REQUIRE(picker.pick(view, peer, 1, rng).at(0) == req(2, 0));
        }
    }
}

TEST_CASE("pieces the peer does not have, or we do, are never chosen", "[engine][picker]") {
    FakeView view = FakeView::uniform(5, 2);
    view.verify(1);
    view.set_counts({1, 1, 1, 1, 1});

    const std::vector<bool> peer = set_of({1, 1, 0, 1, 0});  // it has 0, 1, 3

    std::mt19937_64 rng(5);
    const Requests got = rarest_first().pick(view, peer, 100, rng);

    REQUIRE(got.size() == 4);  // pieces 0 and 3: two blocks each
    for (const BlockRequest& r : got) {
        REQUIRE((r.piece == 0 || r.piece == 3));
    }
}

TEST_CASE("the depth is a limit, and the result may be shorter", "[engine][picker]") {
    FakeView view = FakeView::uniform(3, 4);
    view.set_counts({1, 1, 1});
    const std::vector<bool> all = set_of({1, 1, 1});
    std::mt19937_64 rng(1);

    REQUIRE(rarest_first().pick(view, all, 0, rng).empty());
    REQUIRE(rarest_first().pick(view, all, 1, rng).size() == 1);
    REQUIRE(rarest_first().pick(view, all, 7, rng).size() == 7);
    REQUIRE(rarest_first().pick(view, all, 12, rng).size() == 12);
    REQUIRE(rarest_first().pick(view, all, 13, rng).size() == 12);   // only 12 blocks exist
    REQUIRE(rarest_first().pick(view, all, 1000, rng).size() == 12);
}

TEST_CASE("exercise 5: four situations with nothing to request", "[engine][picker]") {
    std::mt19937_64 rng(1);

    SECTION("the peer has only pieces we already have") {
        FakeView view = FakeView::uniform(3, 2);
        view.verify(0);
        view.set_counts({1, 1, 1});
        REQUIRE(rarest_first().pick(view, set_of({1, 0, 0}), 8, rng).empty());
    }
    SECTION("the peer has no pieces at all") {
        FakeView view = FakeView::uniform(3, 2);
        view.set_counts({1, 1, 1});
        REQUIRE(rarest_first().pick(view, set_of({0, 0, 0}), 8, rng).empty());
    }
    SECTION("everything the peer has is received or in flight") {
        FakeView view = FakeView::uniform(2, 2);
        view.receive(0, {0});
        view.request(0, {1});
        view.request(1, {0, 1});
        view.set_counts({1, 1});
        REQUIRE(rarest_first().pick(view, set_of({1, 1}), 8, rng).empty());
    }
    SECTION("we have everything") {
        FakeView view = FakeView::uniform(3, 2);
        view.verify(0);
        view.verify(1);
        view.verify(2);
        view.set_counts({1, 1, 1});
        REQUIRE(rarest_first().pick(view, set_of({1, 1, 1}), 8, rng).empty());
    }
}

TEST_CASE("a started piece the peer lacks is skipped, not blocked on", "[engine][picker]") {
    FakeView view = FakeView::uniform(3, 2);
    view.receive(0, {0});  // started, but this peer does not have piece 0
    view.set_counts({1, 1, 1});

    std::mt19937_64 rng(1);
    const Requests got = rarest_first().pick(view, set_of({0, 1, 1}), 2, rng);

    REQUIRE(got.size() == 2);
    REQUIRE(got[0].piece == got[1].piece);
    REQUIRE(got[0].piece != 0);
}

TEST_CASE("a piece nobody has is not requested even if the peer claims it", "[engine][picker]") {
    // The peer's set says piece 2, but the availability counts do not include this peer
    // yet: with count 0 the piece is not a candidate among the NEW pieces.
    FakeView view = FakeView::uniform(3, 1);
    view.set_counts({1, 1, 0});

    std::mt19937_64 rng(1);
    const Requests got = rarest_first().pick(view, set_of({0, 0, 1}), 5, rng);

    REQUIRE(got.empty());
}

TEST_CASE("the same inputs and seed give the same choice", "[engine][picker]") {
    FakeView view = FakeView::uniform(20, 4);
    view.set_counts(std::vector<std::uint32_t>(20, 3));
    const std::vector<bool> all(20, true);

    std::mt19937_64 first(2024);
    std::mt19937_64 second(2024);
    REQUIRE(rarest_first().pick(view, all, 30, first) == rarest_first().pick(view, all, 30, second));
}

TEST_CASE("a peer set of the wrong size is a programming error", "[engine][picker]") {
    FakeView view = FakeView::uniform(4, 2);
    std::mt19937_64 rng(1);

    REQUIRE_THROWS_AS(rarest_first().pick(view, set_of({1, 1, 1}), 4, rng), std::invalid_argument);
    REQUIRE_THROWS_AS(rarest_first().pick(view, set_of({1, 1, 1, 1, 1}), 4, rng),
                      std::invalid_argument);
}

TEST_CASE("a big torrent is picked quickly", "[engine][picker]") {
    constexpr std::size_t pieces = 20000;
    FakeView view = FakeView::uniform(pieces, 16);
    view.set_counts(std::vector<std::uint32_t>(pieces, 2));
    const std::vector<bool> all(pieces, true);

    std::mt19937_64 rng(3);
    const Requests got = rarest_first().pick(view, all, 64, rng);

    REQUIRE(got.size() == 64);
    REQUIRE(got[0].piece == got[15].piece);  // 16 blocks of a piece, then the next piece
    REQUIRE(got[16].piece == got[31].piece);
    REQUIRE(got[0].piece != got[16].piece);
}