#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/peer_book.hpp"

using mt::BookSettings;
using mt::Peer;
using mt::PeerBook;

namespace {

Peer peer(std::size_t i) {
    return Peer{"10.0." + std::to_string(i / 250) + "." + std::to_string(i % 250 + 1), 6881};
}

std::vector<Peer> peers(std::size_t from, std::size_t count) {
    std::vector<Peer> out;
    for (std::size_t i = from; i < from + count; ++i) {
        out.push_back(peer(i));
    }
    return out;
}

}  // namespace

TEST_CASE("exercise 1 (a): the wait doubles after each failure, up to the cap", "[engine][book]") {
    const BookSettings s;  // 30 s base, 30 min cap
    const std::int64_t expected_seconds[] = {30, 60, 120, 240, 480, 960, 1800, 1800};

    for (int failures = 1; failures <= 8; ++failures) {
        REQUIRE(mt::backoff_delay_ms(s, failures) == expected_seconds[failures - 1] * 1000);
    }
    REQUIRE(mt::backoff_delay_ms(s, 0) == 0);
    REQUIRE(mt::backoff_delay_ms(s, std::numeric_limits<int>::max()) == 1'800'000);  // no overflow
}

TEST_CASE("exercise 1 (b): three failures, the last at 100 s, mean eligible again at 220 s",
          "[engine][book]") {
    PeerBook book;
    book.add({peer(0)}, 0);

    REQUIRE(book.take_candidates(0).size() == 1);
    REQUIRE(book.failed(peer(0), 0));  // first failure: 30 s
    REQUIRE(book.eligible_at(peer(0)) == 30000);
    REQUIRE(book.take_candidates(29999).empty());

    REQUIRE(book.take_candidates(30000).size() == 1);
    REQUIRE(book.failed(peer(0), 30000));  // second failure: 60 s
    REQUIRE(book.eligible_at(peer(0)) == 90000);

    REQUIRE(book.take_candidates(100000).size() == 1);
    REQUIRE(book.failed(peer(0), 100000));  // third failure, at 100 s: 120 s
    REQUIRE(book.failures(peer(0)) == 3);
    REQUIRE(book.eligible_at(peer(0)) == 220000);

    REQUIRE(book.take_candidates(219999).empty());
    REQUIRE(book.take_candidates(220000).size() == 1);
}

TEST_CASE("exercise 2 (a) and (b): at most ten connects are in progress", "[engine][book]") {
    PeerBook book;  // 50 connections, 10 half-open
    REQUIRE(book.add(peers(0, 120), 0) == 120);

    const std::vector<Peer> first = book.take_candidates(0);
    REQUIRE(first.size() == 10);
    REQUIRE(book.half_open() == 10);
    REQUIRE(book.take_candidates(0).empty());  // all ten are still in progress

    for (std::size_t i = 0; i < 3; ++i) {
        REQUIRE(book.failed(first[i], 0));
    }
    for (std::size_t i = 3; i < 5; ++i) {
        REQUIRE(book.connected(first[i], 0));
    }
    REQUIRE(book.half_open() == 5);
    REQUIRE(book.live() == 2);

    // min(10 - 5, 50 - 2 - 5) = 5
    REQUIRE(book.take_candidates(0).size() == 5);
}

TEST_CASE("exercise 2 (c): live connections share the limit with the ones in progress",
          "[engine][book]") {
    PeerBook book;
    REQUIRE(book.add(peers(0, 70), 0) == 70);

    for (int round = 0; round < 4; ++round) {
        const std::vector<Peer> batch = book.take_candidates(0);
        REQUIRE(batch.size() == 10);
        for (const Peer& p : batch) {
            REQUIRE(book.connected(p, 0));
        }
    }
    REQUIRE(book.live() == 40);

    const std::vector<Peer> last = book.take_candidates(0);
    REQUIRE(last.size() == 10);
    for (std::size_t i = 0; i < 5; ++i) {
        REQUIRE(book.connected(last[i], 0));
    }
    for (std::size_t i = 5; i < 10; ++i) {
        REQUIRE(book.failed(last[i], 0));
    }
    REQUIRE(book.live() == 45);
    REQUIRE(book.half_open() == 0);

    // Ten addresses are ready, but only 50 - 45 = 5 slots are free.
    REQUIRE(book.take_candidates(0).size() == 5);
    REQUIRE(book.live() + book.half_open() <= 50);
}

TEST_CASE("the address tried longest ago goes first", "[engine][book]") {
    BookSettings s;
    s.max_half_open = 1;  // one address per call, so the order is visible
    PeerBook book(s);
    book.add({peer(0), peer(1), peer(2)}, 0);

    for (std::size_t i = 0; i < 3; ++i) {  // never tried: the order they were added
        const std::int64_t now = static_cast<std::int64_t>(i) * 1000;
        const std::vector<Peer> got = book.take_candidates(now);
        REQUIRE(got == std::vector<Peer>{peer(i)});
        REQUIRE(book.failed(got[0], now));
    }

    // At 100 s all three are eligible again, and peer 0 was tried first, so it goes first.
    for (std::size_t i = 0; i < 3; ++i) {
        const std::int64_t now = 100000 + static_cast<std::int64_t>(i);
        const std::vector<Peer> got = book.take_candidates(now);
        REQUIRE(got == std::vector<Peer>{peer(i)});
        REQUIRE(book.failed(got[0], now));
    }
}

TEST_CASE("an address never tried comes before one that failed", "[engine][book]") {
    PeerBook book;
    book.add({peer(0)}, 0);
    REQUIRE(book.take_candidates(0).size() == 1);
    REQUIRE(book.failed(peer(0), 0));

    book.add({peer(1)}, 1000);

    REQUIRE(book.take_candidates(40000) == std::vector<Peer>{peer(1), peer(0)});
}

TEST_CASE("a connected peer is not offered again until it has closed", "[engine][book]") {
    PeerBook book;
    book.add({peer(0)}, 0);
    REQUIRE(book.take_candidates(0).size() == 1);
    REQUIRE(book.connected(peer(0), 0));

    REQUIRE(book.take_candidates(1000000).empty());

    REQUIRE(book.closed(peer(0), 1000000));
    REQUIRE(book.take_candidates(1000000).size() == 1);
}

TEST_CASE("exercise 4: a useful session forgives the failures", "[engine][book]") {
    PeerBook book;
    book.add({peer(0)}, 0);

    REQUIRE(book.take_candidates(0).size() == 1);
    REQUIRE(book.failed(peer(0), 0));
    REQUIRE(book.failures(peer(0)) == 1);

    REQUIRE(book.take_candidates(30000).size() == 1);
    REQUIRE(book.connected(peer(0), 30000));
    REQUIRE(book.closed(peer(0), 630000));  // it ran for ten minutes

    REQUIRE(book.failures(peer(0)) == 0);
    REQUIRE(book.eligible_at(peer(0)) == 630000);  // it may be dialled again at once
}

TEST_CASE("a session counts as useful from 60 s on", "[engine][book]") {
    SECTION("it ended at once: one failure and a wait") {
        PeerBook book;
        book.add({peer(0)}, 0);
        static_cast<void>(book.take_candidates(0));
        REQUIRE(book.connected(peer(0), 0));
        REQUIRE(book.closed(peer(0), 1000));
        REQUIRE(book.failures(peer(0)) == 1);
        REQUIRE(book.eligible_at(peer(0)) == 31000);
    }
    SECTION("59.999 s is still short") {
        PeerBook book;
        book.add({peer(0)}, 0);
        static_cast<void>(book.take_candidates(0));
        REQUIRE(book.connected(peer(0), 0));
        REQUIRE(book.closed(peer(0), 59999));
        REQUIRE(book.failures(peer(0)) == 1);
    }
    SECTION("exactly 60 s is useful") {
        PeerBook book;
        book.add({peer(0)}, 0);
        static_cast<void>(book.take_candidates(0));
        REQUIRE(book.connected(peer(0), 0));
        REQUIRE(book.closed(peer(0), 60000));
        REQUIRE(book.failures(peer(0)) == 0);
    }
}

TEST_CASE("a banned address is left alone until the ban ends", "[engine][book]") {
    PeerBook book;
    book.add({peer(0), peer(1)}, 0);

    REQUIRE(book.ban(peer(0), 100000));
    REQUIRE_FALSE(book.ban(peer(9), 100000));  // unknown

    REQUIRE(book.take_candidates(99999) == std::vector<Peer>{peer(1)});
    REQUIRE(book.take_candidates(100000) == std::vector<Peer>{peer(0)});
}

TEST_CASE("an address that turned out to be ourselves is never dialled again", "[engine][book]") {
    PeerBook book;
    book.add({peer(0), peer(1)}, 0);
    REQUIRE(book.take_candidates(0).size() == 2);
    REQUIRE(book.half_open() == 2);

    REQUIRE(book.mark_self(peer(0)));
    REQUIRE(book.half_open() == 1);  // its slot is free again
    REQUIRE_FALSE(book.mark_self(peer(9)));

    REQUIRE(book.failed(peer(1), 0));
    REQUIRE(book.take_candidates(1000000) == std::vector<Peer>{peer(1)});
}

TEST_CASE("exercise 3 (b): a full book refuses newcomers while nothing has failed",
          "[engine][book]") {
    BookSettings s;
    s.max_addresses = 5;
    PeerBook book(s);

    REQUIRE(book.add(peers(0, 5), 0) == 5);
    REQUIRE(book.add(peers(5, 3), 0) == 0);
    REQUIRE(book.size() == 5);
    REQUIRE_FALSE(book.known(peer(5)));

    // One address fails: now there is something to give up.
    const std::vector<Peer> got = book.take_candidates(0);
    REQUIRE(got.size() == 5);
    REQUIRE(book.failed(got[0], 0));

    REQUIRE(book.add({peer(5)}, 1) == 1);
    REQUIRE(book.size() == 5);
    REQUIRE_FALSE(book.known(got[0]));
    REQUIRE(book.known(peer(5)));

    // Nothing else is evictable: the others are connecting, and peer 5 has not failed.
    REQUIRE(book.add({peer(6)}, 1) == 0);
}

TEST_CASE("the address with the most failures is given up first", "[engine][book]") {
    BookSettings s;
    s.max_addresses = 3;
    s.max_half_open = 1;
    PeerBook book(s);
    book.add({peer(0), peer(1), peer(2)}, 0);

    REQUIRE(book.take_candidates(0) == std::vector<Peer>{peer(0)});
    REQUIRE(book.failed(peer(0), 0));
    REQUIRE(book.take_candidates(0) == std::vector<Peer>{peer(1)});
    REQUIRE(book.failed(peer(1), 0));
    REQUIRE(book.take_candidates(0) == std::vector<Peer>{peer(2)});
    REQUIRE(book.connected(peer(2), 0));

    // Peer 0 sits out a ban, so only peer 1 is tried again, and fails a second time.
    REQUIRE(book.ban(peer(0), 50000));
    REQUIRE(book.take_candidates(30000) == std::vector<Peer>{peer(1)});
    REQUIRE(book.failed(peer(1), 30000));

    // Peer 0 (1 failure, older) and peer 1 (2 failures, newer): the one with more failures goes.
    REQUIRE(book.add({peer(3)}, 60000) == 1);
    REQUIRE_FALSE(book.known(peer(1)));
    REQUIRE(book.known(peer(0)));
}

TEST_CASE("exercise 3 (a): a tracker that repeats itself adds nothing", "[engine][book]") {
    PeerBook book;
    const std::vector<Peer> same = peers(0, 200);

    REQUIRE(book.add(same, 0) == 200);
    for (int announce = 1; announce < 30; ++announce) {
        REQUIRE(book.add(same, announce) == 0);
    }
    REQUIRE(book.size() == 200);
}

TEST_CASE("exercise 3 (a): a tracker that sends new addresses forever cannot grow the book",
          "[engine][book]") {
    PeerBook book;  // limit: 2000

    for (std::size_t announce = 0; announce < 30; ++announce) {
        static_cast<void>(book.add(peers(announce * 200, 200), 0));
    }

    REQUIRE(book.size() == 2000);
    REQUIRE(book.known(peer(0)));       // the first addresses were kept
    REQUIRE_FALSE(book.known(peer(5999)));  // the flood did not replace them
}

TEST_CASE("transitions that do not fit the state are refused", "[engine][book]") {
    PeerBook book;
    book.add({peer(0)}, 0);

    REQUIRE_FALSE(book.connected(peer(0), 0));  // not connecting yet
    REQUIRE_FALSE(book.failed(peer(0), 0));
    REQUIRE_FALSE(book.closed(peer(0), 0));
    REQUIRE_FALSE(book.connected(peer(9), 0));  // unknown
    REQUIRE_FALSE(book.failures(peer(9)).has_value());

    REQUIRE(book.take_candidates(0).size() == 1);
    REQUIRE_FALSE(book.closed(peer(0), 1));  // connecting, not connected

    REQUIRE(book.connected(peer(0), 2));
    REQUIRE_FALSE(book.failed(peer(0), 3));  // already connected
    REQUIRE_FALSE(book.connected(peer(0), 3));
}

TEST_CASE("settings that cannot work are a programming error", "[engine][book]") {
    BookSettings bad;
    bad.backoff_base_ms = 0;
    REQUIRE_THROWS_AS(PeerBook(bad), std::invalid_argument);

    bad = BookSettings{};
    bad.backoff_cap_ms = 1000;  // below the 30 s base
    REQUIRE_THROWS_AS(PeerBook(bad), std::invalid_argument);

    bad = BookSettings{};
    bad.max_connections = 0;
    REQUIRE_THROWS_AS(PeerBook(bad), std::invalid_argument);

    bad = BookSettings{};
    bad.max_half_open = 0;
    REQUIRE_THROWS_AS(PeerBook(bad), std::invalid_argument);

    bad = BookSettings{};
    bad.max_addresses = 0;
    REQUIRE_THROWS_AS(PeerBook(bad), std::invalid_argument);

    bad = BookSettings{};
    bad.min_useful_session_ms = -1;
    REQUIRE_THROWS_AS(PeerBook(bad), std::invalid_argument);

    REQUIRE_NOTHROW(PeerBook(BookSettings{}));
}