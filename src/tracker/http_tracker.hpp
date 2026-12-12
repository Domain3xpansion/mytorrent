#pragma once

#include <string_view>

#include "tracker/announce.hpp"
#include "tracker/response.hpp"
#include "util/http.hpp"

namespace mt {

// Announces to an HTTP(S) tracker and returns its parsed reply.
// Throws TrackerError for every tracker-side problem: a missing or unsupported
// (UDP) URL, a network or HTTP failure, a failure reply, or an unusable reply.
// Throws std::invalid_argument if `params` holds a negative counter (a bug in
// the caller, not a tracker problem).
[[nodiscard]] TrackerResponse http_announce(std::string_view announce_url,
                                            const AnnounceParams& params,
                                            const HttpOptions& options = {});

}  // namespace mt