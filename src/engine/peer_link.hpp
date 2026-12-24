#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "peer/peer_state.hpp"

namespace mt {

// What the session needs from one connected peer. The real implementation wraps a
// PeerConnection; the tests use a fake that records every call.
//
// Every send_* function returns true if a message was queued and false if it queued nothing
// (not connected, a rule forbids it right now, or it would change nothing).
//
// RE-ENTRANCY: any call on a link may end the connection, and the owner then reports that to
// Session::on_closed() BEFORE the call returns. So the session never keeps a reference to its own
// per-peer data across a call on a link, and the owner must keep the link object alive until
// the session call that is running has returned.
class PeerLink {
public:
    PeerLink() = default;
    virtual ~PeerLink() = default;
    PeerLink(const PeerLink&) = delete;
    PeerLink& operator=(const PeerLink&) = delete;

    virtual bool send_interested() = 0;
    virtual bool send_not_interested() = 0;
    virtual bool send_have(std::uint32_t piece) = 0;
    virtual bool send_bitfield(std::span<const std::uint8_t> bits) = 0;
    virtual bool send_request(std::uint32_t piece, std::uint32_t begin, std::uint32_t length) = 0;
    virtual bool send_cancel(std::uint32_t piece, std::uint32_t begin, std::uint32_t length) = 0;
    virtual bool send_keep_alive() = 0;

    virtual void close(std::string_view reason) = 0;

    // The flags and the pieces of the peer. Valid from the handshake on.
    [[nodiscard]] virtual const PeerState& state() const = 0;
};

}  // namespace mt