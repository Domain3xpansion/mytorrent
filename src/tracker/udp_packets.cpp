#include "tracker/udp_packets.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>

#include "util/bytes.hpp"
#include "util/text.hpp"

namespace mt {
namespace {

constexpr std::uint32_t action_connect = 0;
constexpr std::uint32_t action_announce = 1;
constexpr std::uint32_t action_error = 3;
constexpr std::size_t header_size = 8;  // action + transaction id, in every reply
constexpr std::size_t peer_size = 6;    // one compact peer

// The UDP numbers differ from our enum's order and from HTTP's names.
std::uint32_t udp_event_code(AnnounceEvent event) {
    switch (event) {
        case AnnounceEvent::none:
            return 0;
        case AnnounceEvent::completed:
            return 1;
        case AnnounceEvent::started:
            return 2;
        case AnnounceEvent::stopped:
            return 3;
    }
    throw std::invalid_argument("unknown announce event");
}

// What every reply has in common. Returns false if the packet is not a reply
// to our request (too short, or another transaction id): the caller ignores it.
// Throws TrackerError for an error packet, or for a reply of the wrong kind.
bool accept_reply(std::span<const std::uint8_t> packet, std::uint32_t transaction_id,
                  std::uint32_t expected_action) {
    if (packet.size() < header_size || read_be32(packet, 4) != transaction_id) {
        return false;
    }

    const std::uint32_t action = read_be32(packet, 0);
    if (action == action_error) {
        throw TrackerError("the tracker reported an error: " +
                           printable(packet.subspan(header_size)));
    }
    if (action != expected_action) {
        throw TrackerError("the tracker sent an unexpected kind of reply");
    }
    return true;
}

}  // namespace

std::vector<std::uint8_t> encode_udp_connect_request(std::uint32_t transaction_id) {
    std::vector<std::uint8_t> out;
    out.reserve(udp_connect_request_size);
    append_be64(out, udp_protocol_id);
    append_be32(out, action_connect);
    append_be32(out, transaction_id);
    return out;
}

std::vector<std::uint8_t> encode_udp_announce_request(std::uint64_t connection_id,
                                                      std::uint32_t transaction_id,
                                                      const AnnounceParams& params,
                                                      std::uint32_t key, std::int32_t num_want) {
    if (params.uploaded < 0 || params.downloaded < 0 || params.left < 0) {
        throw std::invalid_argument("announce counters must not be negative");
    }

    std::vector<std::uint8_t> out;
    out.reserve(udp_announce_request_size);
    append_be64(out, connection_id);
    append_be32(out, action_announce);
    append_be32(out, transaction_id);
    out.insert(out.end(), params.info_hash.begin(), params.info_hash.end());
    out.insert(out.end(), params.peer_id.begin(), params.peer_id.end());
    append_be64(out, static_cast<std::uint64_t>(params.downloaded));  // UDP order:
    append_be64(out, static_cast<std::uint64_t>(params.left));        // downloaded, left,
    append_be64(out, static_cast<std::uint64_t>(params.uploaded));    // uploaded
    append_be32(out, udp_event_code(params.event));
    append_be32(out, 0);  // IP address: 0 = "use the address this packet comes from"
    append_be32(out, key);
    append_be32(out, static_cast<std::uint32_t>(num_want));
    append_be16(out, params.port);
    return out;
}

std::optional<std::uint64_t> decode_udp_connect_response(std::span<const std::uint8_t> packet,
                                                         std::uint32_t transaction_id) {
    if (!accept_reply(packet, transaction_id, action_connect)) {
        return std::nullopt;
    }
    if (packet.size() != udp_connect_response_size) {
        throw TrackerError("the tracker's connect reply has an invalid length");
    }
    return read_be64(packet, 8);
}

std::optional<TrackerResponse> decode_udp_announce_response(std::span<const std::uint8_t> packet,
                                                            std::uint32_t transaction_id) {
    if (!accept_reply(packet, transaction_id, action_announce)) {
        return std::nullopt;
    }
    if (packet.size() < udp_announce_response_header_size ||
        (packet.size() - udp_announce_response_header_size) % peer_size != 0) {
        throw TrackerError("the tracker's announce reply has an invalid length");
    }

    TrackerResponse response;
    response.interval = std::clamp(std::chrono::seconds(read_be32(packet, 8)),
                                   min_announce_interval, max_announce_interval);
    response.incomplete = read_be32(packet, 12);  // leechers come first...
    response.complete = read_be32(packet, 16);    // ...then seeders

    const std::string_view peers(
        reinterpret_cast<const char*>(packet.data()) + udp_announce_response_header_size,
        packet.size() - udp_announce_response_header_size);
    parse_compact_peers(peers, response.peers);
    return response;
}

}  // namespace mt