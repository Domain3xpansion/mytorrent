#include "peer/messages.hpp"

#include <limits>
#include <stdexcept>

#include "util/bytes.hpp"

namespace mt {
namespace {

// Payload sizes of the messages that have a fixed one.
constexpr std::size_t have_payload = 4;
constexpr std::size_t three_numbers_payload = 12;  // request and cancel: piece, begin, length
constexpr std::size_t piece_header = 8;            // piece and begin; the block follows
constexpr std::size_t port_payload = 2;

template <typename T>
std::optional<Message> without_payload(std::span<const std::uint8_t> payload) {
    if (!payload.empty()) {
        return std::nullopt;
    }
    return Message{T{}};
}

// Request and Cancel have the same three numbers.
template <typename T>
std::optional<Message> three_numbers(std::span<const std::uint8_t> payload) {
    if (payload.size() != three_numbers_payload) {
        return std::nullopt;
    }
    return Message{T{read_be32(payload, 0), read_be32(payload, 4), read_be32(payload, 8)}};
}

// Appends the length prefix and the id. `payload_size` is what follows the id.
struct Encoder {
    std::vector<std::uint8_t>& out;

    void header(MessageId id, std::size_t payload_size) const {
        constexpr std::size_t largest_payload = std::numeric_limits<std::uint32_t>::max() - 1;
        if (payload_size > largest_payload) {
            throw std::invalid_argument("the message is too large to encode");
        }
        out.reserve(4 + 1 + payload_size);
        append_be32(out, static_cast<std::uint32_t>(1 + payload_size));  // the id counts too
        out.push_back(static_cast<std::uint8_t>(id));
    }

    void operator()(const KeepAlive&) const { append_be32(out, 0); }
    void operator()(const Choke&) const { header(MessageId::choke, 0); }
    void operator()(const Unchoke&) const { header(MessageId::unchoke, 0); }
    void operator()(const Interested&) const { header(MessageId::interested, 0); }
    void operator()(const NotInterested&) const { header(MessageId::not_interested, 0); }

    void operator()(const Have& m) const {
        header(MessageId::have, have_payload);
        append_be32(out, m.piece);
    }

    void operator()(const BitfieldMessage& m) const {
        header(MessageId::bitfield, m.bits.size());
        out.insert(out.end(), m.bits.begin(), m.bits.end());
    }

    void operator()(const Request& m) const {
        header(MessageId::request, three_numbers_payload);
        append_be32(out, m.piece);
        append_be32(out, m.begin);
        append_be32(out, m.length);
    }

    void operator()(const Cancel& m) const {
        header(MessageId::cancel, three_numbers_payload);
        append_be32(out, m.piece);
        append_be32(out, m.begin);
        append_be32(out, m.length);
    }

    void operator()(const PieceMessage& m) const {
        header(MessageId::piece, piece_header + m.block.size());
        append_be32(out, m.piece);
        append_be32(out, m.begin);
        out.insert(out.end(), m.block.begin(), m.block.end());
    }

    void operator()(const PortMessage& m) const {
        header(MessageId::port, port_payload);
        append_be16(out, m.port);
    }

    void operator()(const UnknownMessage&) const {
        throw std::invalid_argument("an unknown message cannot be encoded");
    }
};

}  // namespace

std::optional<Message> decode_message(std::span<const std::uint8_t> body) {
    if (body.empty()) {
        return std::nullopt;
    }

    const std::uint8_t id = body[0];
    const std::span<const std::uint8_t> payload = body.subspan(1);

    // Every size is checked before anything is read, so the read_be calls below
    // can never run past the end of the input.
    switch (static_cast<MessageId>(id)) {
        case MessageId::choke:
            return without_payload<Choke>(payload);
        case MessageId::unchoke:
            return without_payload<Unchoke>(payload);
        case MessageId::interested:
            return without_payload<Interested>(payload);
        case MessageId::not_interested:
            return without_payload<NotInterested>(payload);
        case MessageId::have:
            if (payload.size() != have_payload) {
                return std::nullopt;
            }
            return Message{Have{read_be32(payload, 0)}};
        case MessageId::bitfield:
            return Message{BitfieldMessage{payload}};  // any length: the caller checks it
        case MessageId::request:
            return three_numbers<Request>(payload);
        case MessageId::cancel:
            return three_numbers<Cancel>(payload);
        case MessageId::piece:
            if (payload.size() < piece_header) {
                return std::nullopt;
            }
            return Message{PieceMessage{read_be32(payload, 0), read_be32(payload, 4),
                                        payload.subspan(piece_header)}};
        case MessageId::port:
            if (payload.size() != port_payload) {
                return std::nullopt;
            }
            return Message{PortMessage{read_be16(payload, 0)}};
    }

    // Any other id, for instance 20 (the extension protocol), is not an error.
    return Message{UnknownMessage{id, payload.size()}};
}

std::vector<std::uint8_t> encode_message(const Message& message) {
    std::vector<std::uint8_t> out;
    std::visit(Encoder{out}, message);
    return out;
}

}  // namespace mt