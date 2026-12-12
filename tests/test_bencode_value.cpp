#include <catch2/catch_test_macros.hpp>

#include <string>
#include <variant>
#include <vector>

#include "bencode/value.hpp"

using mt::bencode::Value;

TEST_CASE("Value holds an integer", "[bencode][value]") {
    const Value v{Value::Integer{42}};

    REQUIRE(std::holds_alternative<Value::Integer>(v.data));
    REQUIRE(std::get<Value::Integer>(v.data) == 42);
}

TEST_CASE("Value holds a string, including a NUL byte", "[bencode][value]") {
    const Value::String raw("a\0b", 3);  // 3 bytes: 'a', 0x00, 'b'
    const Value v{raw};

    REQUIRE(std::holds_alternative<Value::String>(v.data));
    REQUIRE(std::get<Value::String>(v.data).size() == 3);
}

TEST_CASE("Values nest: a dict containing a list", "[bencode][value]") {
    // Models d1:ai1e1:bl1:xi-7eee  ->  {"a": 1, "b": ["x", -7]}
    const Value x{Value::String{"x"}};
    const Value minus_seven{Value::Integer{-7}};
    const Value list{Value::List{x, minus_seven}};

    Value::Dict d;
    d["a"] = Value{Value::Integer{1}};
    d["b"] = list;
    const Value dict{d};

    const auto& top = std::get<Value::Dict>(dict.data);
    REQUIRE(top.size() == 2);
    REQUIRE(std::get<Value::Integer>(top.at("a").data) == 1);

    const auto& inner = std::get<Value::List>(top.at("b").data);
    REQUIRE(inner.size() == 2);
    REQUIRE(std::get<Value::String>(inner[0].data) == "x");
    REQUIRE(std::get<Value::Integer>(inner[1].data) == -7);
}

TEST_CASE("Dict iterates keys in raw byte order", "[bencode][value]") {
    Value::Dict d;
    d["pieces"] = Value{};
    d["piece length"] = Value{};
    d["info"] = Value{};

    std::vector<std::string> keys;
    for (const auto& entry : d) {
        keys.push_back(entry.first);
    }

    const std::vector<std::string> expected{"info", "piece length", "pieces"};
    REQUIRE(keys == expected);
}