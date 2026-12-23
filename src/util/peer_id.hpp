#pragma once

#include <array>
#include <cstdint>

namespace mt {

// Our identity towards trackers and peers: 20 raw bytes.
using PeerId = std::array<std::uint8_t, 20>;

}  // namespace mt