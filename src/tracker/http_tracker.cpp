#include "tracker/http_tracker.hpp"

#include <string>

#include "tracker/udp_url.hpp"

namespace mt {

TrackerResponse http_announce(std::string_view announce_url, const AnnounceParams& params,
                              const HttpOptions& options) {
    if (announce_url.empty()) {
        throw TrackerError("the torrent has no tracker URL");
    }
    if (is_udp_url(announce_url)) {
        throw TrackerError("UDP tracker URLs need udp_announce(), not http_announce()");
    }

    std::string body;
    try {
        body = http_get(build_announce_url(announce_url, params), options);
    } catch (const HttpError& e) {
        throw TrackerError(std::string("tracker request failed: ") + e.what());
    }
    return parse_tracker_response(body);
}

}  // namespace mt