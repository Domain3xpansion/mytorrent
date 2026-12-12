#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "tracker/response.hpp"
#include "tracker/udp_url.hpp"

using mt::is_udp_url;
using mt::parse_udp_url;
using mt::TrackerError;
using mt::UdpTrackerAddress;

TEST_CASE("is_udp_url ignores the case of the scheme", "[tracker][udpurl]") {
    REQUIRE(is_udp_url("udp://host:1/"));
    REQUIRE(is_udp_url("UDP://host:1/"));
    REQUIRE(is_udp_url("Udp://host:1/"));
    REQUIRE(is_udp_url("udp://"));

    REQUIRE_FALSE(is_udp_url(""));
    REQUIRE_FALSE(is_udp_url("udp"));
    REQUIRE_FALSE(is_udp_url("udp:/host"));
    REQUIRE_FALSE(is_udp_url("udp:host"));
    REQUIRE_FALSE(is_udp_url("udpx://host"));
    REQUIRE_FALSE(is_udp_url("http://host"));
    REQUIRE_FALSE(is_udp_url(" udp://host"));
}

TEST_CASE("valid UDP tracker URLs are parsed", "[tracker][udpurl]") {
    struct Case {
        std::string url;
        std::string host;
        std::uint16_t port;
    };
    const std::vector<Case> cases = {
        {"udp://tracker.example.com:6969/announce", "tracker.example.com", 6969},
        {"udp://10.0.0.5:80", "10.0.0.5", 80},
        {"UDP://host:1/", "host", 1},
        {"udp://host:65535/x", "host", 65535},
        {"udp://host:080/", "host", 80},       // leading zeros are fine in URLs
        {"udp://host:00080/", "host", 80},
        {"udp://host:80?x=1", "host", 80},     // what follows the port is ignored
        {"udp://host:80#frag", "host", 80},
        {"udp://my-host_1.example.org:6969", "my-host_1.example.org", 6969},
        {"udp://127.0.0.1:6881/announce", "127.0.0.1", 6881},
    };

    for (const Case& c : cases) {
        INFO("url: " << c.url);
        const UdpTrackerAddress address = parse_udp_url(c.url);
        REQUIRE(address.host == c.host);
        REQUIRE(address.port == c.port);
    }
}

TEST_CASE("invalid UDP tracker URLs are rejected", "[tracker][udpurl]") {
    const std::vector<std::string> bad = {
        "udp://host",                // no port
        "udp://host/announce",       // no port
        "udp://:6969/x",             // no host
        "udp://",                    // nothing at all
        "udp:///x",                  // no host
        "udp://host:0/x",            // port 0
        "udp://host:99999/x",        // port does not fit in 16 bits
        "udp://host:65536/x",        // one too many
        "udp://host:000080/x",       // more than five digits
        "udp://host:/x",             // empty port
        "udp://host:80a/",           // letters in the port
        "udp://host:+80/",           // sign
        "udp://host:-1/",            // sign
        "udp://host: 80/",           // whitespace
        "udp://host:80:90/",         // two ports
        "udp://a:b:c:80/",           // an unbracketed IPv6-like address
        "udp://[::1]:6969/",         // IPv6 is not supported yet
        "udp://user:pass@host:80/",  // credentials make no sense for UDP
        "udp://ho st:80/",           // space in the host
        "udp://host\x1b:80/",        // control character in the host
        "http://host:80/",           // wrong scheme
        "",                          // empty
    };

    for (const std::string& url : bad) {
        INFO("url size: " << url.size());
        REQUIRE_THROWS_AS(parse_udp_url(url), TrackerError);
    }
}

TEST_CASE("error messages never repeat the URL", "[tracker][udpurl]") {
    // The URL comes from a torrent file, so it must not reach the terminal.
    const std::string url = "udp://zq\x01zq:80/";

    try {
        static_cast<void>(parse_udp_url(url));
        FAIL("expected a TrackerError");
    } catch (const TrackerError& e) {
        const std::string message = e.what();
        REQUIRE(message.find('\x01') == std::string::npos);
        REQUIRE(message.find("zq") == std::string::npos);
    }
}