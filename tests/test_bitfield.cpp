#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

#include "hex.hpp"
#include "peer/bitfield.hpp"

using mt::bitfield_length;
using mt::parse_bitfield;
using support::from_hex;

namespace {

using Bytes = std::vector<std::uint8_t>;
using Pieces = std::vector<std::size_t>;  // the indexes of the pieces that are set

std::optional<std::vector<bool>> parse(std::string_view hex, std::size_t piece_count) {
    const Bytes bits = from_hex(hex);
    return parse_bitfield(bits, piece_count);
}

Pieces pieces_in(const std::optional<std::vector<bool>>& set) {
    REQUIRE(set.has_value());
    Pieces out;
    for (std::size_t i = 0; i < set->size(); ++i) {
        if ((*set)[i]) {
            out.push_back(i);
        }
    }
    return out;
}

}  // namespace

TEST_CASE("a bitfield is as long as its pieces, rounded up to whole bytes", "[peer][bitfield]") {
    REQUIRE(bitfield_length(0) == 0);
    REQUIRE(bitfield_length(1) == 1);
    REQUIRE(bitfield_length(4) == 1);   // multi.torrent
    REQUIRE(bitfield_length(7) == 1);
    REQUIRE(bitfield_length(8) == 1);
    REQUIRE(bitfield_length(9) == 2);
    REQUIRE(bitfield_length(10) == 2);
    REQUIRE(bitfield_length(16) == 2);
    REQUIRE(bitfield_length(17) == 3);
    REQUIRE(bitfield_length(131136) == 16392);

    // No overflow: (n + 7) / 8 would wrap around here.
    REQUIRE(bitfield_length(std::numeric_limits<std::size_t>::max()) == (std::size_t{1} << 61));
}

TEST_CASE("the paper exercise: a torrent with 4 pieces", "[peer][bitfield]") {
    // The one byte holds pieces 0..3 in its top four bits. The low four bits are spare.
    REQUIRE(pieces_in(parse("90", 4)) == Pieces{0, 3});          // 1001 0000
    REQUIRE(pieces_in(parse("F0", 4)) == Pieces{0, 1, 2, 3});    // a seed
    REQUIRE(pieces_in(parse("00", 4)).empty());                   // a peer with nothing
    REQUIRE(parse("90", 4)->size() == 4);                         // the size is OUR piece count, not 8

    REQUIRE_FALSE(parse("9F", 4).has_value());    // spare bits set: it would claim pieces 4..7
    REQUIRE_FALSE(parse("91", 4).has_value());    // one spare bit is enough
    REQUIRE_FALSE(parse("90 00", 4).has_value()); // too long
    REQUIRE_FALSE(parse("", 4).has_value());      // too short
}

TEST_CASE("the paper exercise: a torrent with 10 pieces", "[peer][bitfield]") {
    // Two bytes: the second holds pieces 8 and 9 in its top two bits, six bits are spare.
    REQUIRE(pieces_in(parse("81 40", 10)) == Pieces{0, 7, 9});
    REQUIRE(pieces_in(parse("FF C0", 10)) ==
            Pieces{0, 1, 2, 3, 4, 5, 6, 7, 8, 9});  // everything

    REQUIRE_FALSE(parse("81 41", 10).has_value());  // the lowest bit of byte 1 would be piece 15
    REQUIRE_FALSE(parse("FF FF", 10).has_value());  // six spare bits set
    REQUIRE_FALSE(parse("81", 10).has_value());     // one byte short
    REQUIRE_FALSE(parse("81 40 00", 10).has_value());
}

TEST_CASE("piece 0 is the high bit of the first byte", "[peer][bitfield]") {
    REQUIRE(pieces_in(parse("80", 8)) == Pieces{0});
    REQUIRE(pieces_in(parse("40", 8)) == Pieces{1});
    REQUIRE(pieces_in(parse("01", 8)) == Pieces{7});
    REQUIRE(pieces_in(parse("00 80", 9)) == Pieces{8});
    REQUIRE(pieces_in(parse("00 01", 16)) == Pieces{15});
}

TEST_CASE("edge cases: one piece, a multiple of eight, no pieces", "[peer][bitfield]") {
    // One piece: only the top bit means anything.
    REQUIRE(pieces_in(parse("80", 1)) == Pieces{0});
    REQUIRE(pieces_in(parse("00", 1)).empty());
    REQUIRE_FALSE(parse("40", 1).has_value());
    REQUIRE_FALSE(parse("01", 1).has_value());
    REQUIRE_FALSE(parse("C0", 1).has_value());

    // A multiple of eight has no spare bits, so every byte value is allowed.
    REQUIRE(pieces_in(parse("A5", 8)) == Pieces{0, 2, 5, 7});
    REQUIRE(pieces_in(parse("FF", 8)).size() == 8);
    REQUIRE(pieces_in(parse("FF FF", 16)).size() == 16);
    REQUIRE_FALSE(parse("FF", 16).has_value());
    REQUIRE_FALSE(parse("FF FF 00", 16).has_value());

    // No pieces: no bytes. (parse_metainfo never produces this, but the function is total.)
    const auto none = parse("", 0);
    REQUIRE(none.has_value());
    REQUIRE(none->empty());
    REQUIRE_FALSE(parse("00", 0).has_value());
}

TEST_CASE("a wrong length is refused before anything is allocated", "[peer][bitfield]") {
    // Were the length checked after allocating vector<bool>(piece_count), this
    // would try to allocate 2 EiB.
    const Bytes tiny = from_hex("FF");
    const Bytes none;
    constexpr std::size_t absurd = std::numeric_limits<std::size_t>::max();

    REQUIRE_FALSE(parse_bitfield(tiny, absurd).has_value());
    REQUIRE_FALSE(parse_bitfield(none, absurd).has_value());
    REQUIRE_FALSE(parse_bitfield(tiny, std::size_t{1} << 40).has_value());
}

TEST_CASE("every bit pattern, for every small torrent", "[peer][bitfield]") {
    // For n pieces there are 2^(8 * bytes) possible payloads, and exactly 2^n of them
    // have all spare bits clear. The rule below is written independently of the parser.
    for (std::size_t n = 1; n <= 12; ++n) {
        const std::size_t bytes = bitfield_length(n);
        const std::size_t spare = 8 * bytes - n;
        const std::uint32_t spare_mask = (std::uint32_t{1} << spare) - 1;

        std::size_t accepted = 0;
        std::size_t wrong = 0;

        for (std::uint32_t pattern = 0; pattern < (std::uint32_t{1} << (8 * bytes)); ++pattern) {
            Bytes bits(bytes);
            for (std::size_t b = 0; b < bytes; ++b) {
                bits[b] = static_cast<std::uint8_t>(pattern >> (8 * (bytes - 1 - b)));  // big-endian
            }

            const bool should_accept = (pattern & spare_mask) == 0;
            const auto parsed = parse_bitfield(bits, n);

            if (parsed.has_value() != should_accept) {
                ++wrong;
                continue;
            }
            if (!parsed) {
                continue;
            }
            ++accepted;
            if (parsed->size() != n) {
                ++wrong;
                continue;
            }
            for (std::size_t i = 0; i < n; ++i) {
                const bool expected = ((pattern >> (8 * bytes - 1 - i)) & 1u) != 0;
                if ((*parsed)[i] != expected) {
                    ++wrong;
                    break;
                }
            }
        }

        INFO("pieces: " << n);
        REQUIRE(wrong == 0);
        REQUIRE(accepted == (std::size_t{1} << n));
    }
}
