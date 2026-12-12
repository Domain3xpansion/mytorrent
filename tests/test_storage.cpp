#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "torrent/metainfo.hpp"
#include "torrent/storage.hpp"
#include "util/file.hpp"

#ifndef MYTORRENT_TEST_DATA_DIR
#error "MYTORRENT_TEST_DATA_DIR must be defined by CMake"
#endif

using mt::Metainfo;
using mt::Storage;
using mt::StorageError;

namespace {

using Bytes = std::vector<std::uint8_t>;

// A fresh, empty folder in the system temp directory, deleted afterwards.
struct TempDir {
    explicit TempDir(const std::string& name)
        : path(std::filesystem::temp_directory_path() / ("mytorrent_test_" + name)) {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::filesystem::path path;
};

// Deterministic, non-repeating-looking bytes: element i of the stream
// starting at `start` is always the same value.
Bytes pattern(std::size_t count, std::size_t start = 0) {
    Bytes bytes(count);
    for (std::size_t i = 0; i < count; ++i) {
        bytes[i] = static_cast<std::uint8_t>(((start + i) * 31 + 7) % 251);
    }
    return bytes;
}

Bytes disk_bytes(const std::filesystem::path& path) {
    const std::string contents = mt::read_file(path);
    return Bytes(contents.begin(), contents.end());
}

Bytes slice(const Bytes& v, std::size_t from, std::size_t count) {
    return Bytes(v.data() + from, v.data() + from + count);
}

bool all_zero(const Bytes& v) {
    return std::all_of(v.begin(), v.end(), [](std::uint8_t b) { return b == 0; });
}

// Compares without making Catch2 print thousands of bytes on failure.
bool same(const Bytes& a, const Bytes& b) {
    return a == b;
}

Metainfo real_multi_torrent() {
    const std::filesystem::path dir{MYTORRENT_TEST_DATA_DIR};
    return mt::parse_metainfo(mt::read_file(dir / "multi.torrent"));
}

// Builds a Metainfo containing only what Storage uses.
Metainfo make_meta(const std::vector<std::pair<std::filesystem::path, std::int64_t>>& files) {
    Metainfo m;
    m.name = "test";
    m.piece_length = 16384;
    std::int64_t offset = 0;
    for (const auto& [path, length] : files) {
        m.files.push_back(mt::FileEntry{path, length, offset});
        offset += length;
    }
    m.total_length = offset;
    return m;
}

}  // namespace

TEST_CASE("Storage creates every file at its full size", "[storage]") {
    const TempDir dir("create");
    const Storage storage(real_multi_torrent(), dir.path);

    REQUIRE(storage.total_length() == 110000);
    REQUIRE(std::filesystem::file_size(dir.path / "multi" / "a.bin") == 40000);
    REQUIRE(std::filesystem::file_size(dir.path / "multi" / "b.bin") == 10000);
    REQUIRE(std::filesystem::file_size(dir.path / "multi" / "c.bin") == 60000);
}

TEST_CASE("Storage creates folders and empty files", "[storage]") {
    const TempDir dir("folders");
    const Metainfo meta = make_meta({{"album/a.txt", 10},
                                     {"album/empty.txt", 0},
                                     {"album/sub/deep/b.txt", 10}});
    const Storage storage(meta, dir.path);

    REQUIRE(std::filesystem::file_size(dir.path / "album" / "a.txt") == 10);
    REQUIRE(std::filesystem::exists(dir.path / "album" / "empty.txt"));
    REQUIRE(std::filesystem::file_size(dir.path / "album" / "empty.txt") == 0);
    REQUIRE(std::filesystem::file_size(dir.path / "album" / "sub" / "deep" / "b.txt") == 10);
}

TEST_CASE("a write that spans three files lands in the right places", "[storage]") {
    const TempDir dir("span");
    Storage storage(real_multi_torrent(), dir.path);

    // 20000 bytes at stream position 35000 (the paper exercise):
    //   5000 into a.bin at 35000, 10000 into b.bin at 0, 5000 into c.bin at 0.
    const Bytes data = pattern(20000);
    storage.write(35000, data);

    const Bytes a = disk_bytes(dir.path / "multi" / "a.bin");
    const Bytes b = disk_bytes(dir.path / "multi" / "b.bin");
    const Bytes c = disk_bytes(dir.path / "multi" / "c.bin");
    REQUIRE(a.size() == 40000);
    REQUIRE(b.size() == 10000);
    REQUIRE(c.size() == 60000);

    REQUIRE(all_zero(slice(a, 0, 35000)));
    REQUIRE(same(slice(a, 35000, 5000), slice(data, 0, 5000)));
    REQUIRE(same(b, slice(data, 5000, 10000)));
    REQUIRE(same(slice(c, 0, 5000), slice(data, 15000, 5000)));
    REQUIRE(all_zero(slice(c, 5000, 55000)));

    // Reading the same range back gives the same bytes.
    Bytes back(20000);
    storage.read(35000, back);
    REQUIRE(same(back, data));
}

TEST_CASE("a write that starts exactly where a file starts touches only that file",
          "[storage]") {
    const TempDir dir("boundary_start");
    Storage storage(real_multi_torrent(), dir.path);

    const Bytes data = pattern(5000);
    storage.write(40000, data);  // [40000, 45000): exactly the start of b.bin

    REQUIRE(all_zero(disk_bytes(dir.path / "multi" / "a.bin")));
    REQUIRE(same(slice(disk_bytes(dir.path / "multi" / "b.bin"), 0, 5000), data));
    REQUIRE(all_zero(disk_bytes(dir.path / "multi" / "c.bin")));
}

TEST_CASE("a write that ends exactly where a file ends touches only that file",
          "[storage]") {
    const TempDir dir("boundary_end");
    Storage storage(real_multi_torrent(), dir.path);

    const Bytes data = pattern(5000);
    storage.write(35000, data);  // [35000, 40000): exactly the end of a.bin

    REQUIRE(same(slice(disk_bytes(dir.path / "multi" / "a.bin"), 35000, 5000), data));
    REQUIRE(all_zero(disk_bytes(dir.path / "multi" / "b.bin")));
    REQUIRE(all_zero(disk_bytes(dir.path / "multi" / "c.bin")));
}

TEST_CASE("unwritten regions read back as zeros", "[storage]") {
    const TempDir dir("zeros");
    const Storage storage(real_multi_torrent(), dir.path);

    Bytes back(110000, 0xAA);  // pre-filled, so we know the read overwrote it
    storage.read(0, back);
    REQUIRE(all_zero(back));
}

TEST_CASE("the whole stream round-trips with awkward chunk sizes", "[storage]") {
    const TempDir dir("roundtrip");
    Storage storage(real_multi_torrent(), dir.path);

    const Bytes all = pattern(110000);
    for (std::size_t pos = 0; pos < all.size(); pos += 7777) {
        const std::size_t n = std::min<std::size_t>(7777, all.size() - pos);
        storage.write(static_cast<std::int64_t>(pos),
                      std::span<const std::uint8_t>(all.data() + pos, n));
    }

    Bytes back(all.size());
    for (std::size_t pos = 0; pos < back.size(); pos += 4096) {
        const std::size_t n = std::min<std::size_t>(4096, back.size() - pos);
        storage.read(static_cast<std::int64_t>(pos),
                     std::span<std::uint8_t>(back.data() + pos, n));
    }
    REQUIRE(same(back, all));
}

TEST_CASE("empty files do not disturb their neighbours", "[storage]") {
    const TempDir dir("emptyfile");
    const Metainfo meta = make_meta({{"a.txt", 10}, {"empty.txt", 0}, {"b.txt", 10}});
    Storage storage(meta, dir.path);

    const Bytes data = pattern(20);
    storage.write(0, data);

    REQUIRE(same(disk_bytes(dir.path / "a.txt"), slice(data, 0, 10)));
    REQUIRE(disk_bytes(dir.path / "empty.txt").empty());
    REQUIRE(same(disk_bytes(dir.path / "b.txt"), slice(data, 10, 10)));
}

TEST_CASE("ranges outside the stream are rejected", "[storage]") {
    const TempDir dir("ranges");
    Storage storage(real_multi_torrent(), dir.path);

    const Bytes one = pattern(1);
    Bytes buffer(10);

    REQUIRE_THROWS_AS(storage.write(-1, one), std::out_of_range);
    REQUIRE_THROWS_AS(storage.write(110000, one), std::out_of_range);
    REQUIRE_THROWS_AS(storage.write(109999, pattern(2)), std::out_of_range);
    REQUIRE_THROWS_AS(storage.write(std::numeric_limits<std::int64_t>::max(), one),
                      std::out_of_range);
    REQUIRE_THROWS_AS(storage.read(-1, buffer), std::out_of_range);
    REQUIRE_THROWS_AS(storage.read(109995, buffer), std::out_of_range);
    REQUIRE_THROWS_AS(storage.read(std::numeric_limits<std::int64_t>::max(), buffer),
                      std::out_of_range);

    // Ranges that fit exactly are fine, including an empty one at the very end.
    REQUIRE_NOTHROW(storage.write(109999, one));
    REQUIRE_NOTHROW(storage.read(109990, buffer));
    REQUIRE_NOTHROW(storage.write(110000, std::span<const std::uint8_t>{}));
}

TEST_CASE("reopening keeps data, and a wrong-size file is refused", "[storage]") {
    const TempDir dir("reopen");
    const Metainfo meta = real_multi_torrent();
    const Bytes data = pattern(100);

    {
        Storage first(meta, dir.path);
        first.write(0, data);
    }

    {
        const Storage again(meta, dir.path);
        Bytes back(100);
        again.read(0, back);
        REQUIRE(same(back, data));
    }

    std::filesystem::resize_file(dir.path / "multi" / "b.bin", 5);
    REQUIRE_THROWS_AS(Storage(meta, dir.path), StorageError);
}

TEST_CASE("a folder where a file should be is refused", "[storage]") {
    const TempDir dir("folder_in_the_way");
    std::filesystem::create_directories(dir.path / "multi" / "a.bin");
    REQUIRE_THROWS_AS(Storage(real_multi_torrent(), dir.path), StorageError);
}

TEST_CASE("unsafe paths are refused before anything is created", "[storage]") {
    const TempDir dir("unsafe");

    const std::vector<std::filesystem::path> bad_paths = {
        "../escape.bin", "a/../../escape.bin", "/etc/escape.bin", "./a.bin", ""};

    for (const std::filesystem::path& bad : bad_paths) {
        INFO("path: " << bad.string());
        const Metainfo meta = make_meta({{"ok.bin", 10}, {bad, 10}});
        REQUIRE_THROWS_AS(Storage(meta, dir.path), StorageError);

        // The good file listed BEFORE the bad one must not have been created.
        REQUIRE_FALSE(std::filesystem::exists(dir.path / "ok.bin"));
        REQUIRE_FALSE(std::filesystem::exists(dir.path.parent_path() / "escape.bin"));
    }
}