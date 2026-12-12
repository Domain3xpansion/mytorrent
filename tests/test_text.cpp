#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "util/text.hpp"

using mt::printable;

TEST_CASE("printable ASCII is left alone", "[util][text]") {
    REQUIRE(printable("Hello, World! ~ 0123") == "Hello, World! ~ 0123");
    REQUIRE(printable(" ") == " ");
    REQUIRE(printable("").empty());
}

TEST_CASE("control characters, NUL and non-ASCII bytes become '?'", "[util][text]") {
    // An escape sequence that would turn the terminal red, plus a control byte.
    const std::string escape = std::string("bad") + '\x1b' + "[31m" + '\x01' + "x";
    REQUIRE(printable(escape) == "bad?[31m?x");

    REQUIRE(printable(std::string_view("a\0b", 3)) == "a?b");
    REQUIRE(printable("caf\xc3\xa9") == "caf??");  // UTF-8 bytes are above 0x7f
}

TEST_CASE("the boundaries of the printable range", "[util][text]") {
    REQUIRE(printable(std::string_view("\x1f", 1)) == "?");  // just below the space
    REQUIRE(printable(" ") == " ");                           // 0x20: the first printable
    REQUIRE(printable("~") == "~");                           // 0x7e: the last one
    REQUIRE(printable(std::string_view("\x7f", 1)) == "?");  // DEL
    REQUIRE(printable(std::string_view("\x80", 1)) == "?");
    REQUIRE(printable(std::string_view("\xff", 1)) == "?");
}

TEST_CASE("long text is cut and marked", "[util][text]") {
    const std::string exactly(200, 'x');
    REQUIRE(printable(exactly) == exactly);

    const std::string one_more(201, 'x');
    REQUIRE(printable(one_more) == exactly + "...");

    REQUIRE(printable("abcdef", 3) == "abc...");
    REQUIRE(printable("abc", 3) == "abc");
    REQUIRE(printable("abc", 0) == "...");
    REQUIRE(printable("", 0).empty());
}

TEST_CASE("the byte-span and string overloads agree", "[util][text]") {
    const std::vector<std::uint8_t> bytes = {'o', 'k', 0x00, 0x1b, 0xff, '!'};
    const std::string_view same_bytes("ok\0\x1b\xff!", 6);

    REQUIRE(printable(bytes) == "ok???" "!");
    REQUIRE(printable(same_bytes) == "ok???" "!");
}

TEST_CASE("every byte value maps to printable ASCII", "[util][text]") {
    std::vector<std::uint8_t> all(256);
    for (std::size_t i = 0; i < all.size(); ++i) {
        all[i] = static_cast<std::uint8_t>(i);
    }

    const std::string out = printable(all, 256);
    REQUIRE(out.size() == 256);  // exactly at the limit: no "..." is added

    std::size_t unchanged = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const auto c = static_cast<unsigned char>(out[i]);
        REQUIRE(c >= 0x20);
        REQUIRE(c < 0x7F);
        if (static_cast<std::size_t>(c) == i) {
            ++unchanged;
        }
    }
    REQUIRE(unchanged == 95);  // 0x20..0x7e pass through, everything else became '?'
}