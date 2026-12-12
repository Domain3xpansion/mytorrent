#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

#include "util/bytes.hpp"

using Bytes = std::vector<std::uint8_t>;

TEST_CASE("append_be writes the most significant byte first", "[util][byteorder]") {
    Bytes out;
    mt::append_be16(out, 0x1AE1);
    REQUIRE(out == Bytes{0x1A, 0xE1});

    out.clear();
    mt::append_be32(out, 0x12345678);
    REQUIRE(out == Bytes{0x12, 0x34, 0x56, 0x78});

    out.clear();
    mt::append_be64(out, 0x0102030405060708);
    REQUIRE(out == Bytes{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08});

    // The UDP tracker protocol constant, from the exercise.
    out.clear();
    mt::append_be64(out, 0x41727101980);
    REQUIRE(out == Bytes{0x00, 0x00, 0x04, 0x17, 0x27, 0x10, 0x19, 0x80});
}

TEST_CASE("append_be extends the buffer instead of overwriting it", "[util][byteorder]") {
    Bytes out{0xAA};
    mt::append_be16(out, 0x0102);
    mt::append_be32(out, 0x03040506);
    REQUIRE(out == Bytes{0xAA, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06});
}

TEST_CASE("read_be reads at an offset", "[util][byteorder]") {
    const Bytes data{0xFF, 0x1A, 0xE1, 0x00, 0x00, 0x00, 0x2A, 0xFF};
    REQUIRE(mt::read_be16(data, 0) == std::uint16_t{0xFF1A});
    REQUIRE(mt::read_be16(data, 1) == std::uint16_t{0x1AE1});
    REQUIRE(mt::read_be32(data, 3) == 0x2Au);

    const Bytes wide{0x00, 0x00, 0x04, 0x17, 0x27, 0x10, 0x19, 0x80};
    REQUIRE(mt::read_be64(wide, 0) == std::uint64_t{0x41727101980});
}

TEST_CASE("values with the top bit set are not sign-extended", "[util][byteorder]") {
    const Bytes all_ones(8, 0xFF);
    REQUIRE(mt::read_be16(all_ones, 0) == std::uint16_t{0xFFFF});
    REQUIRE(mt::read_be32(all_ones, 0) == 0xFFFFFFFFu);
    REQUIRE(mt::read_be64(all_ones, 0) == std::numeric_limits<std::uint64_t>::max());

    const Bytes top_bit{0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    REQUIRE(mt::read_be32(top_bit, 0) == 0x80000000u);
    REQUIRE(mt::read_be64(top_bit, 0) == std::uint64_t{0x8000000000000001});
}

TEST_CASE("reads past the end are rejected", "[util][byteorder]") {
    const Bytes three{1, 2, 3};

    REQUIRE_THROWS_AS(mt::read_be32(three, 0), std::out_of_range);
    REQUIRE_THROWS_AS(mt::read_be16(three, 2), std::out_of_range);
    REQUIRE_THROWS_AS(mt::read_be16(three, 3), std::out_of_range);
    REQUIRE_THROWS_AS(mt::read_be16(three, 4), std::out_of_range);
    REQUIRE_THROWS_AS(mt::read_be16(three, std::numeric_limits<std::size_t>::max()),
                      std::out_of_range);
    REQUIRE_THROWS_AS(mt::read_be64(Bytes{}, 0), std::out_of_range);

    // The last two bytes fit exactly.
    REQUIRE(mt::read_be16(three, 1) == std::uint16_t{0x0203});
}

TEST_CASE("append then read round-trips", "[util][byteorder]") {
    const std::vector<std::uint16_t> values16 = {0, 1, 255, 256, 0x7FFF, 0x8000, 0xFFFF};
    for (const std::uint16_t value : values16) {
        INFO("value: " << value);
        Bytes out;
        mt::append_be16(out, value);
        REQUIRE(out.size() == 2);
        REQUIRE(mt::read_be16(out, 0) == value);
    }

    const std::vector<std::uint32_t> values32 = {0,      1,          65535,     65536,
                                                 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF};
    for (const std::uint32_t value : values32) {
        INFO("value: " << value);
        Bytes out;
        mt::append_be32(out, value);
        REQUIRE(out.size() == 4);
        REQUIRE(mt::read_be32(out, 0) == value);
    }

    const std::vector<std::uint64_t> values64 = {
        0, 1, 0xFFFFFFFF, 0x100000000, 0x7FFFFFFFFFFFFFFF, 0x8000000000000000,
        std::numeric_limits<std::uint64_t>::max()};
    for (const std::uint64_t value : values64) {
        INFO("value: " << value);
        Bytes out;
        mt::append_be64(out, value);
        REQUIRE(out.size() == 8);
        REQUIRE(mt::read_be64(out, 0) == value);
    }
}