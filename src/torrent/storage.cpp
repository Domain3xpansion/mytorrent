#include "torrent/storage.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <string>
#include <utility>

namespace mt {
namespace {

void check_relative_path(const std::filesystem::path& path) {
    if (path.empty() || path.is_absolute() || path.has_root_name() ||
        path.has_root_directory()) {
        throw StorageError("unsafe file path: " + path.string());
    }
    for (const auto& part : path) {
        if (part.empty() || part == "." || part == "..") {
            throw StorageError("unsafe file path: " + path.string());
        }
    }
}

// Calls fn(file_index, position_in_file, position_in_buffer, byte_count) once
// for every file that overlaps the stream range [offset, offset + length).
// The caller must already have checked that the range lies inside the stream.
template <typename Fn>
void for_each_segment(const std::vector<FileEntry>& files, std::int64_t offset,
                      std::int64_t length, Fn&& fn) {
    const std::int64_t end = offset + length;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const FileEntry& file = files[i];
        const std::int64_t start = std::max(offset, file.offset);
        const std::int64_t stop = std::min(end, file.offset + file.length);
        if (start < stop) {  // strictly less: touching a boundary is not overlap
            fn(i, start - file.offset, start - offset, stop - start);
        }
    }
}

}  // namespace

Storage::Storage(const Metainfo& meta, std::filesystem::path root)
    : root_(std::move(root)), files_(meta.files), total_length_(meta.total_length) {
    // Validate everything first, so a bad torrent creates nothing on disk.
    for (const FileEntry& file : files_) {
        check_relative_path(file.path);
    }

    try {
        for (const FileEntry& file : files_) {
            const std::filesystem::path path = root_ / file.path;
            std::filesystem::create_directories(path.parent_path());

            if (std::filesystem::exists(path)) {
                if (!std::filesystem::is_regular_file(path)) {
                    throw StorageError("not a regular file: " + path.string());
                }
                if (std::filesystem::file_size(path) !=
                    static_cast<std::uintmax_t>(file.length)) {
                    throw StorageError("existing file has the wrong size: " + path.string());
                }
            } else {
                {
                    std::ofstream create(path, std::ios::binary);
                    if (!create) {
                        throw StorageError("cannot create " + path.string());
                    }
                }
                std::filesystem::resize_file(path, static_cast<std::uintmax_t>(file.length));
            }
        }
    } catch (const std::filesystem::filesystem_error& e) {
        throw StorageError(std::string("file system error: ") + e.what());
    }
}

void Storage::check_range(std::int64_t offset, std::size_t length) const {
    if (offset < 0 || offset > total_length_) {
        throw std::out_of_range("storage offset is outside the stream");
    }
    // total_length_ - offset is >= 0 here, and the subtraction cannot overflow.
    if (static_cast<std::uint64_t>(length) >
        static_cast<std::uint64_t>(total_length_ - offset)) {
        throw std::out_of_range("storage range extends past the end of the stream");
    }
}

void Storage::write(std::int64_t offset, std::span<const std::uint8_t> data) {
    check_range(offset, data.size());

    for_each_segment(
        files_, offset, static_cast<std::int64_t>(data.size()),
        [&](std::size_t file_index, std::int64_t file_pos, std::int64_t data_pos,
            std::int64_t count) {
            const std::filesystem::path path = root_ / files_[file_index].path;

            // in|out without trunc: open the existing file and keep its contents.
            std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
            if (!file) {
                throw StorageError("cannot open " + path.string());
            }
            file.seekp(static_cast<std::streamoff>(file_pos));
            file.write(reinterpret_cast<const char*>(data.data()) + data_pos,
                       static_cast<std::streamsize>(count));
            file.flush();
            if (!file) {
                throw StorageError("write failed: " + path.string());
            }
        });
}

void Storage::read(std::int64_t offset, std::span<std::uint8_t> out) const {
    check_range(offset, out.size());

    for_each_segment(
        files_, offset, static_cast<std::int64_t>(out.size()),
        [&](std::size_t file_index, std::int64_t file_pos, std::int64_t out_pos,
            std::int64_t count) {
            const std::filesystem::path path = root_ / files_[file_index].path;

            std::ifstream file(path, std::ios::binary);
            if (!file) {
                throw StorageError("cannot open " + path.string());
            }
            file.seekg(static_cast<std::streamoff>(file_pos));
            file.read(reinterpret_cast<char*>(out.data()) + out_pos,
                      static_cast<std::streamsize>(count));
            if (file.gcount() != static_cast<std::streamsize>(count)) {
                throw StorageError("short read: " + path.string());
            }
        });
}

}  // namespace mt