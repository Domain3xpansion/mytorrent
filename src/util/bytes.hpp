#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mt {

// Lowercase hexadecimal, two characters per byte: {0x00, 0xff} -> "00ff".
[[nodiscard]] std::string to_hex(std::span<const std::uint8_t> bytes);

// Percent-encodes raw bytes for a URL query string. The bytes A-Z a-z 0-9
// . - _ ~ are kept as they are; every other byte becomes %XX with UPPERCASE
// hex digits. The input is raw bytes, not text: a 0x00 byte is just "%00".
[[nodiscard]] std::string url_encode(std::span<const std::uint8_t> bytes);

// Big-endian ("network order") integers: the most significant byte comes first.
// The read functions throw std::out_of_range if fewer bytes than the integer
// needs are left at `offset`.
[[nodiscard]] std::uint16_t read_be16(std::span<const std::uint8_t> bytes, std::size_t offset);
[[nodiscard]] std::uint32_t read_be32(std::span<const std::uint8_t> bytes, std::size_t offset);
[[nodiscard]] std::uint64_t read_be64(std::span<const std::uint8_t> bytes, std::size_t offset);

// Append the integer to the end of `out`, most significant byte first.
void append_be16(std::vector<std::uint8_t>& out, std::uint16_t value);
void append_be32(std::vector<std::uint8_t>& out, std::uint32_t value);
void append_be64(std::vector<std::uint8_t>& out, std::uint64_t value);

}  // namespace mt