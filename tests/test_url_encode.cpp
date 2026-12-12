#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "util/bytes.hpp"
#include "util/sha1.hpp"

using mt::url_encode;

namespace {

std::string encode_one(std::uint8_t value) {
    const std::array<std::uint8_t, 1> one = {value};
    return url_encode(one);
}

}  // namespace

TEST_CASE("unreserved characters are left alone", "[util][url]") {
    const std::array<std::uint8_t, 10> bytes = {'A', 'Z', 'a', 'z', '0',
                                                '9', '.', '-', '_', '~'};
    REQUIRE(url_encode(bytes) == "AZaz09.-_~");
}

TEST_CASE("everything else becomes %XX with uppercase hex", "[util][url]") {
    // The exercise from the lesson.
    const std::array<std::uint8_t, 10> bytes = {0x00, 0x41, 0x2D, 0x20, 0x7E,
                                                0xFF, 0x2F, 0x5F, 0x2E, 0x25};
    REQUIRE(url_encode(bytes) == "%00A-%20~%FF%2F_.%25");
}

TEST_CASE("space is %20 and plus is %2B", "[util][url]") {
    const std::array<std::uint8_t, 2> bytes = {' ', '+'};
    REQUIRE(url_encode(bytes) == "%20%2B");
}

TEST_CASE("empty input gives empty output", "[util][url]") {
    REQUIRE(url_encode(std::span<const std::uint8_t>{}).empty());
}

TEST_CASE("every byte value encodes correctly", "[util][url]") {
    const std::string unreserved =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_~";
    const std::string upper_hex = "0123456789ABCDEF";

    for (int value = 0; value < 256; ++value) {
        const auto byte = static_cast<std::uint8_t>(value);
        const std::string encoded = encode_one(byte);
        INFO("byte value: " << value);

        if (unreserved.find(static_cast<char>(byte)) != std::string::npos) {
            REQUIRE(encoded == std::string(1, static_cast<char>(byte)));
        } else {
            REQUIRE(encoded.size() == 3);
            REQUIRE(encoded[0] == '%');
            REQUIRE(upper_hex.find(encoded[1]) != std::string::npos);
            REQUIRE(upper_hex.find(encoded[2]) != std::string::npos);
            REQUIRE(std::stoi(encoded.substr(1), nullptr, 16) == value);
        }
    }
}

TEST_CASE("a NUL byte does not end the input", "[util][url]") {
    const std::array<std::uint8_t, 3> bytes = {0x61, 0x00, 0x62};
    REQUIRE(url_encode(bytes) == "a%00b");
}

TEST_CASE("the infohash of sample.torrent encodes to the known string",
          "[util][url]") {
    // The string below is what Python produced in the exercise.
    const mt::Sha1Hash hash = {0x76, 0x03, 0x1c, 0xbb, 0xac, 0x03, 0xd0,
                               0xe7, 0x12, 0xe1, 0x15, 0x2c, 0x3c, 0x4c,
                               0xd9, 0xed, 0xd7, 0xbe, 0x6c, 0xa0};
    REQUIRE(url_encode(hash) ==
            "v%03%1C%BB%AC%03%D0%E7%12%E1%15%2C%3CL%D9%ED%D7%BEl%A0");
}