#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace mt {

using Sha1Hash = std::array<std::uint8_t, 20>;

[[nodiscard]] Sha1Hash sha1(std::span<const std::uint8_t> data);
[[nodiscard]] Sha1Hash sha1(std::string_view data);

}  // namespace mt