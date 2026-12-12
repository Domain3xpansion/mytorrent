#include "util/http.hpp"

#include <curl/curl.h>

#include <memory>
#include <utility>

namespace mt {
namespace {

// libcurl wants one global initialisation before first use and one cleanup at exit.
struct CurlGlobal {
    CurlGlobal() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            throw HttpError("cannot initialise libcurl");
        }
    }
    ~CurlGlobal() { curl_global_cleanup(); }
    CurlGlobal(const CurlGlobal&) = delete;
    CurlGlobal& operator=(const CurlGlobal&) = delete;
};

// RAII for libcurl's handle: cleaned up on every path out of http_get().
struct CurlDeleter {
    void operator()(CURL* handle) const noexcept { curl_easy_cleanup(handle); }
};

struct Sink {
    std::string body;
    std::size_t limit = 0;
    bool too_large = false;
};

// libcurl calls this for every chunk of the reply. Returning fewer bytes than
// were offered makes libcurl abort the transfer.
std::size_t on_data(char* data, std::size_t size, std::size_t count, void* user) {
    // libcurl is C code: an exception must never escape through it.
    try {
        auto* sink = static_cast<Sink*>(user);
        const std::size_t bytes = size * count;
        // body.size() <= limit always holds, so this subtraction cannot wrap.
        if (bytes > sink->limit - sink->body.size()) {
            sink->too_large = true;
            return 0;
        }
        sink->body.append(data, bytes);
        return bytes;
    } catch (...) {
        return 0;
    }
}

template <typename T>
void set_option(CURL* handle, CURLoption option, T value) {
    if (curl_easy_setopt(handle, option, value) != CURLE_OK) {
        throw HttpError("cannot configure the HTTP request");
    }
}

}  // namespace

std::string http_get(const std::string& url, const HttpOptions& options) {
    static const CurlGlobal global;

    const std::unique_ptr<CURL, CurlDeleter> handle(curl_easy_init());
    if (!handle) {
        throw HttpError("cannot create a libcurl handle");
    }

    Sink sink;
    sink.limit = options.max_body_size;
    char error_text[CURL_ERROR_SIZE] = {};
    const long timeout = static_cast<long>(options.timeout.count());

    set_option(handle.get(), CURLOPT_URL, url.c_str());
    set_option(handle.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    set_option(handle.get(), CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    set_option(handle.get(), CURLOPT_FOLLOWLOCATION, 1L);
    set_option(handle.get(), CURLOPT_MAXREDIRS, options.max_redirects);
    set_option(handle.get(), CURLOPT_TIMEOUT, timeout);
    set_option(handle.get(), CURLOPT_CONNECTTIMEOUT, timeout);
    set_option(handle.get(), CURLOPT_NOSIGNAL, 1L);
    set_option(handle.get(), CURLOPT_NOPROXY, "localhost,127.0.0.1");
    set_option(handle.get(), CURLOPT_USERAGENT, "mytorrent/0.1");
    set_option(handle.get(), CURLOPT_ACCEPT_ENCODING, "");
    set_option(handle.get(), CURLOPT_WRITEFUNCTION, on_data);
    set_option(handle.get(), CURLOPT_WRITEDATA, static_cast<void*>(&sink));
    set_option(handle.get(), CURLOPT_ERRORBUFFER, error_text);

    const CURLcode code = curl_easy_perform(handle.get());

    if (sink.too_large) {
        throw HttpError("the reply is larger than " + std::to_string(options.max_body_size) +
                        " bytes");
    }
    if (code != CURLE_OK) {
        const char* detail = error_text[0] != '\0' ? error_text : curl_easy_strerror(code);
        throw HttpError(std::string("HTTP request failed: ") + detail);
    }

    long status = 0;
    curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status != 200) {
        throw HttpError("the server answered with HTTP status " + std::to_string(status));
    }
    return std::move(sink.body);
}

}  // namespace mt