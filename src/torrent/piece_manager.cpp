#include "torrent/piece_manager.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "util/sha1.hpp"

namespace mt {

PieceManager::PieceManager(Metainfo meta, Storage storage)
    : meta_(std::move(meta)),
      storage_(std::move(storage)),
      have_(meta_.piece_count(), false) {
    if (storage_.total_length() != meta_.total_length) {
        throw std::invalid_argument("storage does not match the torrent");
    }
}

std::size_t PieceManager::piece_count() const noexcept {
    return meta_.piece_count();
}

std::size_t PieceManager::verified_count() const noexcept {
    return have_count_;
}

std::int64_t PieceManager::verified_bytes() const noexcept {
    return have_bytes_;
}

bool PieceManager::complete() const noexcept {
    return have_count_ == have_.size();
}

bool PieceManager::has_piece(std::size_t piece) const {
    if (piece >= have_.size()) {
        throw std::out_of_range("piece index out of range");
    }
    return have_[piece];
}

std::size_t PieceManager::block_count(std::size_t piece) const {
    const std::int64_t size = meta_.piece_size(piece);  // throws std::out_of_range
    // Piece sizes are at most 128 MiB (checked by parse_metainfo), so this cannot overflow.
    return static_cast<std::size_t>((size + block_size - 1) / block_size);
}

std::int64_t PieceManager::block_length(std::size_t piece, std::size_t block) const {
    const std::int64_t size = meta_.piece_size(piece);  // throws std::out_of_range
    if (block >= block_count(piece)) {
        throw std::out_of_range("block index out of range");
    }
    const std::int64_t start = static_cast<std::int64_t>(block) * block_size;
    return std::min(block_size, size - start);
}

bool PieceManager::block_received(std::size_t piece, std::size_t block) const {
    if (block >= block_count(piece)) {  // block_count() throws for a bad piece
        throw std::out_of_range("block index out of range");
    }
    if (have_[piece]) {
        return true;
    }
    const auto it = in_progress_.find(piece);
    return it != in_progress_.end() && it->second.received[block];
}

std::vector<std::uint8_t> PieceManager::bitfield() const {
    std::vector<std::uint8_t> bytes((have_.size() + 7) / 8, 0);
    for (std::size_t i = 0; i < have_.size(); ++i) {
        if (have_[i]) {
            bytes[i / 8] = static_cast<std::uint8_t>(bytes[i / 8] | (0x80u >> (i % 8)));
        }
    }
    return bytes;
}

BlockResult PieceManager::on_block(std::size_t piece, std::int64_t offset,
                                   std::span<const std::uint8_t> data) {
    // 1. Validate. Anything wrong here is the sender's fault and changes nothing.
    if (piece >= meta_.piece_count() || offset < 0 || offset % block_size != 0) {
        return BlockResult::invalid;
    }
    const auto block = static_cast<std::size_t>(offset / block_size);
    if (block >= block_count(piece) ||
        static_cast<std::int64_t>(data.size()) != block_length(piece, block)) {
        return BlockResult::invalid;
    }

    // 2. Never touch a piece we have already verified.
    if (have_[piece]) {
        return BlockResult::already_have;
    }

    // 3. Find this piece's progress record, or start one.
    auto it = in_progress_.find(piece);
    if (it == in_progress_.end()) {
        Progress fresh;
        fresh.received.assign(block_count(piece), false);
        it = in_progress_.emplace(piece, std::move(fresh)).first;
    }
    Progress& progress = it->second;
    if (progress.received[block]) {
        return BlockResult::already_have;
    }

    // 4. Store the block and remember we have it.
    storage_.write(static_cast<std::int64_t>(piece) * meta_.piece_length + offset, data);
    progress.received[block] = true;
    ++progress.count;
    if (progress.count < progress.received.size()) {
        return BlockResult::accepted;
    }

    // 5. The piece is complete. Drop its record BEFORE verifying: whatever
    //    happens next (a mismatch, even a disk error while reading it back),
    //    the piece starts clean the next time.
    in_progress_.erase(it);
    if (!verify_piece(piece)) {
        return BlockResult::piece_failed;
    }
    mark_verified(piece);
    return BlockResult::piece_verified;
}

void PieceManager::check_existing() {
    for (std::size_t piece = 0; piece < meta_.piece_count(); ++piece) {
        if (have_[piece]) {
            continue;
        }
        if (verify_piece(piece)) {
            in_progress_.erase(piece);  // anything half-downloaded is now complete
            mark_verified(piece);
        }
    }
}

bool PieceManager::verify_piece(std::size_t piece) const {
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(meta_.piece_size(piece)));
    storage_.read(static_cast<std::int64_t>(piece) * meta_.piece_length, buffer);
    return sha1(buffer) == meta_.piece_hashes[piece];
}

void PieceManager::mark_verified(std::size_t piece) {
    have_[piece] = true;
    ++have_count_;
    have_bytes_ += meta_.piece_size(piece);
}

}  // namespace mt