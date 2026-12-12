#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include "torrent/path_check.hpp"

using mt::is_safe_path_component;

TEST_CASE("ordinary file names are accepted", "[torrent][path]") {
    REQUIRE(is_safe_path_component("a.bin"));
    REQUIRE(is_safe_path_component("multi"));
    REQUIRE(is_safe_path_component("my file (1).txt"));
    REQUIRE(is_safe_path_component("noextension"));
}

TEST_CASE("unusual but harmless names are accepted", "[torrent][path]") {
    REQUIRE(is_safe_path_component(".hidden"));
    REQUIRE(is_safe_path_component("..."));
    REQUIRE(is_safe_path_component("a..b"));
    REQUIRE(is_safe_path_component("-rf"));
    REQUIRE(is_safe_path_component("caf\xc3\xa9.txt"));  // UTF-8 'e-acute': bytes above 0x7f
}

TEST_CASE("names that could escape the download folder are rejected",
          "[torrent][path]") {
    REQUIRE_FALSE(is_safe_path_component(""));
    REQUIRE_FALSE(is_safe_path_component("."));
    REQUIRE_FALSE(is_safe_path_component(".."));
    REQUIRE_FALSE(is_safe_path_component("a/b"));
    REQUIRE_FALSE(is_safe_path_component("/etc"));
    REQUIRE_FALSE(is_safe_path_component("a/../../b"));
    REQUIRE_FALSE(is_safe_path_component("..\\x"));
    REQUIRE_FALSE(is_safe_path_component("a\\b"));
}

TEST_CASE("control characters are rejected", "[torrent][path]") {
    REQUIRE_FALSE(is_safe_path_component(std::string_view("a\0b", 3)));
    REQUIRE_FALSE(is_safe_path_component("line\nbreak"));
    REQUIRE_FALSE(is_safe_path_component("tab\there"));
    REQUIRE_FALSE(is_safe_path_component("\x01"));
    REQUIRE_FALSE(is_safe_path_component("del\x7f"));
}

TEST_CASE("the attack path from the exercise is caught", "[torrent][path]") {
    const std::vector<std::string> attack = {"..", "..", "home", "success",
                                             ".bashrc"};
    int unsafe = 0;
    for (const std::string& component : attack) {
        if (!is_safe_path_component(component)) {
            ++unsafe;
        }
    }
    REQUIRE(unsafe == 2);  // both ".." components
}