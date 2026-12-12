#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <variant>
#include <vector>

#include "hex.hpp"
#include "peer/messages.hpp"
#include "util/bytes.hpp"

using mt::decode_message;
using mt::encode_message;
using mt::Message;
using support::from_hex;

namespace {

using Bytes = std::vector<std::uint8_t>;

// The alternative T of a decoded message, or a failed test.
template <typename T>
const T& as(const std::optional<Message>& decoded) {
    REQUIRE(decoded.has_value());
    const T* alternative = std::get_if<T>(&*decoded);
    REQUIRE(alternative != nullptr);
    return *alternative;
}

// Owns the bytes of a body AND the message decoded from them. A message can hold
// views into its body, so the two must live, and stay put, together.
struct Decoded {
    explicit Decoded(std::string_view hex)
        : body(from_hex(hex)), message(decode_message(body)) {}

    Decoded(const Decoded&) = delete;
    Decoded& operator=(const Decoded&) = delete;

    Bytes body;  // declared first, so it is initialised first
    std::optional<Message> message;
};

}  // namespace

TEST_CASE("messages encode to the exact wire bytes", "[peer][messages]") {
    // The byte strings from the paper exercises.
    REQUIRE(encode_message(mt::KeepAlive{}) == from_hex("00 00 00 00"));
    REQUIRE(encode_message(mt::Choke{}) == from_hex("00 00 00 01 00"));
    REQUIRE(encode_message(mt::Unchoke{}) == from_hex("00 00 00 01 01"));
    REQUIRE(encode_message(mt::Interested{}) == from_hex("00 00 00 01 02"));
    REQUIRE(encode_message(mt::NotInterested{}) == from_hex("00 00 00 01 03"));
    REQUIRE(encode_message(mt::Have{3}) == from_hex("00 00 00 05 04 00 00 00 03"));

    const Bytes bits = from_hex("90");
    REQUIRE(encode_message(mt::BitfieldMessage{bits}) == from_hex("00 00 00 02 05 90"));

    REQUIRE(encode_message(mt::Request{1, 16384, 16384}) ==
            from_hex("00 00 00 0D 06 00 00 00 01 00 00 40 00 00 00 40 00"));
    REQUIRE(encode_message(mt::Cancel{1, 16384, 16384}) ==
            from_hex("00 00 00 0D 08 00 00 00 01 00 00 40 00 00 00 40 00"));

    const Bytes block = from_hex("AA BB");
    REQUIRE(encode_message(mt::PieceMessage{2, 0, block}) ==
            from_hex("00 00 00 0B 07 00 00 00 02 00 00 00 00 AA BB"));

    REQUIRE(encode_message(mt::PortMessage{6881}) == from_hex("00 00 00 03 09 1A E1"));
}

TEST_CASE("an encoded piece message does not depend on the sender's buffer",
          "[peer][messages]") {
    Bytes block = from_hex("AA BB");
    const Bytes encoded = encode_message(mt::PieceMessage{2, 0, block});

    block[0] = 0x00;  // change the source afterwards

    REQUIRE(encoded == from_hex("00 00 00 0B 07 00 00 00 02 00 00 00 00 AA BB"));
}

TEST_CASE("a full-size block makes a 16397-byte message", "[peer][messages]") {
    const Bytes block(16384, 0x5A);
    const Bytes encoded = encode_message(mt::PieceMessage{0, 0, block});

    REQUIRE(encoded.size() == 16397);          // 4 (prefix) + 1 (id) + 8 + 16384
    REQUIRE(mt::read_be32(encoded, 0) == 16393);  // the prefix counts all but itself
    REQUIRE(encoded[4] == 7);
    REQUIRE(Bytes(encoded.begin() + 13, encoded.end()) == block);
}

TEST_CASE("bodies decode to the right messages", "[peer][messages]") {
    SECTION("choke, unchoke, interested, not interested") {
        const Decoded choke("00");
        as<mt::Choke>(choke.message);
        const Decoded unchoke("01");
        as<mt::Unchoke>(unchoke.message);
        const Decoded interested("02");
        as<mt::Interested>(interested.message);
        const Decoded not_interested("03");
        as<mt::NotInterested>(not_interested.message);
    }

    SECTION("have") {
        const Decoded d("04 00 00 00 03");
        REQUIRE(as<mt::Have>(d.message).piece == 3);
    }

    SECTION("bitfield") {
        const Decoded d("05 90 80");
        const mt::BitfieldMessage& b = as<mt::BitfieldMessage>(d.message);
        REQUIRE(Bytes(b.bits.begin(), b.bits.end()) == from_hex("90 80"));
    }

    SECTION("request") {
        const Decoded d("06 00 00 00 01 00 00 40 00 00 00 40 00");
        const mt::Request& r = as<mt::Request>(d.message);
        REQUIRE(r.piece == 1);
        REQUIRE(r.begin == 16384);
        REQUIRE(r.length == 16384);
    }

    SECTION("piece") {
        const Decoded d("07 00 00 00 02 00 00 00 00 AA BB");
        const mt::PieceMessage& p = as<mt::PieceMessage>(d.message);
        REQUIRE(p.piece == 2);
        REQUIRE(p.begin == 0);
        REQUIRE(Bytes(p.block.begin(), p.block.end()) == from_hex("AA BB"));
    }

    SECTION("cancel") {
        const Decoded d("08 00 00 00 01 00 00 40 00 00 00 40 00");
        const mt::Cancel& c = as<mt::Cancel>(d.message);
        REQUIRE(c.piece == 1);
        REQUIRE(c.begin == 16384);
        REQUIRE(c.length == 16384);
    }

    SECTION("port") {
        const Decoded d("09 1A E1");
        REQUIRE(as<mt::PortMessage>(d.message).port == 6881);
    }

    SECTION("values with the top bit set are not sign-extended") {
        const Decoded d("06 FF FF FF FF 80 00 00 00 00 00 00 01");
        const mt::Request& r = as<mt::Request>(d.message);
        REQUIRE(r.piece == 0xFFFFFFFFu);
        REQUIRE(r.begin == 0x80000000u);
        REQUIRE(r.length == 1);
    }
}

TEST_CASE("the payload size rule holds for every id and every size", "[peer][messages]") {
    // The rule, written out independently of the decoder.
    const auto payload_is_valid = [](std::uint8_t id, std::size_t n) {
        switch (id) {
            case 0:
            case 1:
            case 2:
            case 3:
                return n == 0;
            case 4:
                return n == 4;
            case 5:
                return true;  // any length: the caller checks it against the piece count
            case 6:
            case 8:
                return n == 12;
            case 7:
                return n >= 8;
            case 9:
                return n == 2;
            default:
                return true;  // unknown ids are always skipped
        }
    };

    for (int id = 0; id < 256; ++id) {
        for (std::size_t n = 0; n <= 20; ++n) {
            Bytes body(1 + n, 0x00);
            body[0] = static_cast<std::uint8_t>(id);

            INFO("id: " << id << ", payload size: " << n);
            REQUIRE(decode_message(body).has_value() ==
                    payload_is_valid(static_cast<std::uint8_t>(id), n));
        }
    }
}

TEST_CASE("known messages with missing or extra bytes are violations", "[peer][messages]") {
    const std::vector<std::string_view> bad = {
        "00 01",                                       // choke with a payload byte
        "01 00",                                       // unchoke with a payload byte
        "02 00",                                       // interested with a payload byte
        "03 00",                                       // not interested with a payload byte
        "04 00 00 00",                                 // have, one byte short
        "04 00 00 00 03 FF",                           // have, one byte too long
        "06 00 00 00 01 00 00 40 00",                  // request without its length
        "06 00 00 00 01 00 00 40 00 00 00 40 00 00",   // request, one byte too long
        "08 00 00 00 01 00 00 40 00",                  // cancel without its length
        "07 00 00 00 02 00 00 00",                     // piece with a cut-off begin
        "07",                                          // piece with nothing after the id
        "09 1A",                                       // port, one byte short
        "09 1A E1 00",                                 // port, one byte too long
    };

    for (const std::string_view hex : bad) {
        INFO("body: " << hex);
        const Bytes body = from_hex(hex);
        REQUIRE_FALSE(decode_message(body).has_value());
    }
}

TEST_CASE("an empty body is a violation", "[peer][messages]") {
    // A keep-alive has no body at all, so it never reaches the decoder.
    REQUIRE_FALSE(decode_message(std::span<const std::uint8_t>{}).has_value());
}

TEST_CASE("unknown ids are skipped, not rejected", "[peer][messages]") {
    // 20 is the extension protocol (BEP 10): legitimate, but not implemented here.
    const Decoded extension("14 00 01 02");
    const mt::UnknownMessage& u = as<mt::UnknownMessage>(extension.message);
    REQUIRE(u.id == 20);
    REQUIRE(u.payload_size == 3);

    const Decoded bare("0A");
    REQUIRE(as<mt::UnknownMessage>(bare.message).id == 10);
    REQUIRE(as<mt::UnknownMessage>(bare.message).payload_size == 0);

    const Decoded high("FF 00 00 00 00 00 00 00 00 00 00");  // id 255 and 10 payload bytes
    REQUIRE(as<mt::UnknownMessage>(high.message).id == 255);
    REQUIRE(as<mt::UnknownMessage>(high.message).payload_size == 10);
}

TEST_CASE("a piece message may have an empty block", "[peer][messages]") {
    // Structurally valid. Whether an empty block is acceptable is for a higher
    // layer: PieceManager already refuses it.
    const Decoded d("07 00 00 00 02 00 00 00 00");
    const mt::PieceMessage& p = as<mt::PieceMessage>(d.message);

    REQUIRE(p.piece == 2);
    REQUIRE(p.begin == 0);
    REQUIRE(p.block.empty());
}

TEST_CASE("decoded views point into the input, they are not copies", "[peer][messages]") {
    const Decoded piece("07 00 00 00 02 00 00 00 00 AA BB");
    const mt::PieceMessage& p = as<mt::PieceMessage>(piece.message);
    REQUIRE(p.block.data() == piece.body.data() + 9);
    REQUIRE(p.block.size() == 2);

    const Decoded bitfield("05 90");
    const mt::BitfieldMessage& b = as<mt::BitfieldMessage>(bitfield.message);
    REQUIRE(b.bits.data() == bitfield.body.data() + 1);

    // Because they are views, changing the input changes what they show. This is
    // why the buffer must outlive the message.
    Bytes body = from_hex("07 00 00 00 02 00 00 00 00 AA BB");
    const std::optional<Message> decoded = decode_message(body);
    const mt::PieceMessage& live = as<mt::PieceMessage>(decoded);
    REQUIRE(live.block[0] == 0xAA);
    body[9] = 0x11;
    REQUIRE(live.block[0] == 0x11);
}

TEST_CASE("every message survives an encode-decode round trip", "[peer][messages]") {
    const Bytes bits = from_hex("90 80");
    const Bytes block = from_hex("00 FF 10 20 30");

    // No keep-alive: it has no body to decode.
    const std::vector<Message> originals = {
        mt::Choke{},
        mt::Unchoke{},
        mt::Interested{},
        mt::NotInterested{},
        mt::Have{0xFFFFFFFF},
        mt::BitfieldMessage{bits},
        mt::Request{1, 2, 3},
        mt::Cancel{4, 5, 6},
        mt::PieceMessage{7, 8, block},
        mt::PortMessage{0xFFFF},
    };

    for (const Message& original : originals) {
        const Bytes wire = encode_message(original);
        REQUIRE(wire.size() >= 5);
        REQUIRE(mt::read_be32(wire, 0) == wire.size() - 4);

        const std::span<const std::uint8_t> body = std::span<const std::uint8_t>(wire).subspan(4);
        const std::optional<Message> decoded = decode_message(body);

        REQUIRE(decoded.has_value());
        REQUIRE(decoded->index() == original.index());
        REQUIRE(encode_message(*decoded) == wire);
    }
}

TEST_CASE("an unknown message cannot be encoded", "[peer][messages]") {
    REQUIRE_THROWS_AS(encode_message(mt::UnknownMessage{20, 3}), std::invalid_argument);
}