#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace mt {

// Makes text that came from outside (a torrent file, a tracker, a peer) safe to
// print on a terminal: every byte that is not printable ASCII (0x20 to 0x7e)
// becomes '?', and text longer than max_length bytes is cut and ends in "...".
// Use it when PRINTING. Never use it on data that is stored or sent on, because
// it throws information away.
[[nodiscard]] std::string printable(std::span<const std::uint8_t> text,
                                    std::size_t max_length = 200);
[[nodiscard]] std::string printable(std::string_view text, std::size_t max_length = 200);

}  // namespace mt