#pragma once

#include <string_view>

#include "tracker/announce.hpp"
#include "tracker/http_tracker.hpp"
#include "tracker/response.hpp"
#include "tracker/udp_tracker.hpp"
#include "util/http.hpp"

namespace mt {

enum class TrackerScheme {
    http,         // http:// or https://
    udp,          // udp://
    unsupported,  // anything else, including an empty string
};

// Looks only at the start of the URL. The scheme's letter case does not matter.
[[nodiscard]] TrackerScheme tracker_scheme(std::string_view url) noexcept;

struct TrackerOptions {
    HttpOptions http;
    UdpTimings udp;
};

// Announces to a tracker, choosing the protocol from the URL's scheme.
// Throws TrackerError for an empty URL, an unsupported scheme (the message
// never repeats the URL) and every failure of the chosen protocol.
// Throws std::invalid_argument for a negative counter or invalid UDP timings.
[[nodiscard]] TrackerResponse announce(std::string_view announce_url,
                                       const AnnounceParams& params,
                                       const TrackerOptions& options = {});

}  // namespace mt