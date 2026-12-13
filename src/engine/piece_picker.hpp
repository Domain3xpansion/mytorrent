#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "engine/availability.hpp"

namespace mt {

// One block to ask a peer for: the numbers of a "request" message.
struct BlockRequest {
    std::uint32_t piece = 0;
    std::uint32_t begin = 0;   // byte offset inside the piece
    std::uint32_t length = 0;  // 16384, except for the last block of a piece

    bool operator==(const BlockRequest&) const = default;
};

// What the picker needs to know about the download. Implemented by the object that
// owns that knowledge; the picker owns none of it, and changes none of it.
class PickerView {
public:
    virtual ~PickerView() = default;

    [[nodiscard]] virtual std::size_t piece_count() const = 0;
    [[nodiscard]] virtual std::size_t verified_count() const = 0;

    // The pieces we have (verified).
    [[nodiscard]] virtual bool have_piece(std::size_t piece) const = 0;

    // The geometry of a piece: how many blocks, and how long each one is.
    [[nodiscard]] virtual std::size_t block_count(std::size_t piece) const = 0;
    [[nodiscard]] virtual std::uint32_t block_length(std::size_t piece, std::size_t block) const = 0;

    // A block we already have.
    [[nodiscard]] virtual bool block_received(std::size_t piece, std::size_t block) const = 0;

    // A block that is in flight: requested from some peer and not yet received.
    [[nodiscard]] virtual bool block_requested(std::size_t piece, std::size_t block) const = 0;

    [[nodiscard]] virtual const Availability& availability() const = 0;
};

struct PickerSettings {
    // While fewer pieces than this are verified, a NEW piece is chosen at random,
    // so that a newcomer gets something complete quickly. After that: rarest first.
    std::size_t random_first_pieces = 4;
};

class PiecePicker {
public:
    explicit PiecePicker(PickerSettings settings = {}) noexcept : settings_(settings) {}

    // Up to `depth` blocks to request from a peer that has the pieces in `peer_has`
    // (one flag per piece of the torrent). In order:
    //   1. blocks of pieces that are already started (some block received or in
    //      flight), the piece with the most blocks received first, then the lower index;
    //   2. blocks of new pieces: at random while we have few pieces, then the rarest
    //      first, ties broken at random.
    // Blocks inside a piece go in ascending order. Never a block we have or that is in
    // flight, never a piece we have, never a piece the peer does not have.
    //
    // The result may be shorter than `depth`, or empty: that is information for the
    // caller (for instance, "send not interested"), not an error. Throws
    // std::invalid_argument if peer_has has the wrong size.
    [[nodiscard]] std::vector<BlockRequest> pick(const PickerView& view,
                                                 const std::vector<bool>& peer_has,
                                                 std::size_t depth,
                                                 std::mt19937_64& rng) const;

private:
    PickerSettings settings_;
};

}  // namespace mt