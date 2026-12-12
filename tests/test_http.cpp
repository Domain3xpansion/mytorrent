#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "test_server.hpp"
#include "util/http.hpp"

using mt::http_get;
using mt::HttpError;
using mt::HttpOptions;
using support::OneShotServer;

namespace {

std::string http_reply(int status, const std::string& reason, const std::string& body) {
    return "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n" +
           "Content-Length: " + std::to_string(body.size()) + "\r\n" +
           "Connection: close\r\n\r\n" + body;
}

std::string url_for(const OneShotServer& server, const std::string& path) {
    return "http://127.0.0.1:" + std::to_string(server.port()) + path;
}

HttpOptions quick_options() {
    HttpOptions options;
    options.timeout = std::chrono::seconds(5);
    return options;
}

// Returns the message of the HttpError thrown by http_get, or fails the test.
std::string error_message(const std::string& url, const HttpOptions& options) {
    try {
        static_cast<void>(http_get(url, options));
    } catch (const HttpError& e) {
        return e.what();
    }
    FAIL("expected an HttpError for: " << url);
    return {};
}

}  // namespace

TEST_CASE("http_get returns the body of a 200 reply", "[http]") {
    OneShotServer server(http_reply(200, "OK", "hello"));

    REQUIRE(http_get(url_for(server, "/announce?x=1"), quick_options()) == "hello");

    const std::string request = server.request();
    REQUIRE(request.starts_with("GET /announce?x=1 HTTP/1.1\r\n"));
    REQUIRE(request.find("Host: 127.0.0.1:" + std::to_string(server.port()) + "\r\n") !=
            std::string::npos);
    REQUIRE(request.find("User-Agent: mytorrent/") != std::string::npos);
}

TEST_CASE("percent-encoded bytes reach the server unchanged", "[http]") {
    OneShotServer server(http_reply(200, "OK", "ok"));
    const std::string path = "/announce?info_hash=%00%FF%2C%3CL%25&x=~._-";

    REQUIRE(http_get(url_for(server, path), quick_options()) == "ok");
    REQUIRE(server.request().starts_with("GET " + path + " HTTP/1.1\r\n"));
}

TEST_CASE("the body is returned byte for byte", "[http]") {
    const std::string binary("a\0b\xff\r\n\0", 7);
    OneShotServer binary_server(http_reply(200, "OK", binary));
    const std::string got = http_get(url_for(binary_server, "/"), quick_options());
    REQUIRE(got.size() == 7);
    REQUIRE(got == binary);

    OneShotServer empty_server(http_reply(200, "OK", ""));
    REQUIRE(http_get(url_for(empty_server, "/"), quick_options()).empty());
}

TEST_CASE("a status other than 200 is an error that names the status", "[http]") {
    OneShotServer not_found(http_reply(404, "Not Found", "nothing here"));
    REQUIRE(error_message(url_for(not_found, "/"), quick_options()).find("404") !=
            std::string::npos);

    OneShotServer broken(http_reply(500, "Internal Server Error", "oops"));
    REQUIRE(error_message(url_for(broken, "/"), quick_options()).find("500") !=
            std::string::npos);
}

TEST_CASE("replies above the size limit are refused", "[http]") {
    HttpOptions options = quick_options();
    options.max_body_size = 1000;

    OneShotServer exact(http_reply(200, "OK", std::string(1000, 'x')));
    REQUIRE(http_get(url_for(exact, "/"), options).size() == 1000);

    OneShotServer too_big(http_reply(200, "OK", std::string(1001, 'x')));
    REQUIRE(error_message(url_for(too_big, "/"), options).find("larger") != std::string::npos);

    OneShotServer huge(http_reply(200, "OK", std::string(300000, 'x')));
    REQUIRE(error_message(url_for(huge, "/"), options).find("larger") != std::string::npos);
}

TEST_CASE("broken servers produce errors, not crashes", "[http]") {
    SECTION("the reply is cut short") {
        OneShotServer server(
            "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nConnection: close\r\n\r\nshort");
        REQUIRE_THROWS_AS(http_get(url_for(server, "/"), quick_options()), HttpError);
    }

    SECTION("the server closes without answering") {
        OneShotServer server("");
        REQUIRE_THROWS_AS(http_get(url_for(server, "/"), quick_options()), HttpError);
    }

    SECTION("the reply is not HTTP") {
        OneShotServer server("garbage garbage garbage\r\n\r\n");
        REQUIRE_THROWS_AS(http_get(url_for(server, "/"), quick_options()), HttpError);
    }

    SECTION("nothing is listening") {
        std::uint16_t closed_port = 0;
        {
            OneShotServer temporary(http_reply(200, "OK", "x"));
            closed_port = temporary.port();
        }  // the server is gone, so its port is closed again
        REQUIRE_THROWS_AS(
            http_get("http://127.0.0.1:" + std::to_string(closed_port) + "/", quick_options()),
            HttpError);
    }
}

TEST_CASE("a server that answers too slowly hits the timeout", "[http]") {
    OneShotServer slow(http_reply(200, "OK", "late"), std::chrono::seconds(2));

    HttpOptions options;
    options.timeout = std::chrono::seconds(1);
    REQUIRE_THROWS_AS(http_get(url_for(slow, "/"), options), HttpError);
}

TEST_CASE("only http and https URLs are accepted", "[http]") {
    const std::vector<std::string> bad = {
        "file:///etc/passwd", "ftp://127.0.0.1/file", "gopher://127.0.0.1/",
        "scp://127.0.0.1/x",  "",                     "not a url",
        "http://",
    };

    for (const std::string& url : bad) {
        INFO("url: " << url);
        REQUIRE_THROWS_AS(http_get(url, quick_options()), HttpError);
    }
}

TEST_CASE("redirects are followed, but only to http and https", "[http]") {
    SECTION("to another http server") {
        OneShotServer target(http_reply(200, "OK", "final"));
        const std::string redirect = "HTTP/1.1 302 Found\r\nLocation: " +
                                     url_for(target, "/next") +
                                     "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        OneShotServer first(redirect);

        REQUIRE(http_get(url_for(first, "/start"), quick_options()) == "final");
        REQUIRE(target.request().starts_with("GET /next HTTP/1.1\r\n"));
    }

    SECTION("never to a file") {
        OneShotServer first(
            "HTTP/1.1 302 Found\r\nLocation: file:///etc/passwd\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n");
        REQUIRE_THROWS_AS(http_get(url_for(first, "/"), quick_options()), HttpError);
    }
}