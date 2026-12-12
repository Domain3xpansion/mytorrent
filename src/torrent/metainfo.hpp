#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "util/sha1.hpp"

namespace mt {

// Thrown when a .torrent file is malformed, unsafe or inconsistent.
class MetainfoError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct FileEntry {
    std::filesystem::path path;  // relative to the download folder, e.g. "multi/a.bin"
    std::int64_t length = 0;
    std::int64_t offset = 0;     // where this file starts in the concatenated stream
};

struct Metainfo {
    std::string name;       // file name (single-file) or folder name (multi-file)
    std::string announce;   // empty if the torrent has no tracker URL
    std::int64_t piece_length = 0;
    std::vector<Sha1Hash> piece_hashes;
    std::vector<FileEntry> files;
    std::int64_t total_length = 0;
    Sha1Hash info_hash{};
    bool is_multi_file = false;

    [[nodiscard]] std::size_t piece_count() const noexcept;

    // Size of one piece in bytes; the last piece may be shorter.
    // Throws std::out_of_range if index >= piece_count().
    [[nodiscard]] std::int64_t piece_size(std::size_t index) const;
};

// Parses and validates the bytes of a .torrent file.
// Throws MetainfoError on any problem.
[[nodiscard]] Metainfo parse_metainfo(std::string_view torrent_bytes);

}  // namespace mt