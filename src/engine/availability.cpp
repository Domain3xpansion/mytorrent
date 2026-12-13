#include "engine/availability.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace mt {

Availability::Availability(std::size_t piece_count) : counts_(piece_count, 0) {}

std::uint32_t Availability::count(std::size_t piece) const {
    if (piece >= counts_.size()) {
        throw std::out_of_range("piece index out of range");
    }
    return counts_[piece];
}

void Availability::add_peer(const std::vector<bool>& pieces) {
    if (pieces.size() != counts_.size()) {
        throw std::invalid_argument("the peer's piece set has the wrong size");
    }
    // A count can only overflow after 4 billion peers, which no machine can hold.
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (pieces[i]) {
            ++counts_[i];
        }
    }
}

void Availability::remove_peer(const std::vector<bool>& pieces) {
    if (pieces.size() != counts_.size()) {
        throw std::invalid_argument("the peer's piece set has the wrong size");
    }
    // Check everything first, then change: a failure must leave the counts untouched.
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (pieces[i] && counts_[i] == 0) {
            throw std::logic_error("availability would drop below zero: the counts and the peers disagree");
        }
    }
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (pieces[i]) {
            --counts_[i];
        }
    }
}

void Availability::add_piece(std::size_t piece) {
    if (piece >= counts_.size()) {
        throw std::out_of_range("piece index out of range");
    }
    ++counts_[piece];
}

std::vector<std::size_t> Availability::rarest(const std::vector<std::size_t>& candidates) const {
    // Validate every index first, so a bad one is reported whatever the counts are.
    for (const std::size_t piece : candidates) {
        if (piece >= counts_.size()) {
            throw std::out_of_range("piece index out of range");
        }
    }

    std::uint32_t lowest = std::numeric_limits<std::uint32_t>::max();
    for (const std::size_t piece : candidates) {
        if (counts_[piece] != 0) {
            lowest = std::min(lowest, counts_[piece]);
        }
    }

    std::vector<std::size_t> result;
    if (lowest == std::numeric_limits<std::uint32_t>::max()) {
        return result;  // nobody has any candidate
    }
    for (const std::size_t piece : candidates) {
        if (counts_[piece] == lowest) {
            result.push_back(piece);
        }
    }
    return result;
}

std::vector<std::size_t> Availability::missing_everywhere() const {
    std::vector<std::size_t> result;
    for (std::size_t i = 0; i < counts_.size(); ++i) {
        if (counts_[i] == 0) {
            result.push_back(i);
        }
    }
    return result;
}

}  // namespace mt