#pragma once

#include <chrono>
#include <string_view>

#include "tracker/announce.hpp"
#include "tracker/response.hpp"

namespace mt {

struct UdpTimings {
    // How long to wait for a reply to the first attempt. Attempt n waits
    // initial_timeout * 2^n (BEP 15 uses 15 s).
    std::chrono::milliseconds initial_timeout{15000};

    // Retransmissions after the first attempt. BEP 15 allows up to 8, which can
    // take over two hours: callers should pass a small number.
    int max_retransmissions = 8;

    // A connection id is only good for about a minute.
    std::chrono::milliseconds connection_lifetime{60000};
};

// Announces to a udp:// tracker: connect, then announce, with retransmission.
// Blocks until a reply arrives or all attempts have timed out.
//
// Throws TrackerError for every tracker or network problem: a bad URL, an
// unresolvable host, a closed port, an error packet, a malformed reply, or no
// reply at all. Throws std::invalid_argument for a negative counter or invalid
// timings (initial_timeout in (0, 1 hour], max_retransmissions in 0..16,
// connection_lifetime > 0): those are bugs in the caller.
[[nodiscard]] TrackerResponse udp_announce(std::string_view announce_url,
                                           const AnnounceParams& params,
                                           const UdpTimings& timings = {});

}  // namespace mt