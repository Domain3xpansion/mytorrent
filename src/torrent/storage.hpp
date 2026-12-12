#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <vector>

#include "torrent/metainfo.hpp"

namespace mt {

// Thrown for file system problems: cannot create, open, read or write a file,
// an existing file with the wrong size, or an unsafe path.
class StorageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Presents the torrent's files as ONE continuous byte stream.
// Offsets are positions in that stream, not inside any single file.
class Storage {
public:
    // Creates every file (and its folders) under `root` at its full size.
    // Existing files are kept, but must already have the right size.
    // Throws StorageError, and creates nothing if any path is unsafe.
    Storage(const Metainfo& meta, std::filesystem::path root);

    // Both throw std::out_of_range if [offset, offset + size) is not inside
    // the stream, and StorageError on I/O failure.
    void write(std::int64_t offset, std::span<const std::uint8_t> data);
    void read(std::int64_t offset, std::span<std::uint8_t> out) const;

    [[nodiscard]] std::int64_t total_length() const noexcept { return total_length_; }

private:
    void check_range(std::int64_t offset, std::size_t length) const;

    std::filesystem::path root_;
    std::vector<FileEntry> files_;
    std::int64_t total_length_;
};

}  // namespace mt