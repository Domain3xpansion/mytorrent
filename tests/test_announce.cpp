#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include "tracker/announce.hpp"

using mt::AnnounceEvent;
using mt::AnnounceParams;
using mt::build_announce_url;
using mt::PeerId;

namespace {

PeerId peer_id_from(std::string_view text) {
    PeerId id{};
    REQUIRE(text.size() == id.size());
    for (std::size_t i = 0; i < id.size(); ++i) {
        id[i] = static_cast<std::uint8_t>(text[i]);
    }
    return id;
}

// The infohash of sample.torrent (the one Python percent-encoded for us).
AnnounceParams sample_params(AnnounceEvent event) {
    const mt::Sha1Hash hash = {0x76, 0x03, 0x1c, 0xbb, 0xac, 0x03, 0xd0,
                               0xe7, 0x12, 0xe1, 0x15, 0x2c, 0x3c, 0x4c,
                               0xd9, 0xed, 0xd7, 0xbe, 0x6c, 0xa0};
    AnnounceParams p;
    p.info_hash = hash;
    p.peer_id = peer_id_from("-MT0001-abcdefghijkl");
    p.port = 6881;
    p.left = 100000;
    p.event = event;
    return p;
}

// What follows the '?' for sample_params() when there is no event.
const std::string query =
    "info_hash=v%03%1C%BB%AC%03%D0%E7%12%E1%15%2C%3CL%D9%ED%D7%BEl%A0"
    "&peer_id=-MT0001-abcdefghijkl&port=6881&uploaded=0&downloaded=0"
    "&left=100000&compact=1";

std::string repeated(std::string_view piece, int count) {
    std::string out;
    for (int i = 0; i < count; ++i) {
        out += piece;
    }
    return out;
}

}  // namespace

TEST_CASE("an announce URL contains every required parameter", "[tracker][announce]") {
    // Written out in full, independent of the `query` constant above.
    REQUIRE(build_announce_url("http://localhost:6969/announce",
                               sample_params(AnnounceEvent::started)) ==
            "http://localhost:6969/announce?"
            "info_hash=v%03%1C%BB%AC%03%D0%E7%12%E1%15%2C%3CL%D9%ED%D7%BEl%A0"
            "&peer_id=-MT0001-abcdefghijkl&port=6881&uploaded=0&downloaded=0"
            "&left=100000&compact=1&event=started");
}

TEST_CASE("event none is omitted, the others are spelled out", "[tracker][announce]") {
    const std::string base = "http://localhost:6969/announce?" + query;

    REQUIRE(build_announce_url("http://localhost:6969/announce",
                               sample_params(AnnounceEvent::none)) == base);
    REQUIRE(build_announce_url("http://localhost:6969/announce",
                               sample_params(AnnounceEvent::started)) ==
            base + "&event=started");
    REQUIRE(build_announce_url("http://localhost:6969/announce",
                               sample_params(AnnounceEvent::completed)) ==
            base + "&event=completed");
    REQUIRE(build_announce_url("http://localhost:6969/announce",
                               sample_params(AnnounceEvent::stopped)) ==
            base + "&event=stopped");
}

TEST_CASE("a URL that already has a query string gets '&'", "[tracker][announce]") {
    const std::string url = build_announce_url("http://t.example/announce?passkey=abc123",
                                               sample_params(AnnounceEvent::none));

    REQUIRE(url == "http://t.example/announce?passkey=abc123&" + query);
    REQUIRE(std::count(url.begin(), url.end(), '?') == 1);
}

TEST_CASE("a trailing '?' or '&' does not get a second separator", "[tracker][announce]") {
    const AnnounceParams p = sample_params(AnnounceEvent::none);

    REQUIRE(build_announce_url("http://t.example/announce?", p) ==
            "http://t.example/announce?" + query);
    REQUIRE(build_announce_url("http://t.example/announce?passkey=abc123&", p) ==
            "http://t.example/announce?passkey=abc123&" + query);
}

TEST_CASE("raw bytes in the hash and peer id are percent-encoded", "[tracker][announce]") {
    AnnounceParams p = sample_params(AnnounceEvent::none);
    p.info_hash.fill(std::uint8_t{0x00});  // twenty NUL bytes
    p.peer_id.fill(std::uint8_t{0xFF});

    const std::string url = build_announce_url("http://t/announce", p);

    REQUIRE(url.find("info_hash=" + repeated("%00", 20) + "&peer_id=") != std::string::npos);
    REQUIRE(url.find("&peer_id=" + repeated("%FF", 20) + "&port=") != std::string::npos);
}

TEST_CASE("large counters are written in full", "[tracker][announce]") {
    AnnounceParams p = sample_params(AnnounceEvent::none);
    p.uploaded = std::numeric_limits<std::int64_t>::max();
    p.downloaded = std::numeric_limits<std::int64_t>::max();
    p.left = std::numeric_limits<std::int64_t>::max();

    const std::string url = build_announce_url("http://t/announce", p);

    REQUIRE(url.find("&uploaded=9223372036854775807&downloaded=9223372036854775807"
                     "&left=9223372036854775807&compact=1") != std::string::npos);
}

TEST_CASE("invalid input is rejected", "[tracker][announce]") {
    const AnnounceParams ok = sample_params(AnnounceEvent::started);
    REQUIRE_NOTHROW(build_announce_url("http://t/announce", ok));

    REQUIRE_THROWS_AS(build_announce_url("", ok), std::invalid_argument);

    AnnounceParams bad = ok;
    bad.uploaded = -1;
    REQUIRE_THROWS_AS(build_announce_url("http://t/announce", bad), std::invalid_argument);

    bad = ok;
    bad.downloaded = -1;
    REQUIRE_THROWS_AS(build_announce_url("http://t/announce", bad), std::invalid_argument);

    bad = ok;
    bad.left = -1;
    REQUIRE_THROWS_AS(build_announce_url("http://t/announce", bad), std::invalid_argument);
}

TEST_CASE("generated peer ids have the client prefix and a random tail",
          "[tracker][announce]") {
    const std::string_view prefix = "-MT0001-";
    const std::string_view alphabet =
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

    const PeerId id = mt::generate_peer_id();

    for (std::size_t i = 0; i < prefix.size(); ++i) {
        REQUIRE(id[i] == static_cast<std::uint8_t>(prefix[i]));
    }
    for (std::size_t i = prefix.size(); i < id.size(); ++i) {
        REQUIRE(alphabet.find(static_cast<char>(id[i])) != std::string_view::npos);
    }

    // Two calls must differ (the chance of a collision is about 1 in 3e21).
    REQUIRE_FALSE(mt::generate_peer_id() == id);
}