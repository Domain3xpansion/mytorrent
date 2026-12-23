#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "util/file.hpp"

namespace support {

using Bytes = std::vector<std::uint8_t>;

// A fresh, empty folder in the system temp directory, deleted afterwards.
class TempDir {
public:
    explicit TempDir(const std::string& name)
        : path_(std::filesystem::temp_directory_path() / ("mytorrent_test_" + name)) {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

// Deterministic bytes that depend on their position in the stream, so a
// misplaced block cannot accidentally look right.
inline Bytes pattern(std::size_t count, std::size_t start = 0) {
    Bytes bytes(count);
    for (std::size_t i = 0; i < count; ++i) {
        bytes[i] = static_cast<std::uint8_t>(((start + i) * 31 + 7) % 251);
    }
    return bytes;
}

inline Bytes slice(const Bytes& v, std::size_t from, std::size_t count) {
    return Bytes(v.data() + from, v.data() + from + count);
}

// Returns a bool so Catch2 never tries to print thousands of bytes.
inline bool same(const Bytes& a, const Bytes& b) {
    return a == b;
}

// For INFO(): says where two byte strings first differ, since a failed same() only says "false".
inline std::string first_difference(const Bytes& a, const Bytes& b) {
    if (a.size() != b.size()) {
        return "sizes differ: " + std::to_string(a.size()) + " and " + std::to_string(b.size());
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            return "first difference at byte " + std::to_string(i);
        }
    }
    return "identical";
}

inline Bytes disk_bytes(const std::filesystem::path& path) {
    const std::string contents = mt::read_file(path);
    return Bytes(contents.begin(), contents.end());
}

}  // namespace support