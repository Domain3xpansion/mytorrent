#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace mt {

// The id byte that follows the length prefix of a message.
enum class MessageId : std::uint8_t {
    choke = 0,
    unchoke = 1,
    interested = 2,
    not_interested = 3,
    have = 4,
    bitfield = 5,
    request = 6,
    piece = 7,
    cancel = 8,
    port = 9,
};

// A message of length 0 on the wire: no id, no payload. It is never produced by
// decode_message() (a body always has an id), only by the stream parser.
struct KeepAlive {};

struct Choke {};
struct Unchoke {};
struct Interested {};
struct NotInterested {};

struct Have {
    std::uint32_t piece = 0;
};

// LIFETIME: `bits` is a VIEW into the buffer the message was decoded from. It is
// valid only as long as that buffer is neither modified nor destroyed. Copy the
// bytes if you need them later. Whether the length is right for this torrent is
// for the caller to check.
struct BitfieldMessage {
    std::span<const std::uint8_t> bits;
};

struct Request {
    std::uint32_t piece = 0;
    std::uint32_t begin = 0;   // byte offset inside the piece
    std::uint32_t length = 0;  // an UNCHECKED number from the peer
};

struct Cancel {
    std::uint32_t piece = 0;
    std::uint32_t begin = 0;
    std::uint32_t length = 0;
};

// One block of a piece (the name is historical). Same LIFETIME rule as above for
// `block`. An empty block is structurally valid: whether it is acceptable is for
// a higher layer to judge.
struct PieceMessage {
    std::uint32_t piece = 0;
    std::uint32_t begin = 0;
    std::span<const std::uint8_t> block;
};

struct PortMessage {
    std::uint16_t port = 0;  // the DHT port of the sender
};

// An id we do not know (for instance 20, the extension protocol). Not an error:
// the caller skips it.
struct UnknownMessage {
    std::uint8_t id = 0;
    std::size_t payload_size = 0;
};

using Message = std::variant<KeepAlive, Choke, Unchoke, Interested, NotInterested, Have,
                             BitfieldMessage, Request, Cancel, PieceMessage, PortMessage,
                             UnknownMessage>;

// Decodes one message BODY: the id byte followed by the payload, WITHOUT the 4-byte
// length prefix (the stream parser owns that).
//
// Returns std::nullopt for a protocol violation: an empty body, or a known id whose
// payload size is wrong (have 4, request and cancel 12, port 2, the four flag
// messages 0, piece at least 8). Unknown ids are returned as UnknownMessage.
// Only the SHAPE is checked: whether indices and lengths make sense for a torrent
// is for the caller to decide.
//
// The result may contain views into `body`: keep `body` alive and unchanged for
// as long as you use the message.
[[nodiscard]] std::optional<Message> decode_message(std::span<const std::uint8_t> body);

// The full wire bytes of a message, length prefix included. The result owns its
// bytes (a block or bitfield is copied), so it does not depend on the message's views.
// Throws std::invalid_argument for an UnknownMessage, and for a message too large
// for the 32-bit length prefix.
[[nodiscard]] std::vector<std::uint8_t> encode_message(const Message& message);

}  // namespace mt