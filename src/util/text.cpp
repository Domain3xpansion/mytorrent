#include "util/text.hpp"

#include <algorithm>

namespace mt {

std::string printable(std::span<const std::uint8_t> text, std::size_t max_length) {
    std::string out;
    out.reserve(std::min(text.size(), max_length) + 3);
    for (std::size_t i = 0; i < text.size() && i < max_length; ++i) {
        const std::uint8_t b = text[i];
        out.push_back(b >= 0x20 && b < 0x7F ? static_cast<char>(b) : '?');
    }
    if (text.size() > max_length) {
        out += "...";
    }
    return out;
}

std::string printable(std::string_view text, std::size_t max_length) {
    const auto* first = reinterpret_cast<const std::uint8_t*>(text.data());
    return printable(std::span<const std::uint8_t>(first, text.size()), max_length);
}

}  // namespace mt