#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "util/bytes.hpp"
#include "util/sha1.hpp"

using mt::sha1;
using mt::to_hex;

TEST_CASE("to_hex formats bytes as lowercase hex", "[util][hex]") {
    const std::array<std::uint8_t, 4> bytes = {0x00, 0xff, 0x1a, 0xb7};
    REQUIRE(to_hex(bytes) == "00ff1ab7");
    REQUIRE(to_hex(std::span<const std::uint8_t>{}).empty());
}

TEST_CASE("sha1 matches published test vectors", "[util][sha1]") {
    REQUIRE(to_hex(sha1("")) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    REQUIRE(to_hex(sha1("abc")) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    REQUIRE(to_hex(sha1("The quick brown fox jumps over the lazy dog")) ==
            "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12");
    REQUIRE(to_hex(sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
            "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
}

TEST_CASE("sha1 handles a million bytes", "[util][sha1]") {
    const std::string million_a(1'000'000, 'a');
    REQUIRE(to_hex(sha1(million_a)) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

TEST_CASE("sha1 byte-span and string overloads agree", "[util][sha1]") {
    const std::array<std::uint8_t, 3> abc = {0x61, 0x62, 0x63};
    REQUIRE(to_hex(sha1(abc)) == "a9993e364706816aba3e25717850c26c9cd0d89d");
}

TEST_CASE("sha1 hashes the whole input, including NUL bytes", "[util][sha1]") {
    const std::string_view with_nul("a\0b", 3);
    const std::array<std::uint8_t, 3> same_bytes = {0x61, 0x00, 0x62};

    REQUIRE(sha1(with_nul) == sha1(same_bytes));
    REQUIRE(sha1(with_nul) != sha1(std::string_view("a")));  // not cut at the NUL
}