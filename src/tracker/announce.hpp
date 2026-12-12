#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "util/sha1.hpp"

namespace mt {

// Our identity towards trackers and peers: 20 raw bytes.
using PeerId = std::array<std::uint8_t, 20>;

// "-MT0001-" followed by 12 random letters and digits.
[[nodiscard]] PeerId generate_peer_id();

enum class AnnounceEvent {
    none,       // routine re-announce: no event parameter is sent
    started,    // first announce of a download
    completed,  // we just finished downloading
    stopped,    // we are shutting down
};

struct AnnounceParams {
    Sha1Hash info_hash{};
    PeerId peer_id{};
    std::uint16_t port = 0;  // the TCP port we listen on
    std::int64_t uploaded = 0;
    std::int64_t downloaded = 0;
    std::int64_t left = 0;   // bytes still missing: total_length - verified_bytes()
    AnnounceEvent event = AnnounceEvent::none;
};

// Appends the announce query to the tracker's URL, using '?' or '&' as needed.
// The existing part of the URL is copied unchanged.
// Throws std::invalid_argument for an empty URL or a negative counter.
[[nodiscard]] std::string build_announce_url(std::string_view announce,
                                             const AnnounceParams& params);

}  // namespace mt