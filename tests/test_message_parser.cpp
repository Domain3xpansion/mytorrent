#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "hex.hpp"
#include "peer/message_parser.hpp"
#include "peer/messages.hpp"
#include "support.hpp"
#include "util/bytes.hpp"

using mt::encode_message;
using mt::Message;
using mt::MessageParser;
using mt::ParseResult;
using mt::ParseStatus;
using support::from_hex;

namespace {

using Bytes = std::vector<std::uint8_t>;

Bytes concat(const std::vector<Bytes>& parts) {
    Bytes out;
    for (const Bytes& part : parts) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

void feed_hex(MessageParser& parser, std::string_view hex) {
    const Bytes bytes = from_hex(hex);
    parser.feed(bytes);
}

// Takes every message the parser can deliver right now. Each one is re-encoded AT
// ONCE, because the views inside a message die at the next call.
std::vector<Bytes> drain(MessageParser& parser) {
    std::vector<Bytes> out;
    for (;;) {
        const ParseResult result = parser.next();
        if (result.status != ParseStatus::message) {
            return out;
        }
        out.push_back(encode_message(result.message));
    }
}

// The stream from the paper exercise: keep-alive, have 5, choke (18 bytes).
Bytes small_stream() {
    return from_hex("00 00 00 00   00 00 00 05 04 00 00 00 05   00 00 00 01 00");
}

std::vector<Bytes> small_expected() {
    return {from_hex("00 00 00 00"), from_hex("00 00 00 05 04 00 00 00 05"),
            from_hex("00 00 00 01 00")};
}

}  // namespace

TEST_CASE("the length limit depends on the torrent", "[peer][parser]") {
    REQUIRE(mt::max_piece_message_length == 16393);
    REQUIRE(mt::message_length_slack == 64);

    REQUIRE(mt::max_message_length_for(0) == 16457);       // a full piece message sets the limit
    REQUIRE(mt::max_message_length_for(4) == 16457);       // multi.torrent
    REQUIRE(mt::max_message_length_for(10000) == 16457);
    REQUIRE(mt::max_message_length_for(131136) == 16457);  // the bitfield is exactly 16393
    REQUIRE(mt::max_message_length_for(131137) == 16458);  // from here the bitfield sets it
    REQUIRE(mt::max_message_length_for(200000) == 25065);  // 1 + 25000 + 64

    // No overflow, even for absurd piece counts.
    REQUIRE(mt::max_message_length_for(std::numeric_limits<std::size_t>::max()) ==
            (std::size_t{1} << 61) + 65);
}

TEST_CASE("a stream is cut into messages", "[peer][parser]") {
    MessageParser parser(1000);
    parser.feed(small_stream());

    // These messages hold no views, so keeping them across calls is safe.
    const ParseResult first = parser.next();
    REQUIRE(first.status == ParseStatus::message);
    REQUIRE(std::holds_alternative<mt::KeepAlive>(first.message));

    const ParseResult second = parser.next();
    REQUIRE(second.status == ParseStatus::message);
    const auto* have = std::get_if<mt::Have>(&second.message);
    REQUIRE(have != nullptr);
    REQUIRE(have->piece == 5);

    const ParseResult third = parser.next();
    REQUIRE(third.status == ParseStatus::message);
    REQUIRE(std::holds_alternative<mt::Choke>(third.message));

    REQUIRE(parser.next().status == ParseStatus::need_more);
    REQUIRE(parser.next().status == ParseStatus::need_more);  // asking again changes nothing
    REQUIRE(parser.buffered_bytes() == 0);
    REQUIRE_FALSE(parser.failed());
}

TEST_CASE("each message appears when its last byte arrives", "[peer][parser]") {
    MessageParser parser(1000);
    const Bytes stream = small_stream();

    std::vector<std::size_t> completed_at;  // 1-based byte numbers
    std::vector<Bytes> messages;
    for (std::size_t i = 0; i < stream.size(); ++i) {
        parser.feed(std::span<const std::uint8_t>(stream.data() + i, 1));
        for (Bytes& wire : drain(parser)) {
            completed_at.push_back(i + 1);
            messages.push_back(std::move(wire));
        }
    }

    // Exercise 2: after bytes 4, 13 and 18, and at no other time.
    REQUIRE(completed_at == std::vector<std::size_t>{4, 13, 18});
    REQUIRE(messages == small_expected());
    REQUIRE(parser.buffered_bytes() == 0);
}

TEST_CASE("every way of cutting the stream in two gives the same messages",
          "[peer][parser]") {
    const Bytes stream = small_stream();

    for (std::size_t split = 0; split <= stream.size(); ++split) {
        INFO("split after byte " << split);
        MessageParser parser(1000);
        std::vector<Bytes> got;

        parser.feed(std::span<const std::uint8_t>(stream.data(), split));
        for (Bytes& wire : drain(parser)) {
            got.push_back(std::move(wire));
        }
        parser.feed(std::span<const std::uint8_t>(stream.data() + split, stream.size() - split));
        for (Bytes& wire : drain(parser)) {
            got.push_back(std::move(wire));
        }

        REQUIRE(got == small_expected());
        REQUIRE(parser.buffered_bytes() == 0);
    }
}

TEST_CASE("chunks of 5, 7 and 6 bytes", "[peer][parser]") {
    // The exercise: a cut inside a length prefix, then a message split in two.
    MessageParser parser(1000);
    const Bytes stream = small_stream();
    const std::span<const std::uint8_t> all(stream);

    parser.feed(all.subspan(0, 5));
    const std::vector<Bytes> after_first = drain(parser);
    REQUIRE(after_first == std::vector<Bytes>{from_hex("00 00 00 00")});
    REQUIRE(parser.buffered_bytes() == 1);  // the first byte of the next prefix

    parser.feed(all.subspan(5, 7));
    REQUIRE(drain(parser).empty());         // the prefix says 5, but 9 bytes are needed
    REQUIRE(parser.buffered_bytes() == 8);

    parser.feed(all.subspan(12, 6));
    const std::vector<Bytes> after_third = drain(parser);
    REQUIRE(after_third ==
            std::vector<Bytes>{from_hex("00 00 00 05 04 00 00 00 05"), from_hex("00 00 00 01 00")});
    REQUIRE(parser.buffered_bytes() == 0);
}

TEST_CASE("any chunk size gives the same messages", "[peer][parser]") {
    const Bytes bits = from_hex("90 80");
    const Bytes block = support::pattern(300);
    const std::vector<Message> messages = {
        mt::KeepAlive{},       mt::Unchoke{},         mt::Interested{},
        mt::Have{5},           mt::BitfieldMessage{bits}, mt::Request{1, 2, 3},
        mt::PieceMessage{7, 8, block}, mt::KeepAlive{},   mt::Cancel{4, 5, 6},
        mt::PortMessage{6881}, mt::Choke{},           mt::KeepAlive{},
        mt::NotInterested{},
    };

    std::vector<Bytes> expected;
    for (const Message& message : messages) {
        expected.push_back(encode_message(message));
    }
    const Bytes stream = concat(expected);

    const std::vector<std::size_t> chunk_sizes = {1, 2, 3, 4, 5, 7, 13, 64, 1000, stream.size()};
    for (const std::size_t chunk : chunk_sizes) {
        INFO("chunk size: " << chunk);
        MessageParser parser(1000);
        std::vector<Bytes> got;

        for (std::size_t pos = 0; pos < stream.size(); pos += chunk) {
            const std::size_t count = std::min(chunk, stream.size() - pos);
            parser.feed(std::span<const std::uint8_t>(stream.data() + pos, count));
            for (Bytes& wire : drain(parser)) {
                got.push_back(std::move(wire));
            }
        }

        REQUIRE(got == expected);
        REQUIRE_FALSE(parser.failed());
        REQUIRE(parser.buffered_bytes() == 0);
    }
}

TEST_CASE("the limit is inclusive and judged when the prefix is complete", "[peer][parser]") {
    constexpr std::size_t limit = 16457;  // 0x4049

    SECTION("exactly at the limit: accepted, the parser waits for the body") {
        MessageParser parser(limit);
        feed_hex(parser, "00 00 40 49");

        REQUIRE(parser.next().status == ParseStatus::need_more);
        REQUIRE_FALSE(parser.failed());
        REQUIRE(parser.buffered_bytes() == 4);
    }

    SECTION("one over the limit: refused at once") {
        MessageParser parser(limit);
        feed_hex(parser, "00 00 40 4A");

        const ParseResult result = parser.next();
        REQUIRE(result.status == ParseStatus::error);
        REQUIRE_FALSE(result.error.empty());
        REQUIRE(parser.failed());
    }

    SECTION("a prefix of 4 GiB is refused at the fourth byte, not before") {
        const Bytes prefix = from_hex("FF FF FF FF");
        MessageParser parser(limit);

        for (std::size_t i = 0; i < prefix.size(); ++i) {
            parser.feed(std::span<const std::uint8_t>(prefix.data() + i, 1));
            const ParseResult result = parser.next();
            INFO("after prefix byte " << i + 1);
            REQUIRE(result.status == (i + 1 < prefix.size() ? ParseStatus::need_more
                                                            : ParseStatus::error));
        }
        REQUIRE(parser.failed());
    }
}

TEST_CASE("a message of exactly the limit passes, with one byte less of limit it fails",
          "[peer][parser]") {
    const Bytes bits(16456, 0xA5);
    const Bytes wire = encode_message(mt::BitfieldMessage{bits});
    REQUIRE(mt::read_be32(wire, 0) == 16457);  // 1 (id) + 16456

    {
        MessageParser parser(16457);
        parser.feed(wire);
        const ParseResult result = parser.next();
        REQUIRE(result.status == ParseStatus::message);
        const auto* bitfield = std::get_if<mt::BitfieldMessage>(&result.message);
        REQUIRE(bitfield != nullptr);
        REQUIRE(bitfield->bits.size() == 16456);
    }
    {
        MessageParser parser(16456);
        parser.feed(wire);
        REQUIRE(parser.next().status == ParseStatus::error);
    }
}

TEST_CASE("the limit for a big torrent lets its bitfield through", "[peer][parser]") {
    // 200,000 pieces: the bitfield is 25000 bytes, far above a full piece message.
    const Bytes bits(25000, 0x80);
    const Bytes wire = encode_message(mt::BitfieldMessage{bits});

    MessageParser big(mt::max_message_length_for(200000));
    big.feed(wire);
    REQUIRE(big.next().status == ParseStatus::message);

    // The limit of a small torrent (multi.torrent) refuses it.
    MessageParser small(mt::max_message_length_for(4));
    small.feed(wire);
    REQUIRE(small.next().status == ParseStatus::error);
}

TEST_CASE("an oversize prefix is refused before any body arrives", "[peer][parser]") {
    MessageParser parser(16457);
    feed_hex(parser, "00 10 00 00");  // 1 MiB announced, nothing else sent

    REQUIRE(parser.next().status == ParseStatus::error);
    REQUIRE(parser.failed());
    REQUIRE(parser.buffered_bytes() == 0);  // nothing is held on to
}

TEST_CASE("a message with the wrong size for its type is a protocol error", "[peer][parser]") {
    MessageParser parser(1000);
    feed_hex(parser, "00 00 00 03 04 00 00");  // a have with 2 payload bytes instead of 4

    const ParseResult result = parser.next();
    REQUIRE(result.status == ParseStatus::error);
    REQUIRE_FALSE(result.error.empty());
    REQUIRE(parser.failed());
}

TEST_CASE("a failed parser stays failed", "[peer][parser]") {
    MessageParser parser(1000);
    feed_hex(parser, "00 00 00 03 04 00 00   00 00 00 00");  // a broken message, then a keep-alive

    const ParseResult first = parser.next();
    REQUIRE(first.status == ParseStatus::error);
    REQUIRE(parser.failed());
    REQUIRE(parser.buffered_bytes() == 0);

    // The stream cannot be put back into step: later bytes are ignored, and the
    // keep-alive that followed the broken message is never delivered.
    feed_hex(parser, "00 00 00 00");
    const ParseResult second = parser.next();
    REQUIRE(second.status == ParseStatus::error);
    REQUIRE(second.error == first.error);
    REQUIRE(parser.buffered_bytes() == 0);
}

TEST_CASE("unknown ids are delivered to the caller", "[peer][parser]") {
    MessageParser parser(1000);
    feed_hex(parser, "00 00 00 04 14 00 01 02");  // id 20 (the extension protocol), 3 payload bytes

    const ParseResult result = parser.next();
    REQUIRE(result.status == ParseStatus::message);
    const auto* unknown = std::get_if<mt::UnknownMessage>(&result.message);
    REQUIRE(unknown != nullptr);
    REQUIRE(unknown->id == 20);
    REQUIRE(unknown->payload_size == 3);

    REQUIRE(parser.next().status == ParseStatus::need_more);
    REQUIRE_FALSE(parser.failed());
}

TEST_CASE("a limit of zero allows only keep-alives", "[peer][parser]") {
    {
        MessageParser parser(0);
        feed_hex(parser, "00 00 00 00");
        const ParseResult result = parser.next();
        REQUIRE(result.status == ParseStatus::message);
        REQUIRE(std::holds_alternative<mt::KeepAlive>(result.message));
    }
    {
        MessageParser parser(0);
        feed_hex(parser, "00 00 00 01 00");  // a choke: length 1 is over the limit
        REQUIRE(parser.next().status == ParseStatus::error);
    }
}

TEST_CASE("a partial prefix is kept and nothing is returned", "[peer][parser]") {
    MessageParser parser(1000);

    feed_hex(parser, "00 00 00");  // three of the four prefix bytes
    for (int i = 0; i < 3; ++i) {
        REQUIRE(parser.next().status == ParseStatus::need_more);
        REQUIRE(parser.buffered_bytes() == 3);
    }

    feed_hex(parser, "05");  // the prefix is complete (length 5), the body is missing
    REQUIRE(parser.next().status == ParseStatus::need_more);
    REQUIRE(parser.buffered_bytes() == 4);

    feed_hex(parser, "04 00 00 00 07");
    const ParseResult result = parser.next();
    REQUIRE(result.status == ParseStatus::message);
    const auto* have = std::get_if<mt::Have>(&result.message);
    REQUIRE(have != nullptr);
    REQUIRE(have->piece == 7);
    REQUIRE(parser.buffered_bytes() == 0);
}

TEST_CASE("undelivered bytes stay buffered", "[peer][parser]") {
    const Bytes first = from_hex("00 00 00 05 04 00 00 00 01");  // have 1: 9 bytes
    const Bytes second = from_hex("00 00 00 01 02");              // interested: 5 bytes
    const Bytes both = concat({first, second});

    MessageParser parser(1000);
    parser.feed(both);
    REQUIRE(parser.buffered_bytes() == 14);

    REQUIRE(parser.next().status == ParseStatus::message);
    REQUIRE(parser.buffered_bytes() == 5);  // the delivered message no longer counts

    REQUIRE(parser.next().status == ParseStatus::message);
    REQUIRE(parser.buffered_bytes() == 0);
}

TEST_CASE("a block copied in time survives later input", "[peer][parser]") {
    const Bytes block_a = support::pattern(1000, 0);
    const Bytes block_b = support::pattern(1000, 5000);
    const Bytes wire_a = encode_message(mt::PieceMessage{1, 0, block_a});
    const Bytes wire_b = encode_message(mt::PieceMessage{2, 0, block_b});

    MessageParser parser(2000);

    parser.feed(wire_a);
    const ParseResult result_a = parser.next();
    REQUIRE(result_a.status == ParseStatus::message);
    const auto* piece_a = std::get_if<mt::PieceMessage>(&result_a.message);
    REQUIRE(piece_a != nullptr);
    REQUIRE(piece_a->block.size() == 1000);
    const Bytes copy_a(piece_a->block.begin(), piece_a->block.end());  // copied NOW

    // From here on the view inside result_a must not be touched: the next call
    // releases the bytes it points into, and feed() may move the buffer.
    parser.feed(wire_b);
    const ParseResult result_b = parser.next();
    REQUIRE(result_b.status == ParseStatus::message);
    const auto* piece_b = std::get_if<mt::PieceMessage>(&result_b.message);
    REQUIRE(piece_b != nullptr);
    const Bytes copy_b(piece_b->block.begin(), piece_b->block.end());

    REQUIRE(support::same(copy_a, block_a));
    REQUIRE(support::same(copy_b, block_b));
    REQUIRE(piece_a != nullptr);
    REQUIRE(piece_b->piece == 2);
}

TEST_CASE("a megabyte of keep-alives is handled without piling up", "[peer][parser]") {
    const Bytes stream(1024 * 1024, 0x00);  // 262144 keep-alives, four zero bytes each

    MessageParser parser(16457);
    parser.feed(stream);

    std::size_t count = 0;
    bool all_keep_alives = true;
    for (;;) {
        const ParseResult result = parser.next();
        if (result.status != ParseStatus::message) {
            REQUIRE(result.status == ParseStatus::need_more);
            break;
        }
        ++count;
        if (!std::holds_alternative<mt::KeepAlive>(result.message)) {
            all_keep_alives = false;
        }
    }

    REQUIRE(count == 262144);
    REQUIRE(all_keep_alives);
    REQUIRE(parser.buffered_bytes() == 0);
    REQUIRE_FALSE(parser.failed());
}

TEST_CASE("feeding right after a delivery releases the delivered bytes", "[peer][parser]") {
    // The caller delivers a message and feeds more WITHOUT asking for the next one.
    // The delivered message's bytes must not pile up.
    const Bytes wire = from_hex("00 00 00 05 04 00 00 00 01");  // have 1: 9 bytes

    MessageParser parser(1000);
    parser.feed(wire);
    REQUIRE(parser.next().status == ParseStatus::message);
    REQUIRE(parser.buffered_bytes() == 0);

    // Many rounds of "feed one message, take one message, never call next() again
    // in between". If feed() did not release the delivered bytes, the buffer would
    // keep growing, and buffered_bytes() counts only undelivered bytes either way,
    // so the next message must still decode correctly each round.
    for (int round = 0; round < 1000; ++round) {
        parser.feed(wire);
        const ParseResult result = parser.next();
        REQUIRE(result.status == ParseStatus::message);
        const auto* have = std::get_if<mt::Have>(&result.message);
        REQUIRE(have != nullptr);
        REQUIRE(have->piece == 1);
        REQUIRE(parser.buffered_bytes() == 0);
    }
}