#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <variant>

#include "bencode/decode.hpp"
#include "util/bytes.hpp"
#include "util/file.hpp"
#include "util/sha1.hpp"

#ifndef MYTORRENT_TEST_DATA_DIR
#error "MYTORRENT_TEST_DATA_DIR must be defined by CMake"
#endif

using mt::bencode::ByteRange;
using mt::bencode::decode_with_ranges;
using mt::bencode::DecodedDocument;
using mt::bencode::DecodeError;
using mt::bencode::Value;

namespace {

std::string_view slice(std::string_view input, const ByteRange& range) {
    return input.substr(range.offset, range.length);
}

}  // namespace

TEST_CASE("decode_with_ranges reports where top-level values sit",
          "[bencode][ranges]") {
    const std::string_view input = "d3:cow3:moo4:spam4:eggse";
    const DecodedDocument doc = decode_with_ranges(input);

    REQUIRE(std::get<Value::Dict>(doc.value.data).size() == 2);
    REQUIRE(doc.top_level_ranges.size() == 2);

    const ByteRange cow = doc.top_level_ranges.at("cow");
    REQUIRE(cow.offset == 6);
    REQUIRE(cow.length == 5);
    REQUIRE(slice(input, cow) == "3:moo");

    const ByteRange spam = doc.top_level_ranges.at("spam");
    REQUIRE(spam.offset == 17);
    REQUIRE(spam.length == 6);
    REQUIRE(slice(input, spam) == "4:eggs");
}

TEST_CASE("a range covers the whole nested value", "[bencode][ranges]") {
    const std::string_view input = "d1:ai1e1:bl1:xi-7eee";
    const DecodedDocument doc = decode_with_ranges(input);

    const ByteRange a = doc.top_level_ranges.at("a");
    REQUIRE(a.offset == 4);
    REQUIRE(a.length == 3);
    REQUIRE(slice(input, a) == "i1e");

    const ByteRange b = doc.top_level_ranges.at("b");
    REQUIRE(b.offset == 10);
    REQUIRE(b.length == 9);
    REQUIRE(slice(input, b) == "l1:xi-7ee");
}

TEST_CASE("ranges follow the original key order, not sorted order",
          "[bencode][ranges]") {
    const std::string_view input = "d1:bi1e1:ai2ee";
    const DecodedDocument doc = decode_with_ranges(input);

    const ByteRange b = doc.top_level_ranges.at("b");
    REQUIRE(b.offset == 4);
    REQUIRE(slice(input, b) == "i1e");

    const ByteRange a = doc.top_level_ranges.at("a");
    REQUIRE(a.offset == 10);
    REQUIRE(slice(input, a) == "i2e");
}

TEST_CASE("only top-level keys get ranges", "[bencode][ranges]") {
    const std::string_view input = "d1:ad1:bi1eee";
    const DecodedDocument doc = decode_with_ranges(input);

    REQUIRE(doc.top_level_ranges.size() == 1);  // "b" is nested, so not listed

    const ByteRange a = doc.top_level_ranges.at("a");
    REQUIRE(a.offset == 4);
    REQUIRE(a.length == 8);
    REQUIRE(slice(input, a) == "d1:bi1ee");
}

TEST_CASE("documents whose root is not a dictionary have no ranges",
          "[bencode][ranges]") {
    REQUIRE(decode_with_ranges("li1ed1:ai2eee").top_level_ranges.empty());
    REQUIRE(decode_with_ranges("i5e").top_level_ranges.empty());
    REQUIRE(decode_with_ranges("3:abc").top_level_ranges.empty());
}

TEST_CASE("decode_with_ranges rejects what decode rejects",
          "[bencode][ranges]") {
    REQUIRE_THROWS_AS(decode_with_ranges("d1:a"), DecodeError);
    REQUIRE_THROWS_AS(decode_with_ranges("d1:ai1e1:ai2ee"), DecodeError);
    REQUIRE_THROWS_AS(decode_with_ranges("d1:ai1eex"), DecodeError);
    REQUIRE_THROWS_AS(decode_with_ranges(""), DecodeError);
}

TEST_CASE("the info range of real torrents gives the known infohash",
          "[bencode][ranges]") {
    const std::filesystem::path dir{MYTORRENT_TEST_DATA_DIR};

    SECTION("single-file torrent") {
        const std::string bytes = mt::read_file(dir / "sample.torrent");
        const DecodedDocument doc = decode_with_ranges(bytes);
        const ByteRange info = doc.top_level_ranges.at("info");

        REQUIRE(info.offset == 142);
        REQUIRE(info.length == 152);
        REQUIRE(mt::to_hex(mt::sha1(slice(bytes, info))) ==
                "76031cbbac03d0e712e1152c3c4cd9edd7be6ca0");
    }

    SECTION("multi-file torrent") {
        const std::string bytes = mt::read_file(dir / "multi.torrent");
        const DecodedDocument doc = decode_with_ranges(bytes);
        const ByteRange info = doc.top_level_ranges.at("info");

        REQUIRE(info.offset == 142);
        REQUIRE(info.length == 233);
        REQUIRE(mt::to_hex(mt::sha1(slice(bytes, info))) ==
                "481246ab69e9904c482986f5a56eccdd881cf19e");
    }
}