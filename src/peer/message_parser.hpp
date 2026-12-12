#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "peer/messages.hpp"

namespace mt {

// The largest "piece" message: 1 (id) + 4 (piece) + 4 (begin) + a 16 KiB block.
inline constexpr std::size_t max_piece_message_length = 1 + 8 + 16384;  // 16393

// Headroom on top of the largest normal message, for harmless surprises.
inline constexpr std::size_t message_length_slack = 64;

// The longest message we accept from a peer on a torrent with `piece_count` pieces:
// the larger of a full "piece" message and the bitfield (1 + ceil(pieces / 8)),
// plus the slack. Pass the result to MessageParser.
[[nodiscard]] std::size_t max_message_length_for(std::size_t piece_count) noexcept;

enum class ParseStatus {
    message,    // `message` holds the next message
    need_more,  // no complete message yet: feed() more bytes
    error,      // the stream is broken: `error` says why. Close the connection.
};

struct ParseResult {
    ParseStatus status = ParseStatus::need_more;
    Message message{};         // meaningful only when status == message
    std::string_view error{};  // a fixed text, set only when status == error
};

// Turns the byte stream of a peer connection into messages. TCP delivers bytes, not
// messages: one read can hold half a message, three messages, or a cut inside a
// length prefix. The parser keeps whatever has not been consumed yet.
//
// USAGE: after every feed(), call next() until it returns need_more (or error).
//
// LIFETIME: views inside a returned message (a block, a bitfield) point into the
// parser's own buffer. They stay valid until the NEXT call to feed() or next().
// Copy what you need to keep before then.
//
// SAFETY: a declared length is checked against the limit the moment the 4-byte
// prefix is complete, before any body byte is buffered. A violation is final: the
// parser reports the error again and ignores further input, because after a
// broken length the stream cannot be put back into step.
class MessageParser {
public:
    // `max_message_length` is the longest allowed value of a length prefix (the
    // id and payload, not the prefix itself). The comparison is inclusive.
    explicit MessageParser(std::size_t max_message_length);

    MessageParser(const MessageParser&) = delete;
    MessageParser& operator=(const MessageParser&) = delete;
    MessageParser(MessageParser&&) = delete;
    MessageParser& operator=(MessageParser&&) = delete;

    // Appends received bytes. Ignored once the parser has failed.
    // Invalidates the views of the message returned last.
    void feed(std::span<const std::uint8_t> bytes);

    // The next complete message, need_more, or error.
    // Invalidates the views of the message returned last.
    [[nodiscard]] ParseResult next();

    [[nodiscard]] bool failed() const noexcept { return failed_; }

    // Bytes received but not yet delivered as a message.
    [[nodiscard]] std::size_t buffered_bytes() const noexcept;

private:
    [[nodiscard]] ParseResult fail(std::string_view reason);
    void release_delivered() noexcept;
    void compact();

    std::size_t max_message_length_;
    std::vector<std::uint8_t> buffer_;
    std::size_t head_ = 0;     // where the next message starts in buffer_
    std::size_t pending_ = 0;  // bytes of the last delivered message, released at the next call
    bool failed_ = false;
    std::string_view error_{};
};

}  // namespace mt