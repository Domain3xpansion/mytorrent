#include<catch2/catch_test_macros.hpp>

#include"util/version.hpp"

TEST_CASE("version string is set", "[smoke]"){
    REQUIRE(mt::version() == "0.1.0");
}