#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "tracker/announce.hpp"  // for PeerId
#include "util/sha1.hpp"

namespace mt {

inline constexpr std::string_view handshake_protocol = "BitTorrent protocol";

// 1 (name length) + 19 (name) + 8 (reserved) + 20 (info hash) + 20 (peer id)
inline constexpr std::size_t handshake_size = 68;

static_assert(1 + handshake_protocol.size() + 8 + 20 + 20 == handshake_size);

// Feature bits. We send zeros; we keep what the other side sends and ignore it.
using ReservedBits = std::array<std::uint8_t, 8>;

struct Handshake {
    ReservedBits reserved{};
    Sha1Hash info_hash{};  // which torrent this connection is about
    PeerId peer_id{};      // who the sender is
};

enum class HandshakeStatus {
    incomplete,  // everything seen so far is fine, but fewer than 68 bytes have arrived
    ok,          // a complete, well-formed handshake: see `handshake` and `consumed`
    invalid,     // not a BitTorrent handshake: close the connection
};

struct HandshakeParse {
    HandshakeStatus status = HandshakeStatus::incomplete;
    Handshake handshake{};       // filled only when status == ok
    std::size_t consumed = 0;    // 68 when status == ok, otherwise 0
    std::string_view reason{};   // a fixed text, set only when status == invalid
};

// What we do with a well-formed handshake we received.
enum class HandshakeVerdict {
    ok,
    wrong_info_hash,    // not the torrent we expected: close the connection
    connected_to_self,  // the peer id is our own: close the connection
};

// The 68 bytes to send.
[[nodiscard]] std::array<std::uint8_t, handshake_size> encode_handshake(
    const Handshake& handshake) noexcept;

// Looks at the first bytes of a connection. A wrong byte is reported as soon as
// it is visible, even if fewer than 68 bytes have arrived. Bytes after the 68th
// are ignored: the caller owns them (peers often send their first message in
// the same TCP segment).
[[nodiscard]] HandshakeParse decode_handshake(std::span<const std::uint8_t> bytes) noexcept;

// Checks a well-formed handshake against what we expected.
[[nodiscard]] HandshakeVerdict verify_handshake(const Handshake& received,
                                                const Sha1Hash& expected_info_hash,
                                                const PeerId& our_peer_id) noexcept;

}  // namespace mt