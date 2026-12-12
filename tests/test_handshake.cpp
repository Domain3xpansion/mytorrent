#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hex.hpp"
#include "peer/handshake.hpp"

using mt::decode_handshake;
using mt::encode_handshake;
using mt::Handshake;
using mt::HandshakeParse;
using mt::HandshakeStatus;
using mt::HandshakeVerdict;
using mt::verify_handshake;
using support::from_hex;

namespace {

using Bytes = std::vector<std::uint8_t>;

// The infohash of sample.torrent, as in the other tests.
mt::Sha1Hash sample_hash() {
    return {0x76, 0x03, 0x1c, 0xbb, 0xac, 0x03, 0xd0, 0xe7, 0x12, 0xe1,
            0x15, 0x2c, 0x3c, 0x4c, 0xd9, 0xed, 0xd7, 0xbe, 0x6c, 0xa0};
}

mt::PeerId peer_id_from(std::string_view text) {
    mt::PeerId id{};
    REQUIRE(text.size() == id.size());
    for (std::size_t i = 0; i < id.size(); ++i) {
        id[i] = static_cast<std::uint8_t>(text[i]);
    }
    return id;
}

Handshake sample_handshake() {
    Handshake h;
    h.info_hash = sample_hash();
    h.peer_id = peer_id_from("-MT0001-abcdefghijkl");
    return h;
}

Bytes sample_bytes() {
    const auto encoded = encode_handshake(sample_handshake());
    return Bytes(encoded.begin(), encoded.end());
}

}  // namespace

TEST_CASE("the handshake has the exact wire layout", "[peer][handshake]") {
    const auto packet = encode_handshake(sample_handshake());

    REQUIRE(packet.size() == 68);
    REQUIRE(Bytes(packet.begin(), packet.end()) ==
            from_hex("13"                                                           // 19: length of the name
                     " 42 69 74 54 6F 72 72 65 6E 74 20 70 72 6F 74 6F 63 6F 6C"    // "BitTorrent protocol"
                     " 00 00 00 00 00 00 00 00"                                     // reserved
                     " 76 03 1C BB AC 03 D0 E7 12 E1 15 2C 3C 4C D9 ED D7 BE 6C A0"  // info hash
                     " 2D 4D 54 30 30 30 31 2D 61 62 63 64 65 66 67 68 69 6A 6B 6C"));  // peer id
}

TEST_CASE("reserved bits are written and read as given", "[peer][handshake]") {
    Handshake h = sample_handshake();
    h.reserved = {0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x05};

    const auto packet = encode_handshake(h);
    REQUIRE(Bytes(packet.data() + 20, packet.data() + 28) == from_hex("00 00 00 00 00 10 00 05"));

    const HandshakeParse parsed = decode_handshake(packet);
    REQUIRE(parsed.status == HandshakeStatus::ok);
    REQUIRE(parsed.handshake.reserved == h.reserved);  // unknown bits are kept, not rejected
}

TEST_CASE("a handshake survives a round trip", "[peer][handshake]") {
    const Handshake original = sample_handshake();
    const auto packet = encode_handshake(original);

    const HandshakeParse parsed = decode_handshake(packet);

    REQUIRE(parsed.status == HandshakeStatus::ok);
    REQUIRE(parsed.consumed == 68);
    REQUIRE(parsed.handshake.reserved == original.reserved);
    REQUIRE(parsed.handshake.info_hash == original.info_hash);
    REQUIRE(parsed.handshake.peer_id == original.peer_id);
}

TEST_CASE("bytes after the handshake are left for the caller", "[peer][handshake]") {
    // Peers often send their bitfield right behind the handshake.
    const Bytes bitfield = from_hex("00 00 00 02 05 90");
    Bytes stream = sample_bytes();
    stream.insert(stream.end(), bitfield.begin(), bitfield.end());

    const HandshakeParse parsed = decode_handshake(stream);

    REQUIRE(parsed.status == HandshakeStatus::ok);
    REQUIRE(parsed.consumed == 68);
    REQUIRE(Bytes(stream.data() + parsed.consumed, stream.data() + stream.size()) == bitfield);
}

TEST_CASE("a partial handshake is incomplete, never an error", "[peer][handshake]") {
    const Bytes full = sample_bytes();

    for (std::size_t length = 0; length < full.size(); ++length) {
        INFO("length: " << length);
        const HandshakeParse parsed =
            decode_handshake(std::span<const std::uint8_t>(full.data(), length));
        REQUIRE(parsed.status == HandshakeStatus::incomplete);
        REQUIRE(parsed.consumed == 0);
    }
    REQUIRE(decode_handshake(full).status == HandshakeStatus::ok);
}

TEST_CASE("a wrong first byte is rejected at once", "[peer][handshake]") {
    const std::vector<std::uint8_t> wrong_first_bytes = {0x00, 0x12, 0x14, 'G', 0xFF};
    for (const std::uint8_t first : wrong_first_bytes) {
        INFO("first byte: " << static_cast<int>(first));
        const Bytes one{first};  // one byte is all we have seen so far
        const HandshakeParse parsed = decode_handshake(one);
        REQUIRE(parsed.status == HandshakeStatus::invalid);
        REQUIRE_FALSE(parsed.reason.empty());
        REQUIRE(parsed.consumed == 0);
    }

    // Somebody speaks HTTP to our port: one byte is enough to know.
    const std::string request = "GET / HTTP/1.1\r\n";
    const Bytes http(request.begin(), request.end());
    REQUIRE(decode_handshake(std::span<const std::uint8_t>(http.data(), 1)).status ==
            HandshakeStatus::invalid);
    REQUIRE(decode_handshake(http).status == HandshakeStatus::invalid);

    // The same goes for a full-length handshake whose first byte is wrong.
    Bytes full = sample_bytes();
    full[0] = 18;
    REQUIRE(decode_handshake(full).status == HandshakeStatus::invalid);
}

TEST_CASE("a wrong protocol name is noticed as soon as the wrong byte arrives",
          "[peer][handshake]") {
    // Byte 0 is the length, bytes 1..19 are the name. Change its last letter.
    Bytes wrong_end = sample_bytes();
    wrong_end[19] = 'L';  // "BitTorrent protocoL"

    REQUIRE(decode_handshake(std::span<const std::uint8_t>(wrong_end.data(), 19)).status ==
            HandshakeStatus::incomplete);  // the wrong letter has not arrived yet
    REQUIRE(decode_handshake(std::span<const std::uint8_t>(wrong_end.data(), 20)).status ==
            HandshakeStatus::invalid);     // and now it has
    REQUIRE(decode_handshake(wrong_end).status == HandshakeStatus::invalid);

    // The name is case sensitive: a wrong first letter is known after two bytes.
    Bytes lowercase = sample_bytes();
    lowercase[1] = 'b';  // "bitTorrent protocol"
    REQUIRE(decode_handshake(std::span<const std::uint8_t>(lowercase.data(), 2)).status ==
            HandshakeStatus::invalid);
    REQUIRE_FALSE(decode_handshake(lowercase).reason.empty());
}

TEST_CASE("a received handshake is checked against what we expected", "[peer][handshake]") {
    const Handshake received = sample_handshake();
    const mt::Sha1Hash expected = sample_hash();
    const mt::PeerId ours = peer_id_from("-MT0001-ZZZZZZZZZZZZ");

    REQUIRE(verify_handshake(received, expected, ours) == HandshakeVerdict::ok);

    // A different torrent.
    mt::Sha1Hash other = expected;
    other[19] = static_cast<std::uint8_t>(other[19] ^ 0x01);
    REQUIRE(verify_handshake(received, other, ours) == HandshakeVerdict::wrong_info_hash);

    // We have connected to ourselves.
    REQUIRE(verify_handshake(received, expected, received.peer_id) ==
            HandshakeVerdict::connected_to_self);

    // Both are wrong: the infohash is judged first.
    REQUIRE(verify_handshake(received, other, received.peer_id) ==
            HandshakeVerdict::wrong_info_hash);
}