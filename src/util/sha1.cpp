#include "util/sha1.hpp"

#include <openssl/evp.h>

#include <stdexcept>

namespace mt {

Sha1Hash sha1(std::span<const std::uint8_t> data) {
    Sha1Hash digest{};
    unsigned int length = 0;

    const int ok = EVP_Digest(data.data(), data.size(), digest.data(), &length,
                              EVP_sha1(), nullptr);
    if (ok != 1 || length != digest.size()) {
        throw std::runtime_error("SHA-1 computation failed");
    }
    return digest;
}

Sha1Hash sha1(std::string_view data) {
    // uint8_t is an alias for unsigned char, and reading any object's bytes
    // through unsigned char is explicitly allowed by the language.
    const auto* first = reinterpret_cast<const std::uint8_t*>(data.data());
    return sha1(std::span<const std::uint8_t>(first, data.size()));
}

}  // namespace mt