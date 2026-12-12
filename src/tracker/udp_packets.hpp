#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "tracker/announce.hpp"
#include "tracker/response.hpp"

namespace mt {

// The constant that every connect request starts with (BEP 15).
inline constexpr std::uint64_t udp_protocol_id = 0x41727101980;

inline constexpr std::size_t udp_connect_request_size = 16;
inline constexpr std::size_t udp_connect_response_size = 16;
inline constexpr std::size_t udp_announce_request_size = 98;
inline constexpr std::size_t udp_announce_response_header_size = 20;

// The first packet of the conversation: "I'd like a connection id".
[[nodiscard]] std::vector<std::uint8_t> encode_udp_connect_request(
    std::uint32_t transaction_id);

// The announce packet (98 bytes). num_want = -1 means "the tracker's default".
// Throws std::invalid_argument for a negative counter.
[[nodiscard]] std::vector<std::uint8_t> encode_udp_announce_request(
    std::uint64_t connection_id, std::uint32_t transaction_id, const AnnounceParams& params,
    std::uint32_t key, std::int32_t num_want = -1);

// Decodes a connect reply and returns the connection id.
//   std::nullopt: not a reply to our request (too short or another transaction
//                 id): ignore it and keep waiting.
//   TrackerError: an error packet for us, or a reply of the wrong kind or length.
[[nodiscard]] std::optional<std::uint64_t> decode_udp_connect_response(
    std::span<const std::uint8_t> packet, std::uint32_t transaction_id);

// Same rules for the announce reply; the result holds the clamped interval,
// the seeder and leecher counts and the usable peers.
[[nodiscard]] std::optional<TrackerResponse> decode_udp_announce_response(
    std::span<const std::uint8_t> packet, std::uint32_t transaction_id);

}  // namespace mt