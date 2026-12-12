#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "tracker/response.hpp"

using mt::parse_tracker_response;
using mt::Peer;
using mt::TrackerError;
using mt::TrackerResponse;

namespace {

// Bencoded string: "abc" -> "3:abc"
std::string bstr(const std::string& s) {
    return std::to_string(s.size()) + ":" + s;
}

// Six bytes of a compact peer: four address bytes, then the port big-endian.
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

std::string response_with(std::int64_t interval, const std::string& peers_bytes) {
    return "d8:intervali" + std::to_string(interval) + "e5:peers" + bstr(peers_bytes) + "e";
}

std::string dict_peer(const std::string& ip, std::int64_t port) {
    return "d2:ip" + bstr(ip) + "4:porti" + std::to_string(port) + "ee";
}

}  // namespace

TEST_CASE("a compact reply is parsed", "[tracker][response]") {
    const std::string body =
        "d8:completei5e10:incompletei2e8:intervali1800e5:peers" +
        bstr(compact_peer(10, 0, 0, 5, 51413) + compact_peer(192, 168, 1, 10, 6881)) + "e";

    const TrackerResponse r = parse_tracker_response(body);

    REQUIRE(r.interval == std::chrono::seconds(1800));
    REQUIRE(r.complete == 5);
    REQUIRE(r.incomplete == 2);
    REQUIRE(r.peers == std::vector<Peer>{{"10.0.0.5", 51413}, {"192.168.1.10", 6881}});
    REQUIRE(r.warning.empty());
}

TEST_CASE("the port is big-endian and addresses use the full byte range",
          "[tracker][response]") {
    const TrackerResponse r = parse_tracker_response(
        response_with(1800, compact_peer(200, 100, 255, 1, 0x1AE1)));

    REQUIRE(r.peers.size() == 1);
    REQUIRE(r.peers[0].ip == "200.100.255.1");
    REQUIRE(r.peers[0].port == 6881);  // 0x1AE1

    const TrackerResponse high_port =
        parse_tracker_response(response_with(1800, compact_peer(8, 8, 8, 8, 65535)));
    REQUIRE(high_port.peers[0].port == 65535);
}

TEST_CASE("an empty peer list is fine", "[tracker][response]") {
    const TrackerResponse r = parse_tracker_response(response_with(900, ""));
    REQUIRE(r.interval == std::chrono::seconds(900));
    REQUIRE(r.peers.empty());

    // "peers" may also be missing entirely.
    REQUIRE(parse_tracker_response("d8:intervali900ee").peers.empty());
}

TEST_CASE("a failure reason becomes a TrackerError", "[tracker][response]") {
    REQUIRE_THROWS_AS(parse_tracker_response("d14:failure reason17:torrent not founde"),
                      TrackerError);

    try {
        static_cast<void>(parse_tracker_response("d14:failure reason17:torrent not founde"));
        FAIL("expected a TrackerError");
    } catch (const TrackerError& e) {
        REQUIRE(std::string(e.what()).find("torrent not found") != std::string::npos);
    }

    // The failure wins even if the reply also has peers.
    const std::string both =
        "d14:failure reason4:nope8:intervali1800e5:peers" + bstr(compact_peer(1, 2, 3, 4, 80)) +
        "e";
    REQUIRE_THROWS_AS(parse_tracker_response(both), TrackerError);
}

TEST_CASE("the interval is clamped", "[tracker][response]") {
    REQUIRE(parse_tracker_response(response_with(0, "")).interval == mt::min_announce_interval);
    REQUIRE(parse_tracker_response(response_with(1, "")).interval == mt::min_announce_interval);
    REQUIRE(parse_tracker_response(response_with(60, "")).interval == std::chrono::seconds(60));
    REQUIRE(parse_tracker_response(response_with(3600, "")).interval ==
            std::chrono::seconds(3600));
    REQUIRE(parse_tracker_response(response_with(3601, "")).interval ==
            mt::max_announce_interval);
    REQUIRE(parse_tracker_response(response_with(9223372036854775807, "")).interval ==
            mt::max_announce_interval);
}

TEST_CASE("a missing or malformed interval is an error", "[tracker][response]") {
    REQUIRE_THROWS_AS(parse_tracker_response("de"), TrackerError);                  // no interval
    REQUIRE_THROWS_AS(parse_tracker_response("d8:interval4:abcde"), TrackerError);  // not an integer
    REQUIRE_THROWS_AS(parse_tracker_response("d8:intervali-5ee"), TrackerError);    // negative
}

TEST_CASE("unusable compact peers are skipped, the rest are kept", "[tracker][response]") {
    const std::string peers = compact_peer(10, 0, 0, 5, 6881) +    // good
                              compact_peer(1, 2, 3, 4, 0) +        // port 0
                              compact_peer(0, 0, 0, 0, 6881) +     // 0.0.0.0
                              compact_peer(255, 255, 255, 255, 6881) +  // broadcast
                              compact_peer(224, 0, 0, 1, 6881) +   // multicast
                              compact_peer(239, 255, 255, 250, 6881) +  // multicast
                              compact_peer(127, 0, 0, 1, 6881) +   // loopback: kept
                              compact_peer(192, 168, 1, 10, 6882);  // good

    const TrackerResponse r = parse_tracker_response(response_with(1800, peers));

    REQUIRE(r.peers == std::vector<Peer>{
                           {"10.0.0.5", 6881}, {"127.0.0.1", 6881}, {"192.168.1.10", 6882}});
}

TEST_CASE("a compact peers string must be a multiple of six bytes", "[tracker][response]") {
    const std::string six = compact_peer(10, 0, 0, 5, 6881);

    REQUIRE_NOTHROW(parse_tracker_response(response_with(1800, six)));
    REQUIRE_THROWS_AS(parse_tracker_response(response_with(1800, six + "x")), TrackerError);
    REQUIRE_THROWS_AS(parse_tracker_response(response_with(1800, six.substr(0, 5))),
                      TrackerError);
}

TEST_CASE("a dictionary-style peers list is accepted", "[tracker][response]") {
    const std::string body = "d8:intervali1800e5:peersl" + dict_peer("10.0.0.5", 51413) +
                             dict_peer("192.168.1.10", 6881) + "ee";

    const TrackerResponse r = parse_tracker_response(body);
    REQUIRE(r.peers == std::vector<Peer>{{"10.0.0.5", 51413}, {"192.168.1.10", 6881}});
}

TEST_CASE("dictionary peers that cannot be used are skipped", "[tracker][response]") {
    const std::string body =
        "d8:intervali1800e5:peersl" + dict_peer("10.0.0.5", 6881) +
        dict_peer("10.0.0.6", 0) +            // port 0
        dict_peer("10.0.0.7", 70000) +        // port too large
        dict_peer("10.0.0.8", -1) +           // negative port
        dict_peer("not-an-ip", 6881) +        // not a dotted quad
        dict_peer("1.2.3", 6881) +            // too few parts
        dict_peer("1.2.3.4.5", 6881) +        // too many parts
        dict_peer("256.1.1.1", 6881) +        // part out of range
        dict_peer("1..3.4", 6881) +           // empty part
        dict_peer("1.2.3.-4", 6881) +         // sign
        dict_peer("0.0.0.0", 6881) +          // unusable address
        "d4:porti6881ee" +                    // no ip
        "d2:ip8:10.0.0.94:port4:abcde" +      // port is not an integer
        "i42e" +                              // not even a dictionary
        dict_peer("10.0.0.10", 6881) + "ee";

    const TrackerResponse r = parse_tracker_response(body);
    REQUIRE(r.peers == std::vector<Peer>{{"10.0.0.5", 6881}, {"10.0.0.10", 6881}});
}

TEST_CASE("peers must be a string or a list", "[tracker][response]") {
    REQUIRE_THROWS_AS(parse_tracker_response("d8:intervali1800e5:peersi5ee"), TrackerError);
    REQUIRE_THROWS_AS(parse_tracker_response("d8:intervali1800e5:peersdee"), TrackerError);
}

TEST_CASE("the number of peers is capped", "[tracker][response]") {
    std::string peers;
    for (int i = 0; i < 500; ++i) {
        peers += compact_peer(10, 0, static_cast<std::uint8_t>(i / 250),
                              static_cast<std::uint8_t>(i % 250 + 1), 6881);
    }
    const TrackerResponse r = parse_tracker_response(response_with(1800, peers));

    REQUIRE(r.peers.size() == mt::max_peers_per_response);
    REQUIRE(r.peers.front().ip == "10.0.0.1");  // the first ones are the ones kept
}

TEST_CASE("a warning message is passed through", "[tracker][response]") {
    const TrackerResponse r =
        parse_tracker_response("d8:intervali1800e15:warning message11:slow down!!e");
    REQUIRE(r.warning == "slow down!!");
}

TEST_CASE("garbage replies become TrackerError, never a crash", "[tracker][response]") {
    const std::vector<std::string_view> bad = {
        "",                      // nothing
        "garbage",               // not bencode
        "i5e",                   // not a dictionary
        "le",                    // a list, not a dictionary
        "d8:intervali1800e",     // truncated
        "<html>502 Bad Gateway</html>",  // an HTML error page from a proxy
    };

    for (const std::string_view body : bad) {
        INFO("body: " << body);
        REQUIRE_THROWS_AS(parse_tracker_response(body), TrackerError);
    }
}

TEST_CASE("a failure reason is made safe to print", "[tracker][response]") {
    const std::string reason = std::string("bad") + '\x1b' + "[31m" + '\x01' + "x";
    const std::string body = "d14:failure reason" + bstr(reason) + "e";

    try {
        static_cast<void>(parse_tracker_response(body));
        FAIL("expected a TrackerError");
    } catch (const TrackerError& e) {
        const std::string message = e.what();
        REQUIRE(message.find("bad?[31m?x") != std::string::npos);
        REQUIRE(message.find('\x1b') == std::string::npos);
    }
}