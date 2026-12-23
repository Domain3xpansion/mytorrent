#include "tracker/announce.hpp"

#include <cstddef>
#include <random>
#include <stdexcept>
#include <tuple>

#include "util/bytes.hpp"

namespace mt {

PeerId generate_peer_id() {
    constexpr std::string_view prefix = "-MT0001-";
    constexpr std::string_view alphabet =
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

    std::random_device entropy;
    std::uniform_int_distribution<std::size_t> pick(0, alphabet.size() - 1);

    PeerId id{};
    static_assert(prefix.size() < std::tuple_size_v<PeerId>);
    for (std::size_t i = 0; i < id.size(); ++i) {
        const char c = i < prefix.size() ? prefix[i] : alphabet[pick(entropy)];
        id[i] = static_cast<std::uint8_t>(c);
    }
    return id;
}

std::string build_announce_url(std::string_view announce, const AnnounceParams& params) {
    if (announce.empty()) {
        throw std::invalid_argument("announce URL is empty");
    }
    if (params.uploaded < 0 || params.downloaded < 0 || params.left < 0) {
        throw std::invalid_argument("announce counters must not be negative");
    }

    std::string url(announce);

    // Exactly one '?' per URL: it starts the query string.
    if (announce.find('?') == std::string_view::npos) {
        url += '?';
    } else if (announce.back() != '?' && announce.back() != '&') {
        url += '&';
    }

    url += "info_hash=" + url_encode(params.info_hash);
    url += "&peer_id=" + url_encode(params.peer_id);
    url += "&port=" + std::to_string(params.port);
    url += "&uploaded=" + std::to_string(params.uploaded);
    url += "&downloaded=" + std::to_string(params.downloaded);
    url += "&left=" + std::to_string(params.left);
    url += "&compact=1";

    switch (params.event) {
        case AnnounceEvent::none:
            break;
        case AnnounceEvent::started:
            url += "&event=started";
            break;
        case AnnounceEvent::completed:
            url += "&event=completed";
            break;
        case AnnounceEvent::stopped:
            url += "&event=stopped";
            break;
    }
    return url;
}

}  // namespace mt