#pragma once

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>

namespace mt {

// Thrown for every HTTP failure: a bad URL, connection problems, a timeout,
// a reply that is too large, or a status other than 200.
class HttpError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct HttpOptions {
    std::chrono::seconds timeout{15};                      // for the whole request
    std::size_t max_body_size = std::size_t{1024} * 1024;  // larger replies are refused
    long max_redirects = 3;
};

// Performs a blocking HTTP or HTTPS GET and returns the body of a "200 OK" reply.
// Only http:// and https:// are accepted, also when following redirects.
// Throws HttpError on any failure.
[[nodiscard]] std::string http_get(const std::string& url, const HttpOptions& options = {});

}  // namespace mt