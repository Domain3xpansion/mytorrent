#include "tracker/response.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

#include "bencode/decode.hpp"
#include "util/text.hpp"

namespace mt {
namespace {

using bencode::Value;

// An address a peer could really be reached at.
bool usable_address(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    const bool unspecified = a == 0 && b == 0 && c == 0 && d == 0;
    const bool broadcast = a == 255 && b == 255 && c == 255 && d == 255;
    const bool multicast = a >= 224 && a <= 239;
    return !(unspecified || broadcast || multicast);
}

std::string dotted_quad(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    return std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c) + "." +
           std::to_string(d);
}

// Parses "a.b.c.d" where every part is 1 to 3 digits and at most 255.
std::optional<std::array<std::uint8_t, 4>> parse_dotted_quad(std::string_view text) {
    std::array<std::uint8_t, 4> parts{};
    std::size_t index = 0;
    std::size_t pos = 0;

    while (index < 4) {
        std::size_t digits = 0;
        int value = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            value = value * 10 + (text[pos] - '0');
            ++pos;
            ++digits;
            if (digits > 3) {
                return std::nullopt;
            }
        }
        if (digits == 0 || value > 255) {
            return std::nullopt;
        }
        parts[index++] = static_cast<std::uint8_t>(value);

        if (index < 4) {
            if (pos >= text.size() || text[pos] != '.') {
                return std::nullopt;
            }
            ++pos;
        }
    }
    return pos == text.size() ? std::optional(parts) : std::nullopt;
}

void parse_dictionary_peers(const Value::List& list, std::vector<Peer>& out) {
    for (const Value& item : list) {
        if (out.size() >= max_peers_per_response) {
            break;
        }
        const auto* dict = std::get_if<Value::Dict>(&item.data);
        if (dict == nullptr) {
            continue;
        }
        const auto ip_it = dict->find("ip");
        const auto port_it = dict->find("port");
        if (ip_it == dict->end() || port_it == dict->end()) {
            continue;
        }
        const auto* ip = std::get_if<Value::String>(&ip_it->second.data);
        const auto* port = std::get_if<Value::Integer>(&port_it->second.data);
        if (ip == nullptr || port == nullptr || *port <= 0 || *port > 65535) {
            continue;
        }
        const auto address = parse_dotted_quad(*ip);
        if (!address || !usable_address((*address)[0], (*address)[1], (*address)[2], (*address)[3])) {
            continue;
        }
        out.push_back(Peer{dotted_quad((*address)[0], (*address)[1], (*address)[2], (*address)[3]),
                           static_cast<std::uint16_t>(*port)});
    }
}

}  // namespace

void parse_compact_peers(std::string_view bytes, std::vector<Peer>& out) {
    if (bytes.size() % 6 != 0) {
        throw TrackerError("the compact peer list has an invalid length");
    }
    for (std::size_t i = 0; i + 6 <= bytes.size() && out.size() < max_peers_per_response; i += 6) {
        const auto byte = [&](std::size_t k) {
            return static_cast<std::uint8_t>(bytes[i + k]);
        };
        const auto port = static_cast<std::uint16_t>((byte(4) << 8) | byte(5));
        if (port == 0 || !usable_address(byte(0), byte(1), byte(2), byte(3))) {
            continue;
        }
        out.push_back(Peer{dotted_quad(byte(0), byte(1), byte(2), byte(3)), port});
    }
}

TrackerResponse parse_tracker_response(std::string_view body) {
    Value document;
    try {
        document = bencode::decode(body);
    } catch (const bencode::DecodeError& e) {
        throw TrackerError(std::string("the tracker reply is not valid bencoding: ") + e.what());
    }

    const auto* root = std::get_if<Value::Dict>(&document.data);
    if (root == nullptr) {
        throw TrackerError("the tracker reply is not a dictionary");
    }

    // A failure reply wins over everything else in it.
    if (const auto it = root->find("failure reason"); it != root->end()) {
        const auto* reason = std::get_if<Value::String>(&it->second.data);
        throw TrackerError("the tracker reported a failure: " +
                           (reason != nullptr ? printable(*reason) : std::string("(no reason given)")));
    }

    TrackerResponse response;

    const auto interval_it = root->find("interval");
    if (interval_it == root->end()) {
        throw TrackerError("the tracker reply has no interval");
    }
    const auto* interval = std::get_if<Value::Integer>(&interval_it->second.data);
    if (interval == nullptr || *interval < 0) {
        throw TrackerError("the tracker reply has an invalid interval");
    }
    response.interval = std::clamp(std::chrono::seconds(*interval), min_announce_interval,
                                   max_announce_interval);

    if (const auto it = root->find("complete"); it != root->end()) {
        if (const auto* n = std::get_if<Value::Integer>(&it->second.data)) {
            response.complete = *n;
        }
    }
    if (const auto it = root->find("incomplete"); it != root->end()) {
        if (const auto* n = std::get_if<Value::Integer>(&it->second.data)) {
            response.incomplete = *n;
        }
    }
    if (const auto it = root->find("warning message"); it != root->end()) {
        if (const auto* text = std::get_if<Value::String>(&it->second.data)) {
            response.warning = *text;
        }
    }

    if (const auto it = root->find("peers"); it != root->end()) {
        if (const auto* compact = std::get_if<Value::String>(&it->second.data)) {
            parse_compact_peers(*compact, response.peers);
        } else if (const auto* list = std::get_if<Value::List>(&it->second.data)) {
            parse_dictionary_peers(*list, response.peers);
        } else {
            throw TrackerError("the tracker reply has an invalid peers field");
        }
    }
    return response;
}

}  // namespace mt