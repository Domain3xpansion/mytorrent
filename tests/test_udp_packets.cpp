#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "tracker/announce.hpp"
#include "tracker/response.hpp"
#include "tracker/udp_packets.hpp"
#include "util/bytes.hpp"

using mt::AnnounceEvent;
using mt::AnnounceParams;
using mt::decode_udp_announce_response;
using mt::decode_udp_connect_response;
using mt::encode_udp_announce_request;
using mt::encode_udp_connect_request;
using mt::Peer;
using mt::TrackerError;
using mt::TrackerResponse;

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t mine = 0x12345678;   // our transaction id in the reply tests
constexpr std::uint32_t other = 0x12345679;  // somebody else's

// "00 1A ff": hex digits, spaces ignored. Makes expected packets readable.
Bytes from_hex(std::string_view text) {
    Bytes out;
    int high = -1;
    for (const char c : text) {
        if (c == ' ') {
            continue;
        }
        int digit = 0;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        } else {
            throw std::invalid_argument("bad hex digit in test data");
        }
        if (high < 0) {
            high = digit;
        } else {
            out.push_back(static_cast<std::uint8_t>(high * 16 + digit));
            high = -1;
        }
    }
    if (high >= 0) {
        throw std::invalid_argument("odd number of hex digits in test data");
    }
    return out;
}

Bytes bytes_of(std::string_view text) {
    Bytes out;
    for (const char c : text) {
        out.push_back(static_cast<std::uint8_t>(c));
    }
    return out;
}

Bytes join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

Bytes compact_peer(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d,
                   std::uint16_t port) {
    return Bytes{a, b, c, d, static_cast<std::uint8_t>(port >> 8),
                 static_cast<std::uint8_t>(port & 0xFF)};
}

// A reply: action, transaction id, then whatever follows.
Bytes reply(std::uint32_t action, std::uint32_t transaction_id, const Bytes& tail = {}) {
    Bytes out;
    mt::append_be32(out, action);
    mt::append_be32(out, transaction_id);
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
}

// Everything in an announce reply after the 8-byte header.
Bytes announce_tail(std::uint32_t interval, std::uint32_t leechers, std::uint32_t seeders,
                    const Bytes& peers) {
    Bytes out;
    mt::append_be32(out, interval);
    mt::append_be32(out, leechers);
    mt::append_be32(out, seeders);
    out.insert(out.end(), peers.begin(), peers.end());
    return out;
}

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
    p.event = AnnounceEvent::started;
    return p;
}

}  // namespace

TEST_CASE("the connect request has the exact wire layout", "[tracker][udp]") {
    const Bytes packet = encode_udp_connect_request(0x12345678);

    REQUIRE(packet.size() == 16);
    REQUIRE(packet == from_hex("00 00 04 17 27 10 19 80   00 00 00 00   12 34 56 78"));
}

TEST_CASE("the announce request has the exact wire layout", "[tracker][udp]") {
    const Bytes packet =
        encode_udp_announce_request(0x1122334455667788, 0xAABBCCDD, sample_params(), 0xDEADBEEF);

    REQUIRE(packet.size() == 98);
    REQUIRE(packet ==
            from_hex("11 22 33 44 55 66 77 88"                                     // connection id
                     " 00 00 00 01"                                                 // action: announce
                     " AA BB CC DD"                                                 // transaction id
                     " 76 03 1C BB AC 03 D0 E7 12 E1 15 2C 3C 4C D9 ED D7 BE 6C A0"  // info hash
                     " 2D 4D 54 30 30 30 31 2D 61 62 63 64 65 66 67 68 69 6A 6B 6C"  // peer id
                     " 00 00 00 00 00 00 00 00"                                     // downloaded
                     " 00 00 00 00 00 01 86 A0"                                     // left: 100000
                     " 00 00 00 00 00 00 00 00"                                     // uploaded
                     " 00 00 00 02"                                                 // event: started
                     " 00 00 00 00"                                                 // IP: "use the sender's"
                     " DE AD BE EF"                                                 // key
                     " FF FF FF FF"                                                 // num_want: -1
                     " 1A E1"));                                                    // port: 6881
}

TEST_CASE("counters are written in the UDP order: downloaded, left, uploaded",
          "[tracker][udp]") {
    AnnounceParams params = sample_params();
    params.uploaded = 1;
    params.downloaded = 2;
    params.left = 3;

    const Bytes packet = encode_udp_announce_request(0, 0, params, 0);

    REQUIRE(packet[63] == 2);  // downloaded: bytes 56..63
    REQUIRE(packet[71] == 3);  // left:       bytes 64..71
    REQUIRE(packet[79] == 1);  // uploaded:   bytes 72..79
    for (std::size_t i = 56; i < 80; ++i) {
        if (i != 63 && i != 71 && i != 79) {
            INFO("byte index: " << i);
            REQUIRE(packet[i] == 0);
        }
    }
}

TEST_CASE("events use the UDP numbers, not the HTTP names", "[tracker][udp]") {
    // Our enum lists started before completed, so casting the enum to an
    // integer would send "completed" for "started".
    struct Case {
        AnnounceEvent event;
        std::uint8_t code;
    };
    const std::vector<Case> cases = {
        {AnnounceEvent::none, 0},
        {AnnounceEvent::completed, 1},
        {AnnounceEvent::started, 2},
        {AnnounceEvent::stopped, 3},
    };

    for (const Case& c : cases) {
        AnnounceParams params = sample_params();
        params.event = c.event;
        const Bytes packet = encode_udp_announce_request(0, 0, params, 0);

        REQUIRE(packet[80] == 0);
        REQUIRE(packet[81] == 0);
        REQUIRE(packet[82] == 0);
        REQUIRE(packet[83] == c.code);
    }
}

TEST_CASE("key and num_want are written as given", "[tracker][udp]") {
    const Bytes packet = encode_udp_announce_request(0, 0, sample_params(), 0x01020304, 50);

    REQUIRE(Bytes(packet.begin() + 88, packet.begin() + 92) == from_hex("01 02 03 04"));
    REQUIRE(Bytes(packet.begin() + 92, packet.begin() + 96) == from_hex("00 00 00 32"));
}

TEST_CASE("negative counters are a programming error", "[tracker][udp]") {
    AnnounceParams bad = sample_params();
    bad.uploaded = -1;
    REQUIRE_THROWS_AS(encode_udp_announce_request(0, 0, bad, 0), std::invalid_argument);

    bad = sample_params();
    bad.downloaded = -1;
    REQUIRE_THROWS_AS(encode_udp_announce_request(0, 0, bad, 0), std::invalid_argument);

    bad = sample_params();
    bad.left = -1;
    REQUIRE_THROWS_AS(encode_udp_announce_request(0, 0, bad, 0), std::invalid_argument);
}

TEST_CASE("a valid connect reply yields the connection id", "[tracker][udp]") {
    const Bytes packet = from_hex("00 00 00 00   12 34 56 78   11 22 33 44 55 66 77 88");

    const std::optional<std::uint64_t> id = decode_udp_connect_response(packet, mine);

    REQUIRE(id.has_value());
    REQUIRE(*id == std::uint64_t{0x1122334455667788});
}

TEST_CASE("a connect reply of the wrong length is an error", "[tracker][udp]") {
    const Bytes good = from_hex("00 00 00 00   12 34 56 78   11 22 33 44 55 66 77 88");
    REQUIRE(decode_udp_connect_response(good, mine).has_value());

    const Bytes shorter(good.begin(), good.end() - 1);
    REQUIRE_THROWS_AS(decode_udp_connect_response(shorter, mine), TrackerError);

    Bytes longer = good;
    longer.push_back(0);
    REQUIRE_THROWS_AS(decode_udp_connect_response(longer, mine), TrackerError);

    REQUIRE_THROWS_AS(decode_udp_connect_response(reply(0, mine), mine), TrackerError);
}

TEST_CASE("packets that are not replies to our request are ignored", "[tracker][udp]") {
    const Bytes connect_tail = from_hex("11 22 33 44 55 66 77 88");
    const Bytes announce_body = announce_tail(1800, 2, 5, {});

    // Another transaction id: it belongs to someone else, or it is forged.
    REQUIRE_FALSE(decode_udp_connect_response(reply(0, other, connect_tail), mine).has_value());
    REQUIRE_FALSE(decode_udp_announce_response(reply(1, other, announce_body), mine).has_value());

    // An error packet is only believed if it carries OUR transaction id.
    REQUIRE_FALSE(
        decode_udp_connect_response(reply(3, other, bytes_of("go away")), mine).has_value());
    REQUIRE_FALSE(
        decode_udp_announce_response(reply(3, other, bytes_of("go away")), mine).has_value());

    // Too short to even hold the 8-byte header.
    for (std::size_t length = 0; length < 8; ++length) {
        const Bytes tiny(length, 0xFF);
        REQUIRE_FALSE(decode_udp_connect_response(tiny, mine).has_value());
        REQUIRE_FALSE(decode_udp_announce_response(tiny, mine).has_value());
    }
}

TEST_CASE("an error packet with our transaction id is a TrackerError", "[tracker][udp]") {
    const Bytes packet = reply(3, mine, bytes_of("torrent not registered"));

    REQUIRE_THROWS_AS(decode_udp_connect_response(packet, mine), TrackerError);
    REQUIRE_THROWS_AS(decode_udp_announce_response(packet, mine), TrackerError);

    try {
        static_cast<void>(decode_udp_announce_response(packet, mine));
        FAIL("expected a TrackerError");
    } catch (const TrackerError& e) {
        REQUIRE(std::string(e.what()).find("torrent not registered") != std::string::npos);
    }
}

TEST_CASE("the tracker's error text is made safe to print", "[tracker][udp]") {
    // An escape character, a control character and a byte above 0x7f.
    const std::string nasty = std::string("bad") + '\x1b' + "[31m" + '\x01' + "thing" + '\xff';

    try {
        static_cast<void>(decode_udp_announce_response(reply(3, mine, bytes_of(nasty)), mine));
        FAIL("expected a TrackerError");
    } catch (const TrackerError& e) {
        const std::string message = e.what();
        REQUIRE(message.find("bad?[31m?thing?") != std::string::npos);
        REQUIRE(message.find('\x1b') == std::string::npos);
    }

    // A very long message is cut.
    try {
        static_cast<void>(
            decode_udp_connect_response(reply(3, mine, bytes_of(std::string(1000, 'x'))), mine));
        FAIL("expected a TrackerError");
    } catch (const TrackerError& e) {
        REQUIRE(std::string(e.what()).size() < 300);
    }
}

TEST_CASE("a reply of the wrong kind is an error", "[tracker][udp]") {
    const Bytes connect_tail = from_hex("11 22 33 44 55 66 77 88");

    // An announce reply where a connect reply is expected, and the other way round.
    REQUIRE_THROWS_AS(
        decode_udp_connect_response(reply(1, mine, announce_tail(1800, 0, 0, {})), mine),
        TrackerError);
    REQUIRE_THROWS_AS(decode_udp_announce_response(reply(0, mine, connect_tail), mine),
                      TrackerError);

    // Scrape (2) and actions that do not exist.
    REQUIRE_THROWS_AS(decode_udp_connect_response(reply(2, mine, connect_tail), mine),
                      TrackerError);
    REQUIRE_THROWS_AS(decode_udp_announce_response(reply(99, mine), mine), TrackerError);
    REQUIRE_THROWS_AS(decode_udp_announce_response(reply(0xFFFFFFFF, mine), mine), TrackerError);
}

TEST_CASE("a valid announce reply is decoded", "[tracker][udp]") {
    const Bytes packet = from_hex(
        "00 00 00 01   12 34 56 78"  // action: announce, our transaction id
        "   00 00 07 08"             // interval: 1800
        "   00 00 00 02"             // leechers
        "   00 00 00 05"             // seeders
        "   0A 00 00 05 C8 D5"       // 10.0.0.5:51413
        "   C0 A8 01 0A 1A E1");     // 192.168.1.10:6881

    const std::optional<TrackerResponse> r = decode_udp_announce_response(packet, mine);

    REQUIRE(r.has_value());
    REQUIRE(r->interval == std::chrono::seconds(1800));
    REQUIRE(r->incomplete == 2);  // leechers come BEFORE seeders on the wire
    REQUIRE(r->complete == 5);
    REQUIRE(r->peers == std::vector<Peer>{{"10.0.0.5", 51413}, {"192.168.1.10", 6881}});
}

TEST_CASE("an announce reply may carry no peers", "[tracker][udp]") {
    const Bytes packet = reply(1, mine, announce_tail(900, 0, 0, {}));
    REQUIRE(packet.size() == 20);

    const std::optional<TrackerResponse> r = decode_udp_announce_response(packet, mine);

    REQUIRE(r.has_value());
    REQUIRE(r->interval == std::chrono::seconds(900));
    REQUIRE(r->peers.empty());
}

TEST_CASE("an announce reply must be 20 bytes plus six per peer", "[tracker][udp]") {
    const std::vector<std::size_t> good_sizes = {20, 26, 32, 140};
    const std::vector<std::size_t> bad_sizes = {8, 12, 19, 21, 25, 27, 139};

    for (const std::size_t total : good_sizes) {
        INFO("size: " << total);
        REQUIRE_NOTHROW(decode_udp_announce_response(reply(1, mine, Bytes(total - 8, 0)), mine));
    }
    for (const std::size_t total : bad_sizes) {
        INFO("size: " << total);
        REQUIRE_THROWS_AS(decode_udp_announce_response(reply(1, mine, Bytes(total - 8, 0)), mine),
                          TrackerError);
    }
}

TEST_CASE("the announce interval is clamped like the HTTP one", "[tracker][udp]") {
    const auto interval_for = [](std::uint32_t seconds) {
        const auto r =
            decode_udp_announce_response(reply(1, mine, announce_tail(seconds, 0, 0, {})), mine);
        REQUIRE(r.has_value());
        return r->interval;
    };

    REQUIRE(interval_for(0) == mt::min_announce_interval);
    REQUIRE(interval_for(59) == mt::min_announce_interval);
    REQUIRE(interval_for(60) == std::chrono::seconds(60));
    REQUIRE(interval_for(3600) == std::chrono::seconds(3600));
    REQUIRE(interval_for(3601) == mt::max_announce_interval);
    REQUIRE(interval_for(0xFFFFFFFF) == mt::max_announce_interval);
}

TEST_CASE("unusable peers are skipped and the count is capped", "[tracker][udp]") {
    const Bytes peers = join({
        compact_peer(10, 0, 0, 5, 6881),         // good
        compact_peer(1, 2, 3, 4, 0),             // port 0
        compact_peer(0, 0, 0, 0, 6881),          // 0.0.0.0
        compact_peer(255, 255, 255, 255, 6881),  // broadcast
        compact_peer(224, 0, 0, 1, 6881),        // multicast
        compact_peer(127, 0, 0, 1, 6881),        // loopback: kept
    });
    const auto r =
        decode_udp_announce_response(reply(1, mine, announce_tail(1800, 0, 0, peers)), mine);
    REQUIRE(r.has_value());
    REQUIRE(r->peers == std::vector<Peer>{{"10.0.0.5", 6881}, {"127.0.0.1", 6881}});

    Bytes many;
    for (int i = 0; i < 500; ++i) {
        const Bytes peer = compact_peer(10, 0, static_cast<std::uint8_t>(i / 250),
                                        static_cast<std::uint8_t>(i % 250 + 1), 6881);
        many.insert(many.end(), peer.begin(), peer.end());
    }
    const auto capped =
        decode_udp_announce_response(reply(1, mine, announce_tail(1800, 0, 0, many)), mine);
    REQUIRE(capped.has_value());
    REQUIRE(capped->peers.size() == mt::max_peers_per_response);
    REQUIRE(capped->peers.front().ip == "10.0.0.1");
}