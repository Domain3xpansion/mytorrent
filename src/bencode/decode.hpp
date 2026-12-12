#pragma once

#include <cstddef>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

#include "bencode/value.hpp"

namespace mt::bencode {

class DecodeError : public std::runtime_error {
public:
    DecodeError(const std::string& message, std::size_t offset)
        : std::runtime_error(message + " at byte " + std::to_string(offset)),
          offset_(offset) {}

    std::size_t offset() const noexcept { return offset_; }

private:
    std::size_t offset_;
};

// A run of bytes inside the input: [offset, offset + length).
struct ByteRange {
    std::size_t offset = 0;
    std::size_t length = 0;
};

struct DecodedDocument {
    Value value;

    // Filled only when the document's root is a dictionary: for each of its
    // keys, where that key's value sits in the original input.
    std::map<std::string, ByteRange> top_level_ranges;
};

// Decodes exactly one bencoded value. Throws DecodeError on malformed input.
[[nodiscard]] Value decode(std::string_view input);

// Same as decode(), and also reports where each top-level dictionary value
// starts and how long it is, so callers can hash the exact original bytes.
[[nodiscard]] DecodedDocument decode_with_ranges(std::string_view input);

}  // namespace mt::bencode