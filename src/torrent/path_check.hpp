#pragma once

#include <string_view>

namespace mt {

// True if `component` can safely be used as ONE element of a file path:
// not empty, not "." or "..", no '/' or '\', no control characters.
// Bytes above 0x7f (UTF-8) are allowed.
[[nodiscard]] bool is_safe_path_component(std::string_view component) noexcept;

}  // namespace mt