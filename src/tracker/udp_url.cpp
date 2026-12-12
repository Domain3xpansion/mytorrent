#include "tracker/udp_url.hpp"

#include <cstddef>

#include "tracker/response.hpp"

namespace mt {
namespace {

char to_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool valid_host_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '-' || c == '_';
}

}  // namespace

bool is_udp_url(std::string_view url) noexcept {
    constexpr std::string_view prefix = "udp://";
    if (url.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (to_lower(url[i]) != prefix[i]) {
            return false;
        }
    }
    return true;
}

UdpTrackerAddress parse_udp_url(std::string_view url) {
    constexpr std::size_t scheme_length = 6;  // "udp://"
    if (!is_udp_url(url)) {
        throw TrackerError("the tracker URL does not start with udp://");
    }

    // The "authority" is everything up to the first '/', '?' or '#'.
    const std::string_view rest = url.substr(scheme_length);
    const std::size_t end = rest.find_first_of("/?#");
    const std::string_view authority =
        end == std::string_view::npos ? rest : rest.substr(0, end);

    if (authority.empty()) {
        throw TrackerError("the UDP tracker URL has no host");
    }
    if (authority.find('@') != std::string_view::npos) {
        throw TrackerError("the UDP tracker URL must not contain credentials");
    }
    if (authority.find_first_of("[]") != std::string_view::npos) {
        throw TrackerError("IPv6 tracker addresses are not supported yet");
    }

    const std::size_t colon = authority.find(':');
    if (colon == std::string_view::npos) {
        throw TrackerError("the UDP tracker URL has no port");
    }
    if (authority.find(':', colon + 1) != std::string_view::npos) {
        throw TrackerError("the UDP tracker URL has more than one colon");
    }

    const std::string_view host = authority.substr(0, colon);
    const std::string_view port_text = authority.substr(colon + 1);

    if (host.empty()) {
        throw TrackerError("the UDP tracker URL has no host");
    }
    for (const char c : host) {
        if (!valid_host_char(c)) {
            throw TrackerError("the UDP tracker URL has an invalid host");
        }
    }

    // One to five digits, so the value cannot overflow before we range-check it.
    if (port_text.empty() || port_text.size() > 5) {
        throw TrackerError("the UDP tracker URL has an invalid port");
    }
    std::uint32_t port = 0;
    for (const char c : port_text) {
        if (c < '0' || c > '9') {
            throw TrackerError("the UDP tracker URL has an invalid port");
        }
        port = port * 10 + static_cast<std::uint32_t>(c - '0');
    }
    if (port == 0 || port > 65535) {
        throw TrackerError("the UDP tracker URL has an invalid port");
    }

    return UdpTrackerAddress{std::string(host), static_cast<std::uint16_t>(port)};
}

}  // namespace mt