#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "torrent/metainfo.hpp"
#include "torrent/storage.hpp"

namespace mt {

// What happened to a block handed to PieceManager::on_block().
enum class BlockResult {
    accepted,        // stored; its piece is still incomplete
    piece_verified,  // stored; this completed the piece and its SHA-1 matched
    piece_failed,    // stored; this completed the piece but the SHA-1 did not match.
                     // The piece's progress was reset: all its blocks are needed again.
    already_have,    // ignored: the block, or the whole piece, is already present
    invalid,         // ignored: bad piece index, offset or length (a misbehaving peer)
};

// Tracks which blocks and pieces we have, stores incoming blocks, and verifies
// each completed piece against its SHA-1 hash before accepting it.
class PieceManager {
public:
    // Blocks are what travels on the wire. Every block of a piece is this size,
    // except the last block of the piece, which holds the remainder.
    static constexpr std::int64_t block_size = 16384;

    // Throws std::invalid_argument if the storage does not match the torrent.
    PieceManager(Metainfo meta, Storage storage);

    [[nodiscard]] std::size_t piece_count() const noexcept;
    [[nodiscard]] std::size_t verified_count() const noexcept;
    [[nodiscard]] std::int64_t verified_bytes() const noexcept;
    [[nodiscard]] bool complete() const noexcept;

    // Throws std::out_of_range for a bad piece index.
    [[nodiscard]] bool has_piece(std::size_t piece) const;

    // Geometry of a piece. Both throw std::out_of_range for bad indices.
    [[nodiscard]] std::size_t block_count(std::size_t piece) const;
    [[nodiscard]] std::int64_t block_length(std::size_t piece, std::size_t block) const;

    // True if this block has arrived: its piece is verified, or the block is part of a piece
    // still being assembled. Throws std::out_of_range for a bad piece or block index.
    [[nodiscard]] bool block_received(std::size_t piece, std::size_t block) const;

    // Our "have" set in wire format: piece 0 is the HIGH bit of the first byte,
    // and spare bits at the end are zero.
    [[nodiscard]] std::vector<std::uint8_t> bitfield() const;

    // Offers one block. `offset` is the position inside the piece. Throws
    // StorageError if the disk fails; bad input is reported as BlockResult::invalid.
    [[nodiscard]] BlockResult on_block(std::size_t piece, std::int64_t offset,
                                       std::span<const std::uint8_t> data);

    // Hashes every piece already on disk and marks the ones that match (resume).
    void check_existing();

private:
    struct Progress {
        std::vector<bool> received;  // one flag per block of the piece
        std::size_t count = 0;       // how many flags are set
    };

    [[nodiscard]] bool verify_piece(std::size_t piece) const;
    void mark_verified(std::size_t piece);

    Metainfo meta_;
    Storage storage_;
    std::vector<bool> have_;
    std::size_t have_count_ = 0;
    std::int64_t have_bytes_ = 0;
    std::map<std::size_t, Progress> in_progress_;
};

}  // namespace mt