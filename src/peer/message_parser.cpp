#include "peer/message_parser.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>

#include "peer/bitfield.hpp"
#include "torrent/piece_manager.hpp"
#include "util/bytes.hpp"

namespace mt {
namespace {

constexpr std::size_t prefix_size = 4;

// One constant for the block size: the limit below is derived from the same
// number that PieceManager uses for the blocks it expects.
static_assert(static_cast<std::int64_t>(max_piece_message_length) ==
              9 + PieceManager::block_size);

ParseResult error_result(std::string_view reason) {
    ParseResult result;
    result.status = ParseStatus::error;
    result.error = reason;
    return result;
}

}  // namespace

std::size_t max_message_length_for(std::size_t piece_count) noexcept {
    // The bitfield message is its id byte plus bitfield_length(piece_count) bytes.
    const std::size_t bitfield_message = 1 + bitfield_length(piece_count);  // id + the bits
    return std::max(max_piece_message_length, bitfield_message) + message_length_slack;
}

MessageParser::MessageParser(std::size_t max_message_length)
    : max_message_length_(max_message_length) {}

std::size_t MessageParser::buffered_bytes() const noexcept {
    return buffer_.size() - head_ - pending_;
}

void MessageParser::release_delivered() noexcept {
    head_ += pending_;
    pending_ = 0;
}

void MessageParser::compact() {
    if (head_ > 0) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(head_));
        head_ = 0;
    }
}

ParseResult MessageParser::fail(std::string_view reason) {
    failed_ = true;
    error_ = reason;
    std::vector<std::uint8_t>().swap(buffer_);  // give the memory back
    head_ = 0;
    pending_ = 0;
    return error_result(reason);
}

void MessageParser::feed(std::span<const std::uint8_t> bytes) {
    if (failed_) {
        return;
    }
    release_delivered();  // the views of the last message end here
    compact();
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
}

ParseResult MessageParser::next() {
    if (failed_) {
        return error_result(error_);
    }
    release_delivered();  // the views of the last message end here

    const std::size_t available = buffer_.size() - head_;
    if (available < prefix_size) {
        compact();
        return ParseResult{};  // need_more
    }

    const std::uint32_t length = read_be32(buffer_, head_);

    // Judged as soon as the prefix is complete: nothing of the body has been
    // buffered, and nothing is allocated for it.
    if (length > max_message_length_) {
        return fail("the peer announced a message longer than the limit");
    }

    if (length == 0) {
        pending_ = prefix_size;
        ParseResult result;
        result.status = ParseStatus::message;
        result.message = KeepAlive{};
        return result;
    }

    if (available - prefix_size < length) {
        compact();
        return ParseResult{};  // need_more
    }

    const std::span<const std::uint8_t> body(buffer_.data() + head_ + prefix_size, length);
    std::optional<Message> decoded = decode_message(body);
    if (!decoded) {
        return fail("a message has the wrong size for its type");
    }

    pending_ = prefix_size + length;  // released at the next call
    ParseResult result;
    result.status = ParseStatus::message;
    result.message = std::move(*decoded);
    return result;
}

}  // namespace mt