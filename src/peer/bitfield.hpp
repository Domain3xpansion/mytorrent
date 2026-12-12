#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace mt {

// The number of bytes a bitfield needs for `piece_count` pieces: ceil(piece_count / 8).
[[nodiscard]] std::size_t bitfield_length(std::size_t piece_count) noexcept;

// Decodes the payload of a "bitfield" message for a torrent with `piece_count` pieces.
// Piece 0 is the HIGH bit of the first byte; the spare bits after the last piece
// must be zero. The result has exactly `piece_count` entries (true = the peer has it).
//
// Returns std::nullopt if the payload is malformed: the wrong length, or a spare bit
// set (it would claim a piece that does not exist). The length is checked first, so a
// wrong-sized bitfield is refused before anything is allocated.
[[nodiscard]] std::optional<std::vector<bool>> parse_bitfield(
    std::span<const std::uint8_t> bits, std::size_t piece_count);

}  // namespace mt