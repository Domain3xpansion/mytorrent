#include "torrent/path_check.hpp"

namespace mt {

bool is_safe_path_component(std::string_view component) noexcept {
    if (component.empty() || component == "." || component == "..") {
        return false;
    }

    for (const char ch : component) {
        // Cast first: plain char may be signed, which would make every byte
        // above 0x7f (UTF-8) look like a negative number.
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20 || byte == 0x7f || ch == '/' || ch == '\\') {
            return false;
        }
    }
    return true;
}

}  // namespace mt