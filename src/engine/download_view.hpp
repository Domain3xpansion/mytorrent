#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "engine/availability.hpp"
#include "engine/piece_picker.hpp"
#include "engine/request_tracker.hpp"
#include "torrent/piece_manager.hpp"

namespace mt {

// The picker is written in its own terms. These checks keep it in step with the
// objects behind it, so a change on one side cannot go unnoticed.
static_assert(std::is_same_v<PeerHandle, TrackedPeer>,
              "the picker and the request tracker must name peers with the same type");
static_assert(PieceManager::block_size == 16384,
              "the picker computes block offsets with 16384");

// The picker's window onto the real download: what we have comes from PieceManager, what
// is in flight from RequestTracker, what the swarm has from Availability. It owns nothing
// and changes nothing. The three objects must outlive it.
class DownloadView final : public PickerView {
public:
    DownloadView(const PieceManager& pieces, const RequestTracker& tracker,
                 const Availability& availability) noexcept
        : pieces_(pieces), tracker_(tracker), availability_(availability) {}

    [[nodiscard]] std::size_t piece_count() const override { return pieces_.piece_count(); }
    [[nodiscard]] std::size_t verified_count() const override { return pieces_.verified_count(); }
    [[nodiscard]] bool have_piece(std::size_t piece) const override { return pieces_.has_piece(piece); }

    [[nodiscard]] std::size_t block_count(std::size_t piece) const override {
        return pieces_.block_count(piece);
    }
    [[nodiscard]] std::uint32_t block_length(std::size_t piece, std::size_t block) const override {
        return static_cast<std::uint32_t>(pieces_.block_length(piece, block));
    }

    [[nodiscard]] bool block_received(std::size_t piece, std::size_t block) const override {
        return pieces_.block_received(piece, block);
    }
    [[nodiscard]] bool block_requested(std::size_t piece, std::size_t block) const override {
        return tracker_.is_requested(key(piece, block));
    }
    [[nodiscard]] std::size_t block_copies(std::size_t piece, std::size_t block) const override {
        return tracker_.copy_count(key(piece, block));
    }
    [[nodiscard]] bool block_asked_of(std::size_t piece, std::size_t block,
                                      PeerHandle peer) const override {
        return tracker_.asked(peer, key(piece, block));
    }

    [[nodiscard]] const Availability& availability() const override { return availability_; }

private:
    static BlockKey key(std::size_t piece, std::size_t block) noexcept {
        return BlockKey{static_cast<std::uint32_t>(piece), static_cast<std::uint32_t>(block)};
    }

    const PieceManager& pieces_;
    const RequestTracker& tracker_;
    const Availability& availability_;
};

}  // namespace mt