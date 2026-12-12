#include "torrent/metainfo.hpp"

#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include "bencode/decode.hpp"
#include "torrent/path_check.hpp"

namespace mt {
namespace {

using bencode::Value;

constexpr std::int64_t max_piece_length = std::int64_t{128} * 1024 * 1024;
constexpr std::size_t hash_size = std::tuple_size_v<Sha1Hash>;

const Value* find_key(const Value::Dict& dict, std::string_view key) {
    const auto it = dict.find(std::string(key));
    return it == dict.end() ? nullptr : &it->second;
}

const Value& require_key(const Value::Dict& dict, std::string_view key,
                         std::string_view where) {
    const Value* value = find_key(dict, key);
    if (value == nullptr) {
        throw MetainfoError(std::string(where) + " is missing \"" +
                            std::string(key) + "\"");
    }
    return *value;
}

const Value::Dict& require_dict(const Value& value, std::string_view what) {
    const auto* dict = std::get_if<Value::Dict>(&value.data);
    if (dict == nullptr) {
        throw MetainfoError(std::string(what) + " must be a dictionary");
    }
    return *dict;
}

const Value::List& require_list(const Value& value, std::string_view what) {
    const auto* list = std::get_if<Value::List>(&value.data);
    if (list == nullptr) {
        throw MetainfoError(std::string(what) + " must be a list");
    }
    return *list;
}

const Value::String& require_string(const Value& value, std::string_view what) {
    const auto* string = std::get_if<Value::String>(&value.data);
    if (string == nullptr) {
        throw MetainfoError(std::string(what) + " must be a string");
    }
    return *string;
}

Value::Integer require_integer(const Value& value, std::string_view what) {
    const auto* integer = std::get_if<Value::Integer>(&value.data);
    if (integer == nullptr) {
        throw MetainfoError(std::string(what) + " must be an integer");
    }
    return *integer;
}

}  // namespace

std::size_t Metainfo::piece_count() const noexcept {
    return piece_hashes.size();
}

std::int64_t Metainfo::piece_size(std::size_t index) const {
    if (index >= piece_hashes.size()) {
        throw std::out_of_range("piece index out of range");
    }
    if (index + 1 < piece_hashes.size()) {
        return piece_length;
    }
    // The last piece holds whatever the full-size pieces before it left over.
    return total_length - piece_length * static_cast<std::int64_t>(piece_hashes.size() - 1);
}

Metainfo parse_metainfo(std::string_view bytes) {
    bencode::DecodedDocument doc;
    try {
        doc = bencode::decode_with_ranges(bytes);
    } catch (const bencode::DecodeError& e) {
        throw MetainfoError(std::string("invalid bencoding: ") + e.what());
    }

    const Value::Dict& root = require_dict(doc.value, "the torrent file");
    const Value::Dict& info =
        require_dict(require_key(root, "info", "the torrent file"), "\"info\"");

    Metainfo m;

    // The infohash is the SHA-1 of the ORIGINAL bytes of the info dictionary.
    const auto range_it = doc.top_level_ranges.find("info");
    if (range_it == doc.top_level_ranges.end()) {
        throw MetainfoError("internal error: no byte range for \"info\"");
    }
    const bencode::ByteRange range = range_it->second;
    m.info_hash = sha1(bytes.substr(range.offset, range.length));

    if (const Value* announce = find_key(root, "announce")) {
        m.announce = require_string(*announce, "\"announce\"");
    }

    m.name = require_string(require_key(info, "name", "\"info\""), "\"name\"");
    if (!is_safe_path_component(m.name)) {
        throw MetainfoError("the torrent name is not a safe file name");
    }

    m.piece_length =
        require_integer(require_key(info, "piece length", "\"info\""), "\"piece length\"");
    if (m.piece_length <= 0 || m.piece_length > max_piece_length) {
        throw MetainfoError("\"piece length\" is out of range");
    }

    const std::string& pieces =
        require_string(require_key(info, "pieces", "\"info\""), "\"pieces\"");
    if (pieces.size() % hash_size != 0) {
        throw MetainfoError("\"pieces\" is not a multiple of 20 bytes");
    }
    m.piece_hashes.resize(pieces.size() / hash_size);
    for (std::size_t i = 0; i < m.piece_hashes.size(); ++i) {
        std::memcpy(m.piece_hashes[i].data(), pieces.data() + i * hash_size, hash_size);
    }

    const Value* length_value = find_key(info, "length");
    const Value* files_value = find_key(info, "files");
    if ((length_value == nullptr) == (files_value == nullptr)) {
        throw MetainfoError("\"info\" must contain exactly one of \"length\" and \"files\"");
    }

    if (length_value != nullptr) {
        // Single-file torrent: the file is named by "name".
        const std::int64_t length = require_integer(*length_value, "\"length\"");
        if (length < 0) {
            throw MetainfoError("\"length\" is negative");
        }
        m.files.push_back(FileEntry{std::filesystem::path(m.name), length, 0});
        m.total_length = length;
    } else {
        // Multi-file torrent: "name" is the top-level folder.
        m.is_multi_file = true;
        const Value::List& files = require_list(*files_value, "\"files\"");
        if (files.empty()) {
            throw MetainfoError("\"files\" is empty");
        }

        std::set<std::string> seen_paths;
        std::int64_t offset = 0;
        for (const Value& file_value : files) {
            const Value::Dict& file = require_dict(file_value, "a \"files\" entry");

            const std::int64_t length = require_integer(
                require_key(file, "length", "a \"files\" entry"), "a file \"length\"");
            if (length < 0) {
                throw MetainfoError("a file \"length\" is negative");
            }

            const Value::List& parts = require_list(
                require_key(file, "path", "a \"files\" entry"), "a file \"path\"");
            if (parts.empty()) {
                throw MetainfoError("a file \"path\" is empty");
            }

            std::filesystem::path path(m.name);
            for (const Value& part : parts) {
                const Value::String& component = require_string(part, "a path component");
                if (!is_safe_path_component(component)) {
                    throw MetainfoError("a path component is not a safe file name");
                }
                path /= component;
            }

            if (!seen_paths.insert(path.generic_string()).second) {
                throw MetainfoError("two files have the same path");
            }
            if (length > std::numeric_limits<std::int64_t>::max() - offset) {
                throw MetainfoError("the total size is too large");
            }

            m.files.push_back(FileEntry{std::move(path), length, offset});
            offset += length;
        }
        m.total_length = offset;
    }

    if (m.total_length <= 0) {
        throw MetainfoError("the torrent contains no data");
    }

    // ceil(total / piece_length), written so it cannot overflow.
    const std::int64_t expected_pieces =
        m.total_length / m.piece_length + (m.total_length % m.piece_length != 0 ? 1 : 0);
    if (static_cast<std::int64_t>(m.piece_hashes.size()) != expected_pieces) {
        throw MetainfoError("the number of piece hashes does not match the total size");
    }

    return m;
}

}  // namespace mt