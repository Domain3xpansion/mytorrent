#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "test_server.hpp"
#include "tracker/announce.hpp"
#include "tracker/http_tracker.hpp"

using mt::AnnounceEvent;
using mt::AnnounceParams;
using mt::http_announce;
using mt::Peer;
using mt::TrackerError;
using support::OneShotServer;

namespace {

std::string http_reply(int status, const std::string& reason, const std::string& body) {
    return "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n" +
           "Content-Length: " + std::to_string(body.size()) + "\r\n" +
           "Connection: close\r\n\r\n" + body;
}

std::string bstr(const std::string& s) {
    return std::to_string(s.size()) + ":" + s;
}

std::string compact_peer(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d,
                         std::uint16_t port) {
    std::string out;
    out.push_back(static_cast<char>(a));
    out.push_back(static_cast<char>(b));
    out.push_back(static_cast<char>(c));
    out.push_back(static_cast<char>(d));
    out.push_back(static_cast<char>(port >> 8));
    out.push_back(static_cast<char>(port & 0xFF));
    return out;
}

// The infohash of sample.torrent, as in test_announce.cpp.
AnnounceParams sample_params() {
    const mt::Sha1Hash hash = {0x76, 0x03, 0x1c, 0xbb, 0xac, 0x03, 0xd0,
                               0xe7, 0x12, 0xe1, 0x15, 0x2c, 0x3c, 0x4c,
                               0xd9, 0xed, 0xd7, 0xbe, 0x6c, 0xa0};
    const std::string id = "-MT0001-abcdefghijkl";

    AnnounceParams p;
    p.info_hash = hash;
    for (std::size_t i = 0; i < id.size(); ++i) {
        p.peer_id[i] = static_cast<std::uint8_t>(id[i]);
    }
    p.port = 6881;
    p.left = 100000;
    p.event = AnnounceEvent::started;
    return p;
}

std::string url_for(const OneShotServer& server, const std::string& path) {
    return "http://127.0.0.1:" + std::to_string(server.port()) + path;
}

mt::HttpOptions quick_options() {
    mt::HttpOptions options;
    options.timeout = std::chrono::seconds(5);
    return options;
}

// Returns the message of the TrackerError thrown by http_announce, or fails the test.
std::string error_message(const std::string& url) {
    try {
        static_cast<void>(http_announce(url, sample_params(), quick_options()));
    } catch (const TrackerError& e) {
        return e.what();
    }
    FAIL("expected a TrackerError for: " << url);
    return {};
}

}  // namespace

TEST_CASE("http_announce sends the request and parses the reply", "[tracker][http]") {
    const std::string peers = compact_peer(10, 0, 0, 5, 51413) + compact_peer(127, 0, 0, 1, 6881);
    const std::string body =
        "d8:completei3e10:incompletei1e8:intervali1800e5:peers" + bstr(peers) + "e";
    OneShotServer server(http_reply(200, "OK", body));

    const mt::TrackerResponse r =
        http_announce(url_for(server, "/announce"), sample_params(), quick_options());

    REQUIRE(r.interval == std::chrono::seconds(1800));
    REQUIRE(r.complete == 3);
    REQUIRE(r.incomplete == 1);
    REQUIRE(r.peers == std::vector<Peer>{{"10.0.0.5", 51413}, {"127.0.0.1", 6881}});

    // The exact request line the server saw, percent-encoded infohash included.
    REQUIRE(server.request().starts_with(
        "GET /announce?info_hash=v%03%1C%BB%AC%03%D0%E7%12%E1%15%2C%3CL%D9%ED%D7%BEl%A0"
        "&peer_id=-MT0001-abcdefghijkl&port=6881&uploaded=0&downloaded=0"
        "&left=100000&compact=1&event=started HTTP/1.1\r\n"));
}

TEST_CASE("a failure reply from the tracker is a TrackerError", "[tracker][http]") {
    // Real trackers send failures with HTTP status 200.
    OneShotServer server(http_reply(200, "OK", "d14:failure reason17:torrent not founde"));
    REQUIRE(error_message(url_for(server, "/announce")).find("torrent not found") !=
            std::string::npos);
}

TEST_CASE("an HTTP error status is a TrackerError", "[tracker][http]") {
    OneShotServer server(http_reply(404, "Not Found", "nope"));
    REQUIRE(error_message(url_for(server, "/announce")).find("404") != std::string::npos);
}

TEST_CASE("a reply that is not bencoding is a TrackerError", "[tracker][http]") {
    OneShotServer server(http_reply(200, "OK", "<html>502 Bad Gateway</html>"));
    REQUIRE_THROWS_AS(
        http_announce(url_for(server, "/announce"), sample_params(), quick_options()),
        TrackerError);
}

TEST_CASE("UDP trackers are reported as unsupported", "[tracker][http]") {
    REQUIRE(error_message("udp://tracker.example.com:6969/announce").find("UDP") !=
            std::string::npos);
}

TEST_CASE("an empty tracker URL is a TrackerError", "[tracker][http]") {
    REQUIRE_THROWS_AS(http_announce("", sample_params(), quick_options()), TrackerError);
}

TEST_CASE("an unreachable tracker is a TrackerError", "[tracker][http]") {
    std::uint16_t closed_port = 0;
    {
        OneShotServer temporary(http_reply(200, "OK", "x"));
        closed_port = temporary.port();
    }  // the server is gone, so its port is closed again

    REQUIRE_THROWS_AS(
        http_announce("http://127.0.0.1:" + std::to_string(closed_port) + "/announce",
                      sample_params(), quick_options()),
        TrackerError);
}

TEST_CASE("invalid counters are a programming error, not a tracker error",
          "[tracker][http]") {
    AnnounceParams bad = sample_params();
    bad.left = -1;
    REQUIRE_THROWS_AS(http_announce("http://127.0.0.1:1/announce", bad, quick_options()),
                      std::invalid_argument);
}

TEST_CASE("the UDP scheme is recognised in any letter case", "[tracker][http]") {
    REQUIRE(error_message("UDP://tracker.example.com:6969/announce").find("udp_announce") !=
            std::string::npos);
    REQUIRE(error_message("Udp://tracker.example.com:6969/announce").find("udp_announce") !=
            std::string::npos);
}