#include "util/file.hpp"

#include <cstdint>
#include <fstream>
#include <ios>
#include <stdexcept>
#include <system_error>

namespace mt {

std::string read_file(const std::filesystem::path& path, std::size_t max_size) {
    std::error_code ec;

    const std::filesystem::file_status status = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::exists(status)) {
        throw std::runtime_error("file does not exist: " + path.string());
    }
    if (!std::filesystem::is_regular_file(status)) {
        throw std::runtime_error("not a regular file: " + path.string());
    }

    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        throw std::runtime_error("cannot get the size of " + path.string() + ": " +
                                 ec.message());
    }
    if (size > max_size) {
        throw std::runtime_error("file is too large: " + path.string());
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open " + path.string());
    }

    std::string data(static_cast<std::size_t>(size), '\0');
    in.read(data.data(), static_cast<std::streamsize>(size));
    if (in.gcount() != static_cast<std::streamsize>(size)) {
        throw std::runtime_error("could not read the whole file: " + path.string());
    }
    return data;
}

}  // namespace mt