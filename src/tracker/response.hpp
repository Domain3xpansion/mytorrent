#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace mt {

// Thrown when a tracker reports a failure, or sends a reply we cannot use.
class TrackerError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Peer {
    std::string ip;          // dotted-quad IPv4, e.g. "10.0.0.5"
    std::uint16_t port = 0;

    bool operator==(const Peer&) const = default;
};

struct TrackerResponse {
    std::chrono::seconds interval{0};     // when to announce again (already clamped)
    std::vector<Peer> peers;              // usable peers only
    std::string warning;                  // the tracker's "warning message", if any
    std::int64_t complete = -1;           // seeders, or -1 if not reported
    std::int64_t incomplete = -1;         // leechers, or -1 if not reported
};

inline constexpr std::chrono::seconds min_announce_interval{60};
inline constexpr std::chrono::seconds max_announce_interval{3600};
inline constexpr std::size_t max_peers_per_response = 200;

// Decodes the compact peer format used by HTTP and UDP trackers: 6 bytes per
// peer (IPv4 address, then the port, big-endian). Unusable entries are skipped,
// and at most max_peers_per_response peers are kept in total.
// Throws TrackerError if the length is not a multiple of 6.
void parse_compact_peers(std::string_view bytes, std::vector<Peer>& out);

// Parses the body of an HTTP tracker reply (a bencoded dictionary).
// Throws TrackerError for a failure reply or an unusable one.
[[nodiscard]] TrackerResponse parse_tracker_response(std::string_view body);

}  // namespace mt