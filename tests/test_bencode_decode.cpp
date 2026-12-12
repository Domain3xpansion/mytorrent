#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "bencode/decode.hpp"

using mt::bencode::decode;
using mt::bencode::DecodeError;
using mt::bencode::Value;

namespace {

Value::Integer as_integer(const Value& v) {
    return std::get<Value::Integer>(v.data);
}

Value::String as_string(const Value& v) {
    return std::get<Value::String>(v.data);
}

// Returns the offset reported by DecodeError, or fails the test if decode()
// does not throw.
std::size_t error_offset(std::string_view input) {
    try {
        static_cast<void>(decode(input));
    } catch (const DecodeError& e) {
        return e.offset();
    }
    FAIL("expected a DecodeError for: " << input);
    return 0;
}

}  // namespace

TEST_CASE("decode reads integers", "[bencode][decode][integer]") {
    REQUIRE(as_integer(decode("i42e")) == 42);
    REQUIRE(as_integer(decode("i0e")) == 0);
    REQUIRE(as_integer(decode("i-3e")) == -3);
}

TEST_CASE("decode handles the extremes of a 64-bit integer",
          "[bencode][decode][integer]") {
    constexpr auto int_max = std::numeric_limits<Value::Integer>::max();
    constexpr auto int_min = std::numeric_limits<Value::Integer>::min();

    REQUIRE(as_integer(decode("i9223372036854775807e")) == int_max);
    REQUIRE(as_integer(decode("i-9223372036854775808e")) == int_min);
}

TEST_CASE("decode rejects malformed integers", "[bencode][decode][integer]") {
    const std::vector<std::string_view> bad = {
        "i03e",                    // leading zero
        "i00e",                    // leading zero
        "i-03e",                   // leading zero after the sign
        "i-0e",                    // negative zero
        "ie",                      // no digits
        "i-e",                     // sign but no digits
        "i",                       // input ends right after 'i'
        "i42",                     // never terminated
        "i4x2e",                   // bad character
        "i+5e",                    // bencode has no '+'
        "i--5e",                   // double sign
        "i 5e",                    // whitespace
        "i9223372036854775808e",   // max + 1
        "i-9223372036854775809e",  // min - 1
        "i99999999999999999999e",  // far too big
    };

    for (const std::string_view input : bad) {
        INFO("input: " << input);
        REQUIRE_THROWS_AS(decode(input), DecodeError);
    }
}

TEST_CASE("decode reads strings", "[bencode][decode][string]") {
    REQUIRE(as_string(decode("4:spam")) == "spam");
    REQUIRE(as_string(decode("0:")).empty());
    REQUIRE(as_string(decode("10:0123456789")) == "0123456789");
}

TEST_CASE("decode keeps NUL bytes inside strings", "[bencode][decode][string]") {
    const std::string_view input("3:a\0b", 5);  // '3' ':' 'a' NUL 'b'
    const Value v = decode(input);
    const Value::String s = as_string(v);

    REQUIRE(s.size() == 3);
    REQUIRE(s[0] == 'a');
    REQUIRE(s[1] == '\0');
    REQUIRE(s[2] == 'b');
}

TEST_CASE("decode rejects malformed strings", "[bencode][decode][string]") {
    const std::vector<std::string_view> bad = {
        "3:ab",                    // promises 3 bytes, has 2
        "3:",                      // promises 3 bytes, has 0
        "3",                       // no colon
        "03:abc",                  // leading zero in the length
        "99999999999999999999:a",  // length overflows
    };

    for (const std::string_view input : bad) {
        INFO("input: " << input);
        REQUIRE_THROWS_AS(decode(input), DecodeError);
    }
}

TEST_CASE("decode rejects garbage and empty input", "[bencode][decode]") {
    const std::vector<std::string_view> bad = {
        "",      // nothing at all
        "x",     // not a bencode type
        "e",     // 'e' only ends something, it never starts one
        ":abc",  // colon without a length
        "-1:a",  // negative length
        " i1e",  // leading whitespace
    };

    for (const std::string_view input : bad) {
        INFO("input: " << input);
        REQUIRE_THROWS_AS(decode(input), DecodeError);
    }
}

TEST_CASE("decode rejects data after the value", "[bencode][decode]") {
    REQUIRE_THROWS_AS(decode("i42eX"), DecodeError);
    REQUIRE_THROWS_AS(decode("4:spamX"), DecodeError);
    REQUIRE_THROWS_AS(decode("i1ei2e"), DecodeError);
}

TEST_CASE("DecodeError reports the offset of the problem",
          "[bencode][decode]") {
    REQUIRE(error_offset("x") == 0);      // first byte is not valid
    REQUIRE(error_offset("i03e") == 1);   // the leading zero
    REQUIRE(error_offset("i-0e") == 1);   // the '-' of negative zero
    REQUIRE(error_offset("i4x2e") == 2);  // the 'x'
    REQUIRE(error_offset("i42") == 3);    // input ended here
    REQUIRE(error_offset("3:ab") == 2);   // where the string body starts
    REQUIRE(error_offset("i1eX") == 3);   // the trailing 'X'
}


namespace {

Value::List as_list(const Value& v) {
    return std::get<Value::List>(v.data);
}

Value::Dict as_dict(const Value& v) {
    return std::get<Value::Dict>(v.data);
}

}  // namespace

TEST_CASE("decode reads lists", "[bencode][decode][list]") {
    REQUIRE(as_list(decode("le")).empty());

    const Value::List list = as_list(decode("l4:spami42ee"));
    REQUIRE(list.size() == 2);
    REQUIRE(as_string(list[0]) == "spam");
    REQUIRE(as_integer(list[1]) == 42);
}

TEST_CASE("decode reads nested lists", "[bencode][decode][list]") {
    const Value::List outer = as_list(decode("lli1eel1:aee"));
    REQUIRE(outer.size() == 2);

    const Value::List first = as_list(outer[0]);
    REQUIRE(first.size() == 1);
    REQUIRE(as_integer(first[0]) == 1);

    const Value::List second = as_list(outer[1]);
    REQUIRE(second.size() == 1);
    REQUIRE(as_string(second[0]) == "a");
}

TEST_CASE("decode reads dictionaries", "[bencode][decode][dict]") {
    REQUIRE(as_dict(decode("de")).empty());

    const Value::Dict cow = as_dict(decode("d3:cow3:moo4:spam4:eggse"));
    REQUIRE(cow.size() == 2);
    REQUIRE(as_string(cow.at("cow")) == "moo");
    REQUIRE(as_string(cow.at("spam")) == "eggs");

    // The exercise from the lesson: {"a": 1, "b": ["x", -7]}
    const Value::Dict top = as_dict(decode("d1:ai1e1:bl1:xi-7eee"));
    REQUIRE(top.size() == 2);
    REQUIRE(as_integer(top.at("a")) == 1);

    const Value::List b = as_list(top.at("b"));
    REQUIRE(b.size() == 2);
    REQUIRE(as_string(b[0]) == "x");
    REQUIRE(as_integer(b[1]) == -7);
}

TEST_CASE("decode accepts unsorted dictionary keys",
          "[bencode][decode][dict]") {
    const Value::Dict d = as_dict(decode("d1:bi1e1:ai2ee"));
    REQUIRE(d.size() == 2);
    REQUIRE(as_integer(d.at("a")) == 2);
    REQUIRE(as_integer(d.at("b")) == 1);
}

TEST_CASE("decode rejects malformed lists and dictionaries",
          "[bencode][decode][list][dict]") {
    const std::vector<std::string_view> bad = {
        "l",               // never terminated
        "li1e",            // item, but no closing 'e'
        "l1:a",            // same, with a string item
        "lxe",             // bad item
        "d",               // never terminated
        "d1:a",            // key without a value
        "d1:ae",           // 'e' where the value should be
        "d1:ai1e",         // no closing 'e'
        "di1ei2ee",        // key is an integer
        "dli1eei2ee",      // key is a list
        "d1:ai1e1:ai2ee",  // duplicate key
        "lee",             // data after the list
    };

    for (const std::string_view input : bad) {
        INFO("input: " << input);
        REQUIRE_THROWS_AS(decode(input), DecodeError);
    }
}

TEST_CASE("DecodeError reports offsets inside containers",
          "[bencode][decode]") {
    REQUIRE(error_offset("l") == 1);                // input ended
    REQUIRE(error_offset("li1ex") == 4);            // the 'x'
    REQUIRE(error_offset("di1ei2ee") == 1);         // the non-string key
    REQUIRE(error_offset("d1:ae") == 4);            // 'e' where a value belongs
    REQUIRE(error_offset("d1:ai1e1:ai2ee") == 7);   // second "a" key starts here
    REQUIRE(error_offset("lee") == 2);              // the trailing byte
}

TEST_CASE("decode limits nesting depth", "[bencode][decode][depth]") {
    const auto nested_lists = [](std::size_t n) {
        return std::string(n, 'l') + std::string(n, 'e');
    };

    REQUIRE_NOTHROW(decode(nested_lists(100)));
    REQUIRE_THROWS_AS(decode(nested_lists(101)), DecodeError);
    REQUIRE(error_offset(nested_lists(101)) == 100);

    // Hostile input: a million 'l' and nothing else. Must be a clean
    // error, not a crash.
    REQUIRE_THROWS_AS(decode(std::string(1'000'000, 'l')), DecodeError);

    // Dictionaries count too: "d1:a" repeated, then a value, then closers.
    std::string nested_dicts;
    for (int i = 0; i < 101; ++i) {
        nested_dicts += "d1:a";
    }
    nested_dicts += "i1e";
    nested_dicts += std::string(101, 'e');
    REQUIRE_THROWS_AS(decode(nested_dicts), DecodeError);
}

TEST_CASE("decode reads a torrent-shaped document", "[bencode][decode]") {
    std::string torrent =
        "d8:announce30:http://localhost:6969/announce"
        "4:infod6:lengthi100000e4:name12:testdata.bin"
        "12:piece lengthi32768e6:pieces80:";
    torrent += std::string(80, '\0');  // stand-in for 4 SHA1 hashes
    torrent += "ee";

    const Value::Dict top = as_dict(decode(torrent));
    REQUIRE(top.size() == 2);
    REQUIRE(as_string(top.at("announce")) == "http://localhost:6969/announce");

    const Value::Dict info = as_dict(top.at("info"));
    REQUIRE(info.size() == 4);
    REQUIRE(as_integer(info.at("length")) == 100000);
    REQUIRE(as_string(info.at("name")) == "testdata.bin");
    REQUIRE(as_integer(info.at("piece length")) == 32768);
    REQUIRE(as_string(info.at("pieces")).size() == 80);
}