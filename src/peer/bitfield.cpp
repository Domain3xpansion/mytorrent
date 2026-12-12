#include "peer/bitfield.hpp"

namespace mt {

std::size_t bitfield_length(std::size_t piece_count) noexcept {
    // ceil(piece_count / 8), written so that it cannot overflow.
    return piece_count / 8 + (piece_count % 8 != 0 ? 1 : 0);
}

std::optional<std::vector<bool>> parse_bitfield(std::span<const std::uint8_t> bits,
                                                std::size_t piece_count) {
    // 1. The length, before anything else. This also guarantees that `bits` is not
    //    empty below whenever there is a partly used last byte.
    if (bits.size() != bitfield_length(piece_count)) {
        return std::nullopt;
    }

    // 2. The spare bits: the low bits of the last byte, after the last piece.
    const std::size_t used_in_last_byte = piece_count % 8;
    if (used_in_last_byte != 0) {
        const std::size_t spare = 8 - used_in_last_byte;  // 1..7
        const auto spare_mask = static_cast<unsigned>((1u << spare) - 1u);
        if ((static_cast<unsigned>(bits.back()) & spare_mask) != 0) {
            return std::nullopt;  // it would claim pieces that do not exist
        }
    }

    // 3. Only now allocate, and decode: piece 0 is the high bit of the first byte.
    std::vector<bool> have(piece_count, false);
    for (std::size_t i = 0; i < piece_count; ++i) {
        have[i] = ((static_cast<unsigned>(bits[i / 8]) >> (7 - i % 8)) & 1u) != 0;
    }
    return have;
}

}  // namespace mt