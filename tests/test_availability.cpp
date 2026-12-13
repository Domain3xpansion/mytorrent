#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "engine/availability.hpp"

using mt::Availability;

namespace {

using Pieces = std::vector<std::size_t>;

// "1 1 0 1 0 1" as a peer's set.
std::vector<bool> set_of(const std::vector<int>& flags) {
    std::vector<bool> out;
    for (const int flag : flags) {
        out.push_back(flag != 0);
    }
    return out;
}

std::vector<std::uint32_t> counts_of(const Availability& a) {
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < a.piece_count(); ++i) {
        out.push_back(a.count(i));
    }
    return out;
}

// The three peers of the paper exercise.
const std::vector<bool> peer_a = set_of({1, 1, 0, 1, 0, 1});
const std::vector<bool> peer_b = set_of({1, 0, 0, 1, 1, 1});
const std::vector<bool> peer_c = set_of({0, 1, 0, 1, 0, 1});

}  // namespace

TEST_CASE("a new Availability has nothing", "[engine][availability]") {
    const Availability a(6);

    REQUIRE(a.piece_count() == 6);
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{0, 0, 0, 0, 0, 0});
    REQUIRE(a.missing_everywhere() == Pieces{0, 1, 2, 3, 4, 5});
    REQUIRE(a.rarest({0, 1, 2}).empty());
}

TEST_CASE("exercise 1 (a): the counts of three peers", "[engine][availability]") {
    Availability a(6);
    a.add_peer(peer_a);
    a.add_peer(peer_b);
    a.add_peer(peer_c);

    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{2, 2, 0, 3, 1, 3});
    REQUIRE(a.missing_everywhere() == Pieces{2});
}

TEST_CASE("exercise 1 (b) and (c): rarest first among the candidates", "[engine][availability]") {
    Availability a(6);
    a.add_peer(peer_a);
    a.add_peer(peer_b);
    a.add_peer(peer_c);

    // We have verified 0 and 3, so the candidates are the pieces we lack that someone has.
    REQUIRE(a.rarest({1, 2, 4, 5}) == Pieces{4});  // count 1; piece 2 (count 0) is skipped

    // Restricted to what each peer has, as the picker will do for one peer at a time:
    REQUIRE(a.rarest({1, 5}) == Pieces{1});        // peers A and C: 1 (2) beats 5 (3)
    REQUIRE(a.rarest({4, 5}) == Pieces{4});        // peer B: 4 (1) beats 5 (3)
}

TEST_CASE("exercise 1 (d): a peer leaves", "[engine][availability]") {
    Availability a(6);
    a.add_peer(peer_a);
    a.add_peer(peer_b);
    a.add_peer(peer_c);

    a.remove_peer(peer_b);

    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{1, 2, 0, 2, 0, 2});
    REQUIRE(a.missing_everywhere() == Pieces{2, 4});

    // Piece 4 vanished from the candidates; 1 and 5 are tied, so BOTH are returned
    // and the caller breaks the tie at random.
    REQUIRE(a.rarest({1, 2, 4, 5}) == Pieces{1, 5});
}

TEST_CASE("add then remove returns to zero", "[engine][availability]") {
    Availability a(6);
    a.add_peer(peer_a);
    a.add_peer(peer_a);  // two different peers may have the same set
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{2, 2, 0, 2, 0, 2});

    a.remove_peer(peer_a);
    a.remove_peer(peer_a);
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{0, 0, 0, 0, 0, 0});
}

TEST_CASE("a have adds one to one piece", "[engine][availability]") {
    Availability a(6);
    a.add_peer(peer_c);  // {1, 3, 5}

    a.add_piece(4);
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{0, 1, 0, 1, 1, 1});

    // The owner's rule: a peer's set after the have is the old set plus piece 4, and
    // that is what is removed when it leaves.
    std::vector<bool> after = peer_c;
    after[4] = true;
    a.remove_peer(after);
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{0, 0, 0, 0, 0, 0});
}

TEST_CASE("rarest returns every candidate that ties, in the order given", "[engine][availability]") {
    Availability a(5);
    a.add_peer(set_of({1, 1, 1, 0, 0}));
    a.add_peer(set_of({0, 1, 1, 1, 0}));

    // Counts: 1, 2, 2, 1, 0.
    REQUIRE(a.rarest({0, 1, 2, 3, 4}) == Pieces{0, 3});
    REQUIRE(a.rarest({3, 0}) == Pieces{3, 0});  // the caller's order, not sorted
    REQUIRE(a.rarest({1, 2}) == Pieces{1, 2});
    REQUIRE(a.rarest({4}).empty());             // count 0: cannot be requested
    REQUIRE(a.rarest({}).empty());
}

TEST_CASE("mistakes are reported, not hidden", "[engine][availability]") {
    Availability a(4);
    a.add_peer(set_of({1, 0, 0, 0}));

    SECTION("a set of the wrong size") {
        REQUIRE_THROWS_AS(a.add_peer(set_of({1, 0, 1})), std::invalid_argument);
        REQUIRE_THROWS_AS(a.add_peer(set_of({1, 0, 1, 0, 1})), std::invalid_argument);
        REQUIRE_THROWS_AS(a.remove_peer(set_of({1, 0, 1})), std::invalid_argument);
    }
    SECTION("an index that does not exist") {
        REQUIRE_THROWS_AS(a.count(4), std::out_of_range);
        REQUIRE_THROWS_AS(a.add_piece(4), std::out_of_range);
        REQUIRE_THROWS_AS(a.add_piece(1000000), std::out_of_range);
        REQUIRE_THROWS_AS(a.rarest({0, 4}), std::out_of_range);
    }
    SECTION("removing more than was added") {
        // Piece 1 has count 0: a peer that "has" it cannot be removed.
        REQUIRE_THROWS_AS(a.remove_peer(set_of({0, 1, 0, 0})), std::logic_error);
    }

    // None of that changed anything.
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{1, 0, 0, 0});
}

TEST_CASE("a failed remove changes nothing, even partway through", "[engine][availability]") {
    Availability a(4);
    a.add_peer(set_of({1, 1, 0, 0}));

    // Piece 0 would be fine to decrease, piece 2 is not: neither may change.
    REQUIRE_THROWS_AS(a.remove_peer(set_of({1, 0, 1, 0})), std::logic_error);
    REQUIRE(counts_of(a) == std::vector<std::uint32_t>{1, 1, 0, 0});
}

TEST_CASE("a big torrent with many peers", "[engine][availability]") {
    constexpr std::size_t pieces = 200000;
    Availability a(pieces);

    // Peer k has every piece whose index is a multiple of (k + 1), for k = 0..9.
    std::vector<std::vector<bool>> peers;
    for (std::size_t k = 0; k < 10; ++k) {
        std::vector<bool> set(pieces, false);
        for (std::size_t i = 0; i < pieces; i += k + 1) {
            set[i] = true;
        }
        peers.push_back(set);
        a.add_peer(set);
    }

    // Piece 0 is multiple of everything: 10 peers. Piece 7 is a multiple of 1 and 7 only,
    // so peers k = 0 and k = 6 have it: 2. Piece 1 is a multiple of 1 only: peer k = 0.
    REQUIRE(a.count(0) == 10);
    REQUIRE(a.count(7) == 2);
    REQUIRE(a.count(1) == 1);
    REQUIRE(a.count(199999) >= 1);  // peer 0 has every piece

    for (const auto& set : peers) {
        a.remove_peer(set);
    }
    REQUIRE(a.missing_everywhere().size() == pieces);
}