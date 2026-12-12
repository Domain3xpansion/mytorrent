#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "fake_udp_tracker.hpp"
#include "tracker/announce.hpp"
#include "tracker/response.hpp"
#include "tracker/udp_packets.hpp"
#include "tracker/udp_tracker.hpp"
#include "util/bytes.hpp"

using mt::AnnounceParams;
using mt::Peer;
using mt::TrackerError;
using mt::TrackerResponse;
using mt::udp_announce;
using mt::UdpTimings;
using support::FakeUdpTracker;
using support::UdpReply;
using support::UdpRequest;

namespace {

using Bytes = std::vector<std::uint8_t>;
using std::chrono::milliseconds;

constexpr std::uint64_t first_connection_id = 0x1000;

// ---- reading what the client sent ----

bool is_connect(const Bytes& b) {
    return b.size() == mt::udp_connect_request_size &&
           mt::read_be64(b, 0) == mt::udp_protocol_id && mt::read_be32(b, 8) == 0;
}

bool is_announce(const Bytes& b) {
    return b.size() == mt::udp_announce_request_size && mt::read_be32(b, 8) == 1;
}

// In both kinds of request the transaction id sits at bytes 12..15.
std::uint32_t transaction_of(const Bytes& b) {
    return mt::read_be32(b, 12);
}

// ---- building what the fake tracker sends back ----

Bytes two_peers() {
    return Bytes{10, 0, 0, 5, 0xC8, 0xD5,     // 10.0.0.5:51413
                 127, 0, 0, 1, 0x1A, 0xE1};   // 127.0.0.1:6881
}

Bytes connect_reply(std::uint32_t transaction, std::uint64_t connection_id) {
    Bytes out;
    mt::append_be32(out, 0);  // action: connect
    mt::append_be32(out, transaction);
    mt::append_be64(out, connection_id);
    return out;
}

Bytes announce_reply(std::uint32_t transaction, const Bytes& peers = two_peers()) {
    Bytes out;
    mt::append_be32(out, 1);  // action: announce
    mt::append_be32(out, transaction);
    mt::append_be32(out, 1800);  // interval
    mt::append_be32(out, 2);     // leechers
    mt::append_be32(out, 5);     // seeders
    out.insert(out.end(), peers.begin(), peers.end());
    return out;
}

Bytes error_reply(std::uint32_t transaction, std::string_view text) {
    Bytes out;
    mt::append_be32(out, 3);  // action: error
    mt::append_be32(out, transaction);
    for (const char c : text) {
        out.push_back(static_cast<std::uint8_t>(c));
    }
    return out;
}

// ---- fake trackers ----

// Answers like a healthy tracker. The connection id it hands out is
// first_connection_id + the index of the request, so every connect gets a
// different one and a test can tell which one the client used.
std::vector<UdpReply> healthy(const UdpRequest& request) {
    if (is_connect(request.bytes)) {
        return {UdpReply{connect_reply(transaction_of(request.bytes),
                                       first_connection_id + request.index),
                         false}};
    }
    if (is_announce(request.bytes)) {
        return {UdpReply{announce_reply(transaction_of(request.bytes)), false}};
    }
    return {};
}

// Surrounds every correct reply with replies that must be ignored.
std::vector<UdpReply> with_decoys(const UdpRequest& request) {
    const Bytes decoy_peer{9, 9, 9, 9, 0x1F, 0x90};  // 9.9.9.9:8080

    if (is_connect(request.bytes)) {
        const std::uint32_t tx = transaction_of(request.bytes);
        return {UdpReply{connect_reply(tx ^ 0xFFFFFFFFu, 0xBAD), false},  // someone else's
                UdpReply{connect_reply(tx, first_connection_id), false}};
    }
    if (is_announce(request.bytes)) {
        const std::uint32_t tx = transaction_of(request.bytes);
        return {UdpReply{error_reply(tx ^ 0xFFFFFFFFu, "forged error"), false},
                UdpReply{announce_reply(tx ^ 0xFFFFFFFFu, decoy_peer), false},
                UdpReply{announce_reply(tx), false}};
    }
    return {};
}

// The wrong connection id comes from a different source port, so the kernel
// must discard it before the client ever sees it.
std::vector<UdpReply> forged_source(const UdpRequest& request) {
    if (is_connect(request.bytes)) {
        const std::uint32_t tx = transaction_of(request.bytes);
        UdpReply forged{connect_reply(tx, 0xBAD), true};
        return {forged, UdpReply{connect_reply(tx, first_connection_id), false}};
    }
    if (is_announce(request.bytes)) {
        return {UdpReply{announce_reply(transaction_of(request.bytes)), false}};
    }
    return {};
}

// ---- helpers for the tests ----

// The infohash of sample.torrent and a fixed peer id, as in the other tests.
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

UdpTimings quick(int retransmissions = 3) {
    UdpTimings timings;
    timings.initial_timeout = milliseconds(100);
    timings.max_retransmissions = retransmissions;
    return timings;
}

std::string url_for(const FakeUdpTracker& tracker) {
    return "udp://127.0.0.1:" + std::to_string(tracker.port()) + "/announce";
}

// Returns the message of the TrackerError thrown by udp_announce, or fails the test.
std::string error_message(const std::string& url, const UdpTimings& timings) {
    try {
        static_cast<void>(udp_announce(url, sample_params(), timings));
    } catch (const TrackerError& e) {
        return e.what();
    }
    FAIL("expected a TrackerError for: " << url);
    return {};
}

}  // namespace

TEST_CASE("udp_announce connects, then announces", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker(healthy);
    const AnnounceParams params = sample_params();

    const TrackerResponse r = udp_announce(url_for(tracker), params, quick());

    REQUIRE(r.interval == std::chrono::seconds(1800));
    REQUIRE(r.incomplete == 2);
    REQUIRE(r.complete == 5);
    REQUIRE(r.peers == std::vector<Peer>{{"10.0.0.5", 51413}, {"127.0.0.1", 6881}});

    const std::vector<Bytes> seen = tracker.requests();
    REQUIRE(seen.size() == 2);
    REQUIRE(is_connect(seen[0]));
    REQUIRE(is_announce(seen[1]));

    // The connection id handed out for request 0 is the one the announce carries.
    REQUIRE(mt::read_be64(seen[1], 0) == first_connection_id);
    REQUIRE(Bytes(seen[1].begin() + 16, seen[1].begin() + 36) ==
            Bytes(params.info_hash.begin(), params.info_hash.end()));
    REQUIRE(mt::read_be16(seen[1], 96) == std::uint16_t{6881});

    // Every packet gets its own transaction id.
    REQUIRE(transaction_of(seen[0]) != transaction_of(seen[1]));
}

TEST_CASE("a lost connect packet is sent again", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker([](const UdpRequest& request) {
        return request.index == 0 ? std::vector<UdpReply>{} : healthy(request);
    });

    const TrackerResponse r = udp_announce(url_for(tracker), sample_params(), quick());
    REQUIRE(r.peers.size() == 2);

    const std::vector<Bytes> seen = tracker.requests();
    REQUIRE(seen.size() == 3);
    REQUIRE(is_connect(seen[0]));
    REQUIRE(is_connect(seen[1]));
    REQUIRE(is_announce(seen[2]));
    REQUIRE(transaction_of(seen[0]) != transaction_of(seen[1]));
    REQUIRE(mt::read_be64(seen[2], 0) == first_connection_id + 1);  // the second connect's id
}

TEST_CASE("a lost announce is sent again with the same connection id",
          "[tracker][udpexchange]") {
    const FakeUdpTracker tracker([](const UdpRequest& request) {
        return request.index == 1 ? std::vector<UdpReply>{} : healthy(request);
    });

    const TrackerResponse r = udp_announce(url_for(tracker), sample_params(), quick());
    REQUIRE(r.peers.size() == 2);

    const std::vector<Bytes> seen = tracker.requests();
    REQUIRE(seen.size() == 3);
    REQUIRE(is_connect(seen[0]));
    REQUIRE(is_announce(seen[1]));
    REQUIRE(is_announce(seen[2]));
    REQUIRE(mt::read_be64(seen[1], 0) == first_connection_id);
    REQUIRE(mt::read_be64(seen[2], 0) == first_connection_id);       // still valid: reused
    REQUIRE(transaction_of(seen[1]) != transaction_of(seen[2]));     // but a fresh transaction
}

TEST_CASE("an expired connection id is replaced by a new connect", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker([](const UdpRequest& request) {
        return request.index == 1 ? std::vector<UdpReply>{} : healthy(request);
    });

    UdpTimings timings = quick();
    timings.connection_lifetime = milliseconds(50);  // shorter than one attempt (100 ms)

    const TrackerResponse r = udp_announce(url_for(tracker), sample_params(), timings);
    REQUIRE(r.peers.size() == 2);

    const std::vector<Bytes> seen = tracker.requests();
    REQUIRE(seen.size() == 4);
    REQUIRE(is_connect(seen[0]));
    REQUIRE(is_announce(seen[1]));  // dropped by the fake tracker
    REQUIRE(is_connect(seen[2]));   // the old id was too old, so: connect again
    REQUIRE(is_announce(seen[3]));
    REQUIRE(mt::read_be64(seen[1], 0) == first_connection_id);
    REQUIRE(mt::read_be64(seen[3], 0) == first_connection_id + 2);  // the NEW id
}

TEST_CASE("replies to other transactions are ignored", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker(with_decoys);

    const TrackerResponse r = udp_announce(url_for(tracker), sample_params(), quick());

    // Neither the forged error nor the forged peer list had any effect.
    REQUIRE(r.peers == std::vector<Peer>{{"10.0.0.5", 51413}, {"127.0.0.1", 6881}});

    const std::vector<Bytes> seen = tracker.requests();
    REQUIRE(seen.size() == 2);  // no retransmission was needed
    REQUIRE(mt::read_be64(seen[1], 0) == first_connection_id);  // not the forged 0xBAD
}

TEST_CASE("a reply from another source port is ignored", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker(forged_source);

    const TrackerResponse r = udp_announce(url_for(tracker), sample_params(), quick());
    REQUIRE(r.peers.size() == 2);

    const std::vector<Bytes> seen = tracker.requests();
    REQUIRE(seen.size() == 2);
    // The forged connect reply had the right action and the right transaction
    // id. Only the source check keeps its connection id out of the announce.
    REQUIRE(mt::read_be64(seen[1], 0) == first_connection_id);
}

TEST_CASE("an error packet for us is a TrackerError", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker([](const UdpRequest& request) {
        if (is_connect(request.bytes)) {
            return std::vector<UdpReply>{
                UdpReply{error_reply(transaction_of(request.bytes), "torrent not registered"), false}};
        }
        return std::vector<UdpReply>{};
    });

    const std::string message = error_message(url_for(tracker), quick());

    REQUIRE(message.find("torrent not registered") != std::string::npos);
    REQUIRE(tracker.requests().size() == 1);  // an error is final: no retransmission
}

TEST_CASE("a malformed announce reply is a TrackerError, not a retry", "[tracker][udpexchange]") {
    const FakeUdpTracker tracker([](const UdpRequest& request) {
        if (is_connect(request.bytes)) {
            return std::vector<UdpReply>{UdpReply{
                connect_reply(transaction_of(request.bytes), first_connection_id), false}};
        }
        if (is_announce(request.bytes)) {
            Bytes broken;
            mt::append_be32(broken, 1);  // action: announce
            mt::append_be32(broken, transaction_of(request.bytes));
            broken.insert(broken.end(), 5, 0);  // 13 bytes: neither 20 nor 20 + 6n
            return std::vector<UdpReply>{UdpReply{broken, false}};
        }
        return std::vector<UdpReply>{};
    });

    const std::string message = error_message(url_for(tracker), quick());

    REQUIRE(message.find("invalid length") != std::string::npos);
    REQUIRE(tracker.requests().size() == 2);
}

TEST_CASE("a tracker that never answers is a TrackerError after the retransmissions",
          "[tracker][udpexchange]") {
    const FakeUdpTracker tracker([](const UdpRequest&) { return std::vector<UdpReply>{}; });

    UdpTimings timings;
    timings.initial_timeout = milliseconds(20);
    timings.max_retransmissions = 2;  // waits of 20 + 40 + 80 ms

    const auto started = std::chrono::steady_clock::now();
    const std::string message = error_message(url_for(tracker), timings);
    const auto elapsed = std::chrono::steady_clock::now() - started;

    REQUIRE(message.find("did not answer") != std::string::npos);
    REQUIRE(elapsed >= milliseconds(140));
    REQUIRE(elapsed < std::chrono::seconds(5));
    REQUIRE(tracker.requests().size() == 3);  // the first attempt and two retransmissions
}

TEST_CASE("a closed port fails quickly instead of waiting", "[tracker][udpexchange]") {
    std::uint16_t closed_port = 0;
    {
        const FakeUdpTracker temporary(healthy);
        closed_port = temporary.port();
    }  // the socket is closed again, so nobody listens on that port

    // One attempt with a 3 s wait: if the "connection refused" error were not
    // noticed, this test would take 3 s and fail instead of hanging for hours.
    UdpTimings timings;
    timings.initial_timeout = std::chrono::seconds(3);
    timings.max_retransmissions = 0;

    const auto started = std::chrono::steady_clock::now();
    const std::string message =
        error_message("udp://127.0.0.1:" + std::to_string(closed_port) + "/announce", timings);
    const auto elapsed = std::chrono::steady_clock::now() - started;

    REQUIRE(message.find("listening") != std::string::npos);
    REQUIRE(elapsed < std::chrono::seconds(2));
}

TEST_CASE("a host name that does not resolve is a TrackerError", "[tracker][udpexchange]") {
    // ".invalid" is reserved: it never resolves. On a machine without a working
    // DNS this can take a few seconds before the lookup gives up.
    REQUIRE_THROWS_AS(
        udp_announce("udp://no-such-host.invalid:6969/announce", sample_params(), quick(0)),
        TrackerError);
}

TEST_CASE("invalid arguments are programming errors", "[tracker][udpexchange]") {
    const std::string url = "udp://127.0.0.1:6969/announce";  // nothing is contacted

    AnnounceParams bad = sample_params();
    bad.left = -1;
    REQUIRE_THROWS_AS(udp_announce(url, bad, quick()), std::invalid_argument);

    UdpTimings timings = quick();
    timings.initial_timeout = milliseconds(0);
    REQUIRE_THROWS_AS(udp_announce(url, sample_params(), timings), std::invalid_argument);

    timings = quick();
    timings.initial_timeout = std::chrono::hours(2);
    REQUIRE_THROWS_AS(udp_announce(url, sample_params(), timings), std::invalid_argument);

    timings = quick();
    timings.max_retransmissions = -1;
    REQUIRE_THROWS_AS(udp_announce(url, sample_params(), timings), std::invalid_argument);

    timings = quick();
    timings.max_retransmissions = 17;
    REQUIRE_THROWS_AS(udp_announce(url, sample_params(), timings), std::invalid_argument);

    timings = quick();
    timings.connection_lifetime = milliseconds(0);
    REQUIRE_THROWS_AS(udp_announce(url, sample_params(), timings), std::invalid_argument);
}

TEST_CASE("a bad URL is a TrackerError", "[tracker][udpexchange]") {
    REQUIRE_THROWS_AS(udp_announce("http://127.0.0.1:80/", sample_params(), quick()),
                      TrackerError);
    REQUIRE_THROWS_AS(udp_announce("udp://127.0.0.1", sample_params(), quick()), TrackerError);
    REQUIRE_THROWS_AS(udp_announce("", sample_params(), quick()), TrackerError);
}