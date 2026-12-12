#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <stdexcept>
#include <string>
#include <system_error>

#include "util/file.hpp"

namespace {

// Creates a file in the system temp folder and deletes it when destroyed.
struct TempFile {
    TempFile(const std::string& name, const std::string& contents)
        : path(std::filesystem::temp_directory_path() / name) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    }

    ~TempFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;

    std::filesystem::path path;
};

}  // namespace

TEST_CASE("read_file returns the exact bytes", "[util][file]") {
    // 'a', NUL, 'b', 0xFF, CR, LF
    const std::string contents("a\0b\xff\r\n", 6);
    const TempFile file("mytorrent_test_exact.bin", contents);

    const std::string read = mt::read_file(file.path);
    REQUIRE(read.size() == 6);
    REQUIRE(read == contents);
}

TEST_CASE("read_file handles empty and larger files", "[util][file]") {
    const TempFile empty("mytorrent_test_empty.bin", "");
    REQUIRE(mt::read_file(empty.path).empty());

    std::string big(100000, '\0');
    for (std::size_t i = 0; i < big.size(); ++i) {
        big[i] = static_cast<char>(i % 256);
    }
    const TempFile file("mytorrent_test_big.bin", big);
    REQUIRE(mt::read_file(file.path) == big);
}

TEST_CASE("read_file rejects missing paths and directories", "[util][file]") {
    const auto missing = std::filesystem::temp_directory_path() / "mytorrent_no_such_file";
    REQUIRE_THROWS_AS(mt::read_file(missing), std::runtime_error);
    REQUIRE_THROWS_AS(mt::read_file(std::filesystem::temp_directory_path()),
                      std::runtime_error);
}

TEST_CASE("read_file enforces the size limit", "[util][file]") {
    const TempFile file("mytorrent_test_limit.bin", std::string(10, 'x'));

    REQUIRE(mt::read_file(file.path, 10).size() == 10);
    REQUIRE_THROWS_AS(mt::read_file(file.path, 9), std::runtime_error);
}