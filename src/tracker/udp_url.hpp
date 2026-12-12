#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace mt {

struct UdpTrackerAddress {
    std::string host;        // a host name or a dotted-quad IPv4 address
    std::uint16_t port = 0;  // 1 to 65535
};

// True if the URL starts with "udp://". The scheme is case-insensitive.
[[nodiscard]] bool is_udp_url(std::string_view url) noexcept;

// Extracts host and port from a udp:// URL. Whatever follows the port (a path,
// a query, a fragment) is ignored. Throws TrackerError for anything else:
// no host, no port, a port outside 1 to 65535, credentials, an IPv6 address,
// or odd characters in the host. The messages never repeat the URL, because
// it comes from a torrent file.
[[nodiscard]] UdpTrackerAddress parse_udp_url(std::string_view url);

}  // namespace mt