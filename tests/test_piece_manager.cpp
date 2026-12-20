#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "support.hpp"
#include "torrent/metainfo.hpp"
#include "torrent/piece_manager.hpp"
#include "torrent/storage.hpp"
#include "util/sha1.hpp"

using mt::BlockResult;
using mt::Metainfo;
using mt::PieceManager;
using mt::Storage;
using support::Bytes;
using support::TempDir;

namespace {

using FileSpec = std::pair<std::filesystem::path, std::int64_t>;

// Builds a Metainfo whose piece hashes really are the SHA-1 of `stream`.
Metainfo make_meta(const Bytes& stream, std::int64_t piece_length,
                   const std::vector<FileSpec>& files) {
    Metainfo m;
    m.name = "test";
    m.piece_length = piece_length;
    m.total_length = static_cast<std::int64_t>(stream.size());

    std::int64_t offset = 0;
    for (const auto& [path, length] : files) {
        m.files.push_back(mt::FileEntry{path, length, offset});
        offset += length;
    }
    if (offset != m.total_length) {
        throw std::logic_error("test setup: file sizes do not add up to the stream size");
    }

    for (std::int64_t pos = 0; pos < m.total_length; pos += piece_length) {
        const std::int64_t size = std::min(piece_length, m.total_length - pos);
        m.piece_hashes.push_back(mt::sha1(std::span<const std::uint8_t>(
            stream.data() + pos, static_cast<std::size_t>(size))));
    }
    return m;
}

// The same layout as multi.torrent: three files, 32768-byte pieces, 4 pieces.
std::vector<FileSpec> multi_files() {
    return {{"a.bin", 40000}, {"b.bin", 10000}, {"c.bin", 60000}};
}

// Everything one test needs: a temp folder, the real bytes of the torrent,
// matching metadata, and a PieceManager over fresh storage.
struct Fixture {
    Fixture(const std::string& name, Bytes stream_bytes, std::int64_t piece_length,
            const std::vector<FileSpec>& files)
        : dir(name),
          stream(std::move(stream_bytes)),
          meta(make_meta(stream, piece_length, files)),
          pm(meta, Storage(meta, dir.path())) {}

    // Offers the CORRECT bytes of one block.
    BlockResult deliver_block(std::size_t piece, std::size_t block) {
        const std::int64_t offset = static_cast<std::int64_t>(block) * PieceManager::block_size;
        const std::int64_t position =
            static_cast<std::int64_t>(piece) * meta.piece_length + offset;
        const auto length = static_cast<std::size_t>(pm.block_length(piece, block));
        return pm.on_block(piece, offset,
                           std::span<const std::uint8_t>(stream.data() + position, length));
    }

    // Offers every block of a piece in order; returns the LAST block's result.
    BlockResult deliver_piece(std::size_t piece) {
        BlockResult result = BlockResult::invalid;
        for (std::size_t block = 0; block < pm.block_count(piece); ++block) {
            result = deliver_block(piece, block);
        }
        return result;
    }

    TempDir dir;
    Bytes stream;
    Metainfo meta;
    PieceManager pm;
};

void flip_byte(const std::filesystem::path& path, std::int64_t position) {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(file.is_open());
    file.seekg(static_cast<std::streamoff>(position));
    char c = 0;
    file.get(c);
    file.seekp(static_cast<std::streamoff>(position));
    file.put(static_cast<char>(c ^ 0xFF));
}

}  // namespace

TEST_CASE("block geometry follows the piece layout", "[piece_manager]") {
    const Fixture f("pm_geometry", support::pattern(110000), 32768, multi_files());

    REQUIRE(f.pm.piece_count() == 4);
    REQUIRE(f.pm.block_count(0) == 2);
    REQUIRE(f.pm.block_count(1) == 2);
    REQUIRE(f.pm.block_count(2) == 2);
    REQUIRE(f.pm.block_count(3) == 1);

    REQUIRE(f.pm.block_length(0, 0) == 16384);
    REQUIRE(f.pm.block_length(0, 1) == 16384);
    REQUIRE(f.pm.block_length(3, 0) == 11696);

    REQUIRE_THROWS_AS(f.pm.block_count(4), std::out_of_range);
    REQUIRE_THROWS_AS(f.pm.block_length(0, 2), std::out_of_range);
    REQUIRE_THROWS_AS(f.pm.block_length(4, 0), std::out_of_range);
    REQUIRE_THROWS_AS(f.pm.has_piece(4), std::out_of_range);
}

TEST_CASE("pieces that are not a multiple of the block size", "[piece_manager]") {
    // 100000 bytes in 40000-byte pieces: sizes 40000, 40000, 20000.
    const Fixture f("pm_odd", support::pattern(100000), 40000, {{"odd.bin", 100000}});

    REQUIRE(f.pm.piece_count() == 3);

    REQUIRE(f.pm.block_count(0) == 3);
    REQUIRE(f.pm.block_length(0, 0) == 16384);
    REQUIRE(f.pm.block_length(0, 1) == 16384);
    REQUIRE(f.pm.block_length(0, 2) == 7232);

    REQUIRE(f.pm.block_count(1) == 3);
    REQUIRE(f.pm.block_length(1, 2) == 7232);

    REQUIRE(f.pm.block_count(2) == 2);
    REQUIRE(f.pm.block_length(2, 0) == 16384);
    REQUIRE(f.pm.block_length(2, 1) == 3616);
}

TEST_CASE("the last block completes a piece and verifies it", "[piece_manager]") {
    Fixture f("pm_inorder", support::pattern(110000), 32768, multi_files());

    REQUIRE(f.deliver_block(0, 0) == BlockResult::accepted);
    REQUIRE_FALSE(f.pm.has_piece(0));
    REQUIRE(f.pm.verified_count() == 0);

    REQUIRE(f.deliver_block(0, 1) == BlockResult::piece_verified);
    REQUIRE(f.pm.has_piece(0));
    REQUIRE(f.pm.verified_count() == 1);
    REQUIRE(f.pm.verified_bytes() == 32768);
}

TEST_CASE("blocks may arrive out of order, and duplicates are ignored",
          "[piece_manager]") {
    Fixture f("pm_order", support::pattern(100000), 40000, {{"odd.bin", 100000}});

    REQUIRE(f.deliver_block(0, 2) == BlockResult::accepted);
    REQUIRE(f.deliver_block(0, 0) == BlockResult::accepted);
    REQUIRE(f.deliver_block(0, 2) == BlockResult::already_have);
    REQUIRE(f.pm.verified_count() == 0);
    REQUIRE(f.deliver_block(0, 1) == BlockResult::piece_verified);
}

TEST_CASE("a corrupted piece is rejected and can be downloaded again",
          "[piece_manager]") {
    Fixture f("pm_corrupt", support::pattern(110000), 32768, multi_files());

    REQUIRE(f.deliver_block(0, 0) == BlockResult::accepted);

    Bytes bad = support::slice(f.stream, 16384, 16384);
    bad[0] = static_cast<std::uint8_t>(bad[0] ^ 0xFF);
    REQUIRE(f.pm.on_block(0, 16384, bad) == BlockResult::piece_failed);
    REQUIRE_FALSE(f.pm.has_piece(0));
    REQUIRE(f.pm.verified_count() == 0);

    // The progress was reset: block 1 alone does NOT complete the piece now.
    REQUIRE(f.deliver_block(0, 1) == BlockResult::accepted);
    REQUIRE(f.deliver_block(0, 0) == BlockResult::piece_verified);
    REQUIRE(f.pm.has_piece(0));
}

TEST_CASE("a verified piece is never overwritten", "[piece_manager]") {
    Fixture f("pm_nooverwrite", support::pattern(110000), 32768, multi_files());

    REQUIRE(f.deliver_piece(0) == BlockResult::piece_verified);

    const Bytes garbage(16384, 0xEE);
    REQUIRE(f.pm.on_block(0, 0, garbage) == BlockResult::already_have);

    const Bytes on_disk = support::disk_bytes(f.dir.path() / "a.bin");
    REQUIRE(support::same(support::slice(on_disk, 0, 16384),
                          support::slice(f.stream, 0, 16384)));
    REQUIRE(f.pm.verified_count() == 1);
}

TEST_CASE("malformed blocks are rejected without side effects", "[piece_manager]") {
    Fixture f("pm_malformed", support::pattern(110000), 32768, multi_files());

    const Bytes good = support::slice(f.stream, 0, 16384);

    // bad piece index
    REQUIRE(f.pm.on_block(4, 0, good) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(99999, 0, good) == BlockResult::invalid);

    // bad offsets
    REQUIRE(f.pm.on_block(0, -16384, good) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(0, 100, good) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(0, 16383, good) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(0, 32768, good) == BlockResult::invalid);  // past the piece
    REQUIRE(f.pm.on_block(0, std::int64_t{1} << 40, good) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(0, std::numeric_limits<std::int64_t>::max(), good) ==
            BlockResult::invalid);

    // bad lengths for block 0 of piece 0 (expected 16384)
    REQUIRE(f.pm.on_block(0, 0, support::slice(f.stream, 0, 100)) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(0, 0, std::span<const std::uint8_t>{}) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(0, 0, support::slice(f.stream, 0, 16385)) == BlockResult::invalid);

    // bad lengths for the short last block of the last piece (expected 11696)
    REQUIRE(f.pm.on_block(3, 0, good) == BlockResult::invalid);
    REQUIRE(f.pm.on_block(3, 0, support::slice(f.stream, 98304, 11695)) ==
            BlockResult::invalid);

    // None of that left any trace: block 0 is still "not received".
    REQUIRE(f.pm.verified_count() == 0);
    REQUIRE(f.deliver_block(0, 0) == BlockResult::accepted);
    REQUIRE(f.deliver_block(0, 1) == BlockResult::piece_verified);
}

TEST_CASE("the last, shorter piece counts only its real size", "[piece_manager]") {
    Fixture f("pm_lastpiece", support::pattern(110000), 32768, multi_files());

    REQUIRE(f.deliver_piece(3) == BlockResult::piece_verified);
    REQUIRE(f.pm.verified_bytes() == 11696);  // not 32768

    REQUIRE(f.deliver_piece(0) == BlockResult::piece_verified);
    REQUIRE(f.pm.verified_bytes() == 11696 + 32768);
}

TEST_CASE("a piece that spans three files verifies", "[piece_manager]") {
    Fixture f("pm_spans", support::pattern(110000), 32768, multi_files());

    // Piece 1 is stream bytes [32768, 65536): the end of a.bin, all of b.bin,
    // and the start of c.bin.
    REQUIRE(f.deliver_piece(1) == BlockResult::piece_verified);

    const Bytes a = support::disk_bytes(f.dir.path() / "a.bin");
    const Bytes b = support::disk_bytes(f.dir.path() / "b.bin");
    const Bytes c = support::disk_bytes(f.dir.path() / "c.bin");
    REQUIRE(support::same(support::slice(a, 32768, 7232), support::slice(f.stream, 32768, 7232)));
    REQUIRE(support::same(b, support::slice(f.stream, 40000, 10000)));
    REQUIRE(support::same(support::slice(c, 0, 15536), support::slice(f.stream, 50000, 15536)));
}

TEST_CASE("bitfield uses the wire format", "[piece_manager]") {
    SECTION("4 pieces fit in one byte, piece 0 is the high bit") {
        Fixture f("pm_bitfield4", support::pattern(110000), 32768, multi_files());

        const Bytes none{0x00};
        REQUIRE(f.pm.bitfield() == none);

        REQUIRE(f.deliver_piece(0) == BlockResult::piece_verified);
        REQUIRE(f.deliver_piece(3) == BlockResult::piece_verified);
        const Bytes expected{0x90};  // bits 0 and 3: 1001 0000
        REQUIRE(f.pm.bitfield() == expected);
    }

    SECTION("10 pieces need two bytes, spare bits stay zero") {
        Fixture f("pm_bitfield10", support::pattern(163840), 16384, {{"ten.bin", 163840}});

        const Bytes none{0x00, 0x00};
        REQUIRE(f.pm.bitfield() == none);

        const std::vector<std::size_t> pieces = {0, 7, 9};
        for (const std::size_t piece : pieces) {
            REQUIRE(f.deliver_piece(piece) == BlockResult::piece_verified);
        }
        const Bytes expected{0x81, 0x40};  // 1000 0001 and 0100 0000
        REQUIRE(f.pm.bitfield() == expected);
    }
}

TEST_CASE("a complete download matches the original, piece order does not matter",
          "[piece_manager]") {
    Fixture f("pm_complete", support::pattern(110000), 32768, multi_files());

    const std::vector<std::size_t> order = {3, 2, 1, 0};
    for (const std::size_t piece : order) {
        REQUIRE_FALSE(f.pm.complete());
        REQUIRE(f.deliver_piece(piece) == BlockResult::piece_verified);
    }

    REQUIRE(f.pm.complete());
    REQUIRE(f.pm.verified_count() == 4);
    REQUIRE(f.pm.verified_bytes() == 110000);

    Bytes on_disk;
    for (const mt::FileEntry& file : f.meta.files) {
        const Bytes part = support::disk_bytes(f.dir.path() / file.path);
        on_disk.insert(on_disk.end(), part.begin(), part.end());
    }
    REQUIRE(support::same(on_disk, f.stream));
}

TEST_CASE("check_existing recognises data already on disk", "[piece_manager]") {
    Fixture f("pm_resume", support::pattern(110000), 32768, multi_files());

    // A fresh download folder contains nothing that verifies.
    f.pm.check_existing();
    REQUIRE(f.pm.verified_count() == 0);

    REQUIRE(f.deliver_piece(0) == BlockResult::piece_verified);
    REQUIRE(f.deliver_piece(2) == BlockResult::piece_verified);

    // A second manager over the same folder starts empty, then finds both pieces.
    PieceManager again(f.meta, Storage(f.meta, f.dir.path()));
    REQUIRE(again.verified_count() == 0);
    again.check_existing();
    REQUIRE(again.verified_count() == 2);
    REQUIRE(again.has_piece(0));
    REQUIRE_FALSE(again.has_piece(1));
    REQUIRE(again.has_piece(2));
    REQUIRE_FALSE(again.has_piece(3));
    REQUIRE(again.verified_bytes() == 65536);

    // Damage one byte inside piece 2: c.bin position 20000 is stream byte 70000.
    flip_byte(f.dir.path() / "c.bin", 20000);
    PieceManager damaged(f.meta, Storage(f.meta, f.dir.path()));
    damaged.check_existing();
    REQUIRE(damaged.verified_count() == 1);
    REQUIRE(damaged.has_piece(0));
    REQUIRE_FALSE(damaged.has_piece(2));
}

TEST_CASE("the storage must match the torrent", "[piece_manager]") {
    const TempDir dir("pm_mismatch");
    const Bytes small = support::pattern(1000);
    const Bytes big = support::pattern(2000);
    const Metainfo a = make_meta(small, 16384, {{"a.bin", 1000}});
    const Metainfo b = make_meta(big, 16384, {{"b.bin", 2000}});

    REQUIRE_THROWS_AS(PieceManager(a, Storage(b, dir.path())), std::invalid_argument);
}


TEST_CASE("block_received follows the blocks that arrived", "[piece_manager]") {
    Fixture f("pm_block_received", support::pattern(110000), 32768, multi_files());

    REQUIRE_FALSE(f.pm.block_received(0, 0));

    f.deliver_block(0, 0);
    REQUIRE(f.pm.block_received(0, 0));
    REQUIRE_FALSE(f.pm.block_received(0, 1));
    REQUIRE_FALSE(f.pm.block_received(1, 0));

    // The piece completes and verifies: all of its blocks count as received.
    f.deliver_block(0, 1);
    REQUIRE(f.pm.has_piece(0));
    REQUIRE(f.pm.block_received(0, 0));
    REQUIRE(f.pm.block_received(0, 1));

    // A piece that fails its hash starts over: no block of it counts any more.
    f.deliver_block(1, 0);
    REQUIRE(f.pm.block_received(1, 0));
    Bytes bad = support::slice(f.stream, 32768 + 16384, 16384);
    bad[0] = static_cast<std::uint8_t>(bad[0] ^ 0xFF);
    REQUIRE(f.pm.on_block(1, 16384, bad) == BlockResult::piece_failed);
    REQUIRE_FALSE(f.pm.block_received(1, 0));
    REQUIRE_FALSE(f.pm.block_received(1, 1));

    REQUIRE_THROWS_AS(f.pm.block_received(4, 0), std::out_of_range);  // no such piece
    REQUIRE_THROWS_AS(f.pm.block_received(0, 2), std::out_of_range);  // piece 0 has 2 blocks
    REQUIRE_THROWS_AS(f.pm.block_received(3, 1), std::out_of_range);  // piece 3 has 1 block
}