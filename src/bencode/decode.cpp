#include "bencode/decode.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>

namespace mt::bencode {
namespace {

bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

class Decoder {
public:
    // `ranges` may be null. If it is not, the byte range of every top-level
    // dictionary value is recorded into it.
    Decoder(std::string_view input, std::map<std::string, ByteRange>* ranges)
        : input_(input), ranges_(ranges) {}

    Value decode_document() {
        Value result = decode_value(0);
        if (pos_ != input_.size()) {
            fail("unexpected data after the end of the value");
        }
        return result;
    }

private:
    // How many lists/dictionaries may be nested inside each other.
    static constexpr int max_depth = 100;

    [[noreturn]] void fail_at(const std::string& message, std::size_t offset) const {
        throw DecodeError(message, offset);
    }

    [[noreturn]] void fail(const std::string& message) const {
        fail_at(message, pos_);
    }

    char peek() const {
        if (pos_ >= input_.size()) {
            fail("unexpected end of input");
        }
        return input_[pos_];
    }

    // depth = number of lists/dictionaries we are currently inside.
    Value decode_value(int depth) {
        const char c = peek();
        if (c == 'i') {
            return Value{decode_integer()};
        }
        if (is_digit(c)) {
            return Value{decode_string()};
        }
        if (c == 'l') {
            return Value{decode_list(depth)};
        }
        if (c == 'd') {
            return Value{decode_dict(depth)};
        }
        fail("unexpected character");
    }

    Value::Integer decode_integer() {
        ++pos_;  // skip 'i'

        bool negative = false;
        if (peek() == '-') {
            negative = true;
            ++pos_;
        }

        // Largest allowed magnitude: 2^63 - 1 for positive, 2^63 for negative.
        constexpr auto int_max =
            static_cast<std::uint64_t>(std::numeric_limits<Value::Integer>::max());
        const std::uint64_t limit = negative ? int_max + 1 : int_max;

        const std::size_t digits_start = pos_;
        std::uint64_t magnitude = 0;
        while (peek() != 'e') {
            const char c = input_[pos_];
            if (!is_digit(c)) {
                fail("invalid character in integer");
            }
            const auto digit = static_cast<std::uint64_t>(c - '0');
            if (magnitude > (limit - digit) / 10) {
                fail("integer is out of range");
            }
            magnitude = magnitude * 10 + digit;
            ++pos_;
        }

        const std::size_t digit_count = pos_ - digits_start;
        if (digit_count == 0) {
            fail("integer has no digits");
        }
        if (digit_count > 1 && input_[digits_start] == '0') {
            fail_at("integer has a leading zero", digits_start);
        }
        if (negative && magnitude == 0) {
            fail_at("negative zero is not allowed", digits_start - 1);
        }

        ++pos_;  // skip 'e'

        if (negative) {
            // magnitude is in [1, 2^63]; subtract 1 first so nothing overflows.
            return -static_cast<Value::Integer>(magnitude - 1) - 1;
        }
        return static_cast<Value::Integer>(magnitude);
    }

    Value::String decode_string() {
        const std::size_t start = pos_;
        constexpr std::size_t size_max = std::numeric_limits<std::size_t>::max();

        std::size_t length = 0;
        while (peek() != ':') {
            const char c = input_[pos_];
            if (!is_digit(c)) {
                fail("invalid character in string length");
            }
            const auto digit = static_cast<std::size_t>(c - '0');
            if (length > (size_max - digit) / 10) {
                fail("string length is out of range");
            }
            length = length * 10 + digit;
            ++pos_;
        }

        const std::size_t digit_count = pos_ - start;
        if (digit_count == 0) {
            fail_at("missing string length", start);
        }
        if (digit_count > 1 && input_[start] == '0') {
            fail_at("string length has a leading zero", start);
        }

        ++pos_;  // skip ':'

        if (length > input_.size() - pos_) {
            fail("string is longer than the remaining input");
        }

        Value::String result(input_.substr(pos_, length));
        pos_ += length;
        return result;
    }

    Value::List decode_list(int depth) {
        if (depth >= max_depth) {
            fail("nesting is too deep");
        }
        ++pos_;  // skip 'l'

        Value::List items;
        while (peek() != 'e') {
            items.push_back(decode_value(depth + 1));
        }

        ++pos_;  // skip 'e'
        return items;
    }

    Value::Dict decode_dict(int depth) {
        if (depth >= max_depth) {
            fail("nesting is too deep");
        }
        ++pos_;  // skip 'd'

        Value::Dict entries;
        while (peek() != 'e') {
            if (!is_digit(input_[pos_])) {
                fail("dictionary key must be a string");
            }
            const std::size_t key_pos = pos_;
            Value::String key = decode_string();
            const std::size_t value_start = pos_;
            Value value = decode_value(depth + 1);
            const std::size_t value_end = pos_;

            const auto [entry, inserted] =
                entries.emplace(std::move(key), std::move(value));
            if (!inserted) {
                fail_at("duplicate dictionary key", key_pos);
            }

            // depth 0 is the outermost dictionary of the document.
            if (depth == 0 && ranges_ != nullptr) {
                ranges_->emplace(entry->first,
                                 ByteRange{value_start, value_end - value_start});
            }
        }

        ++pos_;  // skip 'e'
        return entries;
    }

    std::string_view input_;
    std::size_t pos_ = 0;
    std::map<std::string, ByteRange>* ranges_;  // null unless the caller wants ranges
};

}  // namespace

Value decode(std::string_view input) {
    Decoder decoder(input, nullptr);
    return decoder.decode_document();
}

DecodedDocument decode_with_ranges(std::string_view input) {
    DecodedDocument result;
    Decoder decoder(input, &result.top_level_ranges);
    result.value = decoder.decode_document();
    return result;
}

}  // namespace mt::bencode