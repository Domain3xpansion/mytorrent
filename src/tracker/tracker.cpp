#include "tracker/tracker.hpp"

#include <cstddef>

#include "tracker/udp_url.hpp"

namespace mt {
namespace {

char to_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// `lowercase_prefix` must already be in lower case.
bool starts_with_ignore_case(std::string_view text, std::string_view lowercase_prefix) noexcept {
    if (text.size() < lowercase_prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lowercase_prefix.size(); ++i) {
        if (to_lower(text[i]) != lowercase_prefix[i]) {
            return false;
        }
    }
    return true;
}

}  // namespace

TrackerScheme tracker_scheme(std::string_view url) noexcept {
    if (is_udp_url(url)) {
        return TrackerScheme::udp;
    }
    if (starts_with_ignore_case(url, "http://") || starts_with_ignore_case(url, "https://")) {
        return TrackerScheme::http;
    }
    return TrackerScheme::unsupported;
}

TrackerResponse announce(std::string_view announce_url, const AnnounceParams& params,
                         const TrackerOptions& options) {
    if (announce_url.empty()) {
        throw TrackerError("the torrent has no tracker URL");
    }

    switch (tracker_scheme(announce_url)) {
        case TrackerScheme::http:
            return http_announce(announce_url, params, options.http);
        case TrackerScheme::udp:
            return udp_announce(announce_url, params, options.udp);
        case TrackerScheme::unsupported:
            break;
    }
    // Deliberately not repeating the URL: it comes from a torrent file.
    throw TrackerError("the tracker URL uses an unsupported protocol (only http, https and udp work)");
}

}  // namespace mt