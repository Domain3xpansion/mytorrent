#include "peer/handshake.hpp"

#include <algorithm>

namespace mt {
namespace {

constexpr std::size_t reserved_offset = 1 + handshake_protocol.size();  // 20
constexpr std::size_t info_hash_offset = reserved_offset + 8;           // 28
constexpr std::size_t peer_id_offset = info_hash_offset + 20;           // 48

static_assert(peer_id_offset + 20 == handshake_size);

HandshakeParse reject(std::string_view reason) noexcept {
    HandshakeParse result;
    result.status = HandshakeStatus::invalid;
    result.reason = reason;
    return result;
}

}  // namespace

std::array<std::uint8_t, handshake_size> encode_handshake(const Handshake& handshake) noexcept {
    std::array<std::uint8_t, handshake_size> out{};

    out[0] = static_cast<std::uint8_t>(handshake_protocol.size());
    for (std::size_t i = 0; i < handshake_protocol.size(); ++i) {
        out[1 + i] = static_cast<std::uint8_t>(handshake_protocol[i]);
    }
    std::copy(handshake.reserved.begin(), handshake.reserved.end(), out.data() + reserved_offset);
    std::copy(handshake.info_hash.begin(), handshake.info_hash.end(), out.data() + info_hash_offset);
    std::copy(handshake.peer_id.begin(), handshake.peer_id.end(), out.data() + peer_id_offset);
    return out;
}

HandshakeParse decode_handshake(std::span<const std::uint8_t> bytes) noexcept {
    // Judge whatever has arrived so far: a wrong byte is noticed the moment it
    // is visible, so a stranger cannot make us wait for bytes that will never be right.
    if (!bytes.empty() && static_cast<std::size_t>(bytes[0]) != handshake_protocol.size()) {
        return reject("the protocol name has the wrong length");
    }

    const std::size_t name_bytes_seen =
        std::min(bytes.empty() ? std::size_t{0} : bytes.size() - 1, handshake_protocol.size());
    for (std::size_t i = 0; i < name_bytes_seen; ++i) {
        if (bytes[1 + i] != static_cast<std::uint8_t>(handshake_protocol[i])) {
            return reject("the protocol name is not BitTorrent protocol");
        }
    }

    if (bytes.size() < handshake_size) {
        return HandshakeParse{};  // incomplete: so far so good
    }

    HandshakeParse result;
    result.status = HandshakeStatus::ok;
    std::copy_n(bytes.data() + reserved_offset, result.handshake.reserved.size(),
                result.handshake.reserved.begin());
    std::copy_n(bytes.data() + info_hash_offset, result.handshake.info_hash.size(),
                result.handshake.info_hash.begin());
    std::copy_n(bytes.data() + peer_id_offset, result.handshake.peer_id.size(),
                result.handshake.peer_id.begin());
    result.consumed = handshake_size;
    return result;
}

HandshakeVerdict verify_handshake(const Handshake& received, const Sha1Hash& expected_info_hash,
                                  const PeerId& our_peer_id) noexcept {
    if (received.info_hash != expected_info_hash) {
        return HandshakeVerdict::wrong_info_hash;
    }
    if (received.peer_id == our_peer_id) {
        return HandshakeVerdict::connected_to_self;
    }
    return HandshakeVerdict::ok;
}

}  // namespace mt