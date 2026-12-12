#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "fake_udp_tracker.hpp"
#include "test_server.hpp"
#include "tracker/announce.hpp"
#include "tracker/response.hpp"
#include "tracker/tracker.hpp"
#include "tracker/udp_packets.hpp"
#include "util/bytes.hpp"

using mt::announce;
using mt::AnnounceParams;
using mt::TrackerError;
using mt::TrackerOptions;
using mt::TrackerResponse;
using mt::TrackerScheme;
using mt::tracker_scheme;
using support::FakeUdpTracker;
using support::OneShotServer;
using support::UdpReply;
using support::UdpRequest;

namespace {

using Bytes = std::vector<std::uint8_t>;
using std::chrono::milliseconds;

std::string http_ok(const std::string& body) {
    return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + body;
}

// One compact peer: 10.0.0.5:51413 (0xC8D5).
Bytes one_peer() {
    return Bytes{10, 0, 0, 5, 0xC8, 0xD5};
}

// A UDP tracker that answers connect and announce correctly, with one peer.
std::vector<UdpReply> healthy(const UdpRequest& request) {
    const Bytes& packet = request.bytes;
    const std::uint32_t transaction = packet.size() >= 16 ? mt::read_be32(packet, 12) : 0;

    if (packet.size() == mt::udp_connect_request_size) {
        Bytes out;
        mt::append_be32(out, 0);  // action: connect
        mt::append_be32(out, transaction);
        mt::append_be64(out, 0x1000);
        return {UdpReply{out, false}};
    }
    if (packet.size() == mt::udp_announce_request_size) {
        Bytes out;
        mt::append_be32(out, 1);     // action: announce
        mt::append_be32(out, transaction);
        mt::append_be32(out, 1800);  // interval
        mt::append_be32(out, 2);     // leechers
        mt::append_be32(out, 5);     // seeders
        const Bytes peer = one_peer();
        out.insert(out.end(), peer.begin(), peer.end());
        return {UdpReply{out, false}};
    }
    return {};
}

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
    p.event = mt::AnnounceEvent::started;
    return p;
}

TrackerOptions quick() {
    TrackerOptions options;
    options.http.timeout = std::chrono::seconds(5);
    options.udp.initial_timeout = milliseconds(100);
    options.udp.max_retransmissions = 3;
    return options;
}

// Returns the message of the TrackerError thrown by announce, or fails the test.
std::string error_message(const std::string& url, const TrackerOptions& options) {
    try {
        static_cast<void>(announce(url, sample_params(), options));
    } catch (const TrackerError& e) {
        return e.what();
    }
    FAIL("expected a TrackerError for: " << url);
    return {};
}

}  // namespace

TEST_CASE("the tracker protocol is chosen from the URL scheme", "[tracker][dispatch]") {
    REQUIRE(tracker_scheme("http://t.example/announce") == TrackerScheme::http);
    REQUIRE(tracker_scheme("https://t.example/announce") == TrackerScheme::http);
    REQUIRE(tracker_scheme("HTTP://t.example/announce") == TrackerScheme::http);
    REQUIRE(tracker_scheme("Https://t.example/announce") == TrackerScheme::http);
    REQUIRE(tracker_scheme("udp://t.example:6969/announce") == TrackerScheme::udp);
    REQUIRE(tracker_scheme("UDP://t.example:6969/announce") == TrackerScheme::udp);

    const std::vector<std::string> other = {
        "",                     "ftp://t.example/x", "file:///etc/passwd",
        "gopher://t.example",   "ws://t.example",    "magnet:?xt=urn:btih:abc",
        "t.example/announce",   "http",              "http:/t.example",
        "http:t.example",       "httpx://t.example", "https",
        " http://t.example",    "udp:/t.example",    "udp",
    };
    for (const std::string& url : other) {
        INFO("url: " << url);
        REQUIRE(tracker_scheme(url) == TrackerScheme::unsupported);
    }
}

TEST_CASE("announce works over HTTP", "[tracker][dispatch]") {
    const std::string peers("\x0a\x00\x00\x05\xc8\xd5", 6);  // 10.0.0.5:51413
    OneShotServer server(http_ok("d8:intervali1800e5:peers6:" + peers + "e"));

    const TrackerResponse r =
        announce("http://127.0.0.1:" + std::to_string(server.port()) + "/announce",
                 sample_params(), quick());

    REQUIRE(r.interval == std::chrono::seconds(1800));
    REQUIRE(r.peers.size() == 1);
    REQUIRE(r.peers[0].ip == "10.0.0.5");
    REQUIRE(r.peers[0].port == 51413);
    REQUIRE(server.request().starts_with("GET /announce?info_hash="));
}

TEST_CASE("announce works over UDP, whatever the case of the scheme", "[tracker][dispatch]") {
    const FakeUdpTracker tracker(healthy);

    const TrackerResponse r =
        announce("UDP://127.0.0.1:" + std::to_string(tracker.port()) + "/announce",
                 sample_params(), quick());

    REQUIRE(r.interval == std::chrono::seconds(1800));
    REQUIRE(r.complete == 5);
    REQUIRE(r.incomplete == 2);
    REQUIRE(r.peers.size() == 1);
    REQUIRE(r.peers[0].ip == "10.0.0.5");
    REQUIRE(r.peers[0].port == 51413);
    REQUIRE(tracker.requests().size() == 2);  // one connect, one announce
}

TEST_CASE("announce refuses unsupported or missing tracker URLs", "[tracker][dispatch]") {
    REQUIRE(error_message("", quick()).find("no tracker URL") != std::string::npos);

    const std::vector<std::string> unsupported = {
        "ftp://t.example/x", "file:///etc/passwd", "magnet:?xt=urn:btih:abc",
        "t.example/announce", "ws://t.example"};
    for (const std::string& url : unsupported) {
        INFO("url: " << url);
        REQUIRE(error_message(url, quick()).find("unsupported") != std::string::npos);
    }

    // The URL comes from a torrent file, so the message must not repeat it.
    const std::string message = error_message("ftp://zq\x01zq/x", quick());
    REQUIRE(message.find("zq") == std::string::npos);
    REQUIRE(message.find('\x01') == std::string::npos);
}

TEST_CASE("announce passes programming errors through", "[tracker][dispatch]") {
    AnnounceParams bad = sample_params();
    bad.left = -1;
    REQUIRE_THROWS_AS(announce("http://127.0.0.1:1/announce", bad, quick()),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(announce("udp://127.0.0.1:1/announce", bad, quick()),
                      std::invalid_argument);

    TrackerOptions options = quick();
    options.udp.initial_timeout = milliseconds(0);
    REQUIRE_THROWS_AS(announce("udp://127.0.0.1:1/announce", sample_params(), options),
                      std::invalid_argument);
}

TEST_CASE("announce forwards the HTTP and UDP options", "[tracker][dispatch]") {
    SECTION("HTTP: the body size limit") {
        OneShotServer server(http_ok(std::string(100, 'x')));
        TrackerOptions options = quick();
        options.http.max_body_size = 10;

        const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/announce";
        REQUIRE(error_message(url, options).find("larger") != std::string::npos);
    }

    SECTION("UDP: the number of retransmissions") {
        const FakeUdpTracker silent([](const UdpRequest&) { return std::vector<UdpReply>{}; });
        TrackerOptions options = quick();
        options.udp.initial_timeout = milliseconds(20);
        options.udp.max_retransmissions = 1;  // waits of 20 + 40 ms

        const std::string url = "udp://127.0.0.1:" + std::to_string(silent.port()) + "/announce";
        REQUIRE(error_message(url, options).find("did not answer") != std::string::npos);
        REQUIRE(silent.requests().size() == 2);  // the first attempt and one retransmission
    }
}