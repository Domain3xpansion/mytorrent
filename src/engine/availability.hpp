#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mt {

// How many of the connected peers have each piece. The picker uses it to ask for the
// RAREST pieces first.
//
// INVARIANT: count(i) equals the number of connected peers whose set contains i. The
// owner keeps it true by calling add_peer() when a peer's bitfield arrives,
// add_piece() for every have that SET A NEW BIT (a repeated have must not be counted
// again), and remove_peer() with the peer's CURRENT set when it disconnects.
class Availability {
public:
    explicit Availability(std::size_t piece_count);

    [[nodiscard]] std::size_t piece_count() const noexcept { return counts_.size(); }

    // Throws std::out_of_range if piece >= piece_count().
    [[nodiscard]] std::uint32_t count(std::size_t piece) const;

    // A peer arrived with this set. Throws std::invalid_argument if its size differs from
    // piece_count().
    void add_peer(const std::vector<bool>& pieces);

    // A peer left. `pieces` must be the set that was added (plus any have since): the
    // counts are decreased by exactly that. Throws std::invalid_argument on a size
    // mismatch, and std::logic_error if a count would go below zero: that means the
    // counts and the peers disagree, a bug. Nothing is changed in that case.
    void remove_peer(const std::vector<bool>& pieces);

    // One peer now has this piece (a have that set a new bit).
    // Throws std::out_of_range for a bad index.
    void add_piece(std::size_t piece);

    // The pieces among `candidates` that have the LOWEST count above zero, in the order
    // given. Pieces nobody has are skipped, because they cannot be requested. Empty if
    // no candidate is available. Throws std::out_of_range for a bad index.
    [[nodiscard]] std::vector<std::size_t> rarest(const std::vector<std::size_t>& candidates) const;

    // The pieces that nobody has: the download cannot finish until a peer shows up
    // that has them.
    [[nodiscard]] std::vector<std::size_t> missing_everywhere() const;

private:
    std::vector<std::uint32_t> counts_;
};

}  // namespace mt