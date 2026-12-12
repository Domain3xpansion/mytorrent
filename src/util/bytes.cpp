#include "util/bytes.hpp"

#include <stdexcept>

namespace mt {
namespace {

template <typename T>
T read_be(std::span<const std::uint8_t> bytes, std::size_t offset) {
    constexpr std::size_t size = sizeof(T);
    // Written as a subtraction so that a huge offset cannot overflow a sum.
    if (bytes.size() < size || offset > bytes.size() - size) {
        throw std::out_of_range("read past the end of the buffer");
    }
    T value = 0;
    for (std::size_t i = 0; i < size; ++i) {
        value = static_cast<T>((value << 8) | bytes[offset + i]);
    }
    return value;
}

template <typename T>
void append_be(std::vector<std::uint8_t>& out, T value) {
    for (std::size_t i = sizeof(T); i > 0; --i) {
        out.push_back(static_cast<std::uint8_t>((value >> ((i - 1) * 8)) & 0xFF));
    }
}

}  // namespace

std::string to_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";

    std::string out;
    out.reserve(bytes.size() * 2);
    for (const std::uint8_t b : bytes) {
        out.push_back(digits[b >> 4]);
        out.push_back(digits[b & 0x0F]);
    }
    return out;
}

std::string url_encode(std::span<const std::uint8_t> bytes) {
    static constexpr char hex_digits[] = "0123456789ABCDEF";

    std::string out;
    out.reserve(bytes.size() * 3);  // worst case: every byte becomes %XX
    for (const std::uint8_t b : bytes) {
        const bool unreserved = (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') ||
                                (b >= '0' && b <= '9') || b == '.' || b == '-' ||
                                b == '_' || b == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(b));
        } else {
            out.push_back('%');
            out.push_back(hex_digits[b >> 4]);
            out.push_back(hex_digits[b & 0x0F]);
        }
    }
    return out;
}

std::uint16_t read_be16(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return read_be<std::uint16_t>(bytes, offset);
}

std::uint32_t read_be32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return read_be<std::uint32_t>(bytes, offset);
}

std::uint64_t read_be64(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return read_be<std::uint64_t>(bytes, offset);
}

void append_be16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    append_be<std::uint16_t>(out, value);
}

void append_be32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    append_be<std::uint32_t>(out, value);
}

void append_be64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    append_be<std::uint64_t>(out, value);
}

}  // namespace mt