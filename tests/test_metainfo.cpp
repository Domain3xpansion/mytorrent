#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "torrent/metainfo.hpp"
#include "util/bytes.hpp"
#include "util/file.hpp"
#include "util/sha1.hpp"

#ifndef MYTORRENT_TEST_DATA_DIR
#error "MYTORRENT_TEST_DATA_DIR must be defined by CMake"
#endif

using mt::Metainfo;
using mt::MetainfoError;
using mt::parse_metainfo;

namespace {

struct TestFile {
    std::vector<std::string> path;
    std::int64_t length;
};

TestFile make_file(std::initializer_list<std::string> path, std::int64_t length) {
    return TestFile{std::vector<std::string>(path), length};
}

std::filesystem::path data_dir() {
    return std::filesystem::path{MYTORRENT_TEST_DATA_DIR};
}

// Bencoded string: "abc" -> "3:abc"
std::string bstr(const std::string& s) {
    return std::to_string(s.size()) + ":" + s;
}

std::string single_file_torrent(const std::string& name, std::int64_t length,
                                std::int64_t piece_length, std::size_t hash_count) {
    const std::string info =
        "d6:lengthi" + std::to_string(length) + "e" +
        "4:name" + bstr(name) +
        "12:piece lengthi" + std::to_string(piece_length) + "e" +
        "6:pieces" + bstr(std::string(hash_count * 20, 'x')) + "e";
    return "d4:info" + info + "e";
}

std::string multi_file_torrent(const std::string& name, const std::vector<TestFile>& files,
                               std::int64_t piece_length, std::size_t hash_count) {
    std::string list;
    for (const TestFile& file : files) {
        std::string path;
        for (const std::string& component : file.path) {
            path += bstr(component);
        }
        list += "d6:lengthi" + std::to_string(file.length) + "e4:pathl" + path + "ee";
    }
    const std::string info =
        "d5:filesl" + list + "e" +
        "4:name" + bstr(name) +
        "12:piece lengthi" + std::to_string(piece_length) + "e" +
        "6:pieces" + bstr(std::string(hash_count * 20, 'x')) + "e";
    return "d4:info" + info + "e";
}

}  // namespace

TEST_CASE("parse_metainfo reads the real single-file torrent", "[torrent][metainfo]") {
    const Metainfo m = parse_metainfo(mt::read_file(data_dir() / "sample.torrent"));

    REQUIRE(m.name == "testdata.bin");
    REQUIRE(m.announce == "http://localhost:6969/announce");
    REQUIRE(m.piece_length == 32768);
    REQUIRE(m.total_length == 100000);
    REQUIRE_FALSE(m.is_multi_file);
    REQUIRE(m.piece_count() == 4);
    REQUIRE(mt::to_hex(m.info_hash) == "76031cbbac03d0e712e1152c3c4cd9edd7be6ca0");

    REQUIRE(m.files.size() == 1);
    REQUIRE(m.files[0].path.generic_string() == "testdata.bin");
    REQUIRE(m.files[0].length == 100000);
    REQUIRE(m.files[0].offset == 0);

    REQUIRE(m.piece_size(0) == 32768);
    REQUIRE(m.piece_size(2) == 32768);
    REQUIRE(m.piece_size(3) == 1696);
    REQUIRE_THROWS_AS(m.piece_size(4), std::out_of_range);
}

TEST_CASE("parse_metainfo reads the real multi-file torrent", "[torrent][metainfo]") {
    const Metainfo m = parse_metainfo(mt::read_file(data_dir() / "multi.torrent"));

    REQUIRE(m.name == "multi");
    REQUIRE(m.is_multi_file);
    REQUIRE(m.piece_length == 32768);
    REQUIRE(m.total_length == 110000);
    REQUIRE(m.piece_count() == 4);
    REQUIRE(mt::to_hex(m.info_hash) == "481246ab69e9904c482986f5a56eccdd881cf19e");

    REQUIRE(m.files.size() == 3);
    REQUIRE(m.files[0].path.generic_string() == "multi/a.bin");
    REQUIRE(m.files[0].length == 40000);
    REQUIRE(m.files[0].offset == 0);
    REQUIRE(m.files[1].path.generic_string() == "multi/b.bin");
    REQUIRE(m.files[1].length == 10000);
    REQUIRE(m.files[1].offset == 40000);
    REQUIRE(m.files[2].path.generic_string() == "multi/c.bin");
    REQUIRE(m.files[2].length == 60000);
    REQUIRE(m.files[2].offset == 50000);

    REQUIRE(m.piece_size(3) == 11696);

    std::int64_t sum = 0;
    for (std::size_t i = 0; i < m.piece_count(); ++i) {
        sum += m.piece_size(i);
    }
    REQUIRE(sum == m.total_length);
}

TEST_CASE("multi-file torrents may have subfolders and empty files",
          "[torrent][metainfo]") {
    const std::vector<TestFile> files = {
        make_file({"a.txt"}, 10),
        make_file({"empty.txt"}, 0),
        make_file({"sub", "b.txt"}, 10),
    };
    const Metainfo m = parse_metainfo(multi_file_torrent("album", files, 16384, 1));

    REQUIRE(m.files.size() == 3);
    REQUIRE(m.files[0].path.generic_string() == "album/a.txt");
    REQUIRE(m.files[0].offset == 0);
    REQUIRE(m.files[1].path.generic_string() == "album/empty.txt");
    REQUIRE(m.files[1].length == 0);
    REQUIRE(m.files[1].offset == 10);
    REQUIRE(m.files[2].path.generic_string() == "album/sub/b.txt");
    REQUIRE(m.files[2].offset == 10);  // same start as the empty file before it
    REQUIRE(m.total_length == 20);
    REQUIRE(m.piece_size(0) == 20);
}

TEST_CASE("announce is optional", "[torrent][metainfo]") {
    const Metainfo m = parse_metainfo(single_file_torrent("a", 10, 16384, 1));
    REQUIRE(m.announce.empty());
}

TEST_CASE("the info hash is computed from the original bytes", "[torrent][metainfo]") {
    // The keys of "info" are deliberately NOT in sorted order. If we hashed a
    // re-encoded copy, the bytes (and so the hash) would change.
    const std::string info =
        "d4:name1:a6:lengthi10e12:piece lengthi16384e6:pieces20:" + std::string(20, 'x') + "e";
    const std::string torrent = "d4:info" + info + "e";

    const Metainfo m = parse_metainfo(torrent);
    REQUIRE(mt::to_hex(m.info_hash) == mt::to_hex(mt::sha1(info)));
}

TEST_CASE("parse_metainfo rejects broken documents", "[torrent][metainfo]") {
    const std::string h20(20, 'x');
    const std::vector<std::string> bad = {
        "",                                // empty file
        "garbage",                         // not bencode
        "i5e",                             // not a dictionary
        "de",                              // no "info"
        "d4:infoi5ee",                     // "info" is not a dictionary
        "d4:infodee",                      // "info" is empty
        "d4:infod6:lengthi10e12:piece lengthi16384e6:pieces20:" + h20 + "ee",       // no name
        "d4:infod6:lengthi10e4:name1:a6:pieces20:" + h20 + "ee",                    // no piece length
        "d4:infod6:lengthi10e4:name1:a12:piece lengthi16384ee",                     // no pieces
        "d4:infod6:lengthi10e4:namei5e12:piece lengthi16384e6:pieces20:" + h20 + "ee",  // name not a string
        "d4:infod6:lengthi10e4:name1:a12:piece lengthi16384e6:pieces19:" +
            std::string(19, 'x') + "ee",                                            // 19 bytes of hashes
        "d4:infod5:filesle6:lengthi10e4:name1:a12:piece lengthi16384e6:pieces20:" +
            h20 + "ee",                                                             // both length and files
        "d4:infod4:name1:a12:piece lengthi16384e6:pieces20:" + h20 + "ee",          // neither
    };

    for (const std::string& document : bad) {
        INFO("document: " << document);
        REQUIRE_THROWS_AS(parse_metainfo(document), MetainfoError);
    }
}

TEST_CASE("parse_metainfo rejects unsafe or inconsistent single-file values",
          "[torrent][metainfo]") {
    REQUIRE_NOTHROW(parse_metainfo(single_file_torrent("a", 10, 16384, 1)));

    const std::vector<std::string> bad_names = {
        "", ".", "..", "a/b", "/etc", "a\\b", std::string("a\0b", 3)};
    for (const std::string& name : bad_names) {
        INFO("name size: " << name.size());
        REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent(name, 10, 16384, 1)),
                          MetainfoError);
    }

    // piece length: 1 byte up to 128 MiB is accepted, anything else is not
    REQUIRE_NOTHROW(parse_metainfo(single_file_torrent("a", 10, 134217728, 1)));
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", 10, 134217729, 1)),
                      MetainfoError);
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", 10, 0, 1)), MetainfoError);
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", 10, -1, 1)), MetainfoError);

    // lengths
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", -1, 16384, 1)), MetainfoError);
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", 0, 16384, 0)), MetainfoError);

    // 100000 bytes at 32768 per piece needs exactly 4 hashes
    REQUIRE_NOTHROW(parse_metainfo(single_file_torrent("a", 100000, 32768, 4)));
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", 100000, 32768, 3)),
                      MetainfoError);
    REQUIRE_THROWS_AS(parse_metainfo(single_file_torrent("a", 100000, 32768, 5)),
                      MetainfoError);
}

TEST_CASE("parse_metainfo rejects unsafe or inconsistent multi-file values",
          "[torrent][metainfo]") {
    const std::vector<TestFile> ok = {make_file({"a.txt"}, 10)};
    REQUIRE_NOTHROW(parse_metainfo(multi_file_torrent("album", ok, 16384, 1)));

    // unsafe folder name
    REQUIRE_THROWS_AS(parse_metainfo(multi_file_torrent("..", ok, 16384, 1)), MetainfoError);

    // unsafe or missing path components
    const std::vector<std::vector<TestFile>> bad_file_lists = {
        {make_file({"..", "x"}, 10)},                       // parent directory
        {make_file({"a/b"}, 10)},                           // separator inside a component
        {make_file({""}, 10)},                              // empty component
        {make_file({}, 10)},                                // empty path list
        {make_file({"a.txt"}, 10), make_file({"a.txt"}, 5)},  // duplicate path
        {make_file({"a.txt"}, -1)},                         // negative length
        {make_file({"a.txt"}, std::numeric_limits<std::int64_t>::max()),
         make_file({"b.txt"}, 1)},                          // total size overflows
    };
    for (const std::vector<TestFile>& files : bad_file_lists) {
        REQUIRE_THROWS_AS(parse_metainfo(multi_file_torrent("album", files, 16384, 1)),
                          MetainfoError);
    }

    // no files at all
    REQUIRE_THROWS_AS(parse_metainfo(multi_file_torrent("album", {}, 16384, 1)),
                      MetainfoError);
}