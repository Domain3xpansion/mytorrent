#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace mt {

// Reads a whole file as raw bytes (NUL bytes included).
// Throws std::runtime_error if the path is not a readable regular file,
// or if the file is larger than max_size bytes.
[[nodiscard]] std::string read_file(const std::filesystem::path& path,
                                    std::size_t max_size = std::size_t{64} * 1024 * 1024);

}  // namespace mt