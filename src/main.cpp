#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>

#include "torrent/metainfo.hpp"
#include "tracker/announce.hpp"
#include "tracker/tracker.hpp"
#include "util/bytes.hpp"
#include "util/file.hpp"
#include "util/text.hpp"
#include "util/version.hpp"

namespace {

void print_summary(const mt::Metainfo& m) {
    std::cout << "name:         " << mt::printable(m.name) << '\n'
              << "layout:       " << (m.is_multi_file ? "multi-file" : "single-file") << '\n'
              << "tracker:      "
              << (m.announce.empty() ? std::string("(none)") : mt::printable(m.announce)) << '\n'
              << "infohash:     " << mt::to_hex(m.info_hash) << '\n'
              << "total size:   " << m.total_length << " bytes\n"
              << "piece length: " << m.piece_length << " bytes\n"
              << "pieces:       " << m.piece_count() << " (last one is "
              << m.piece_size(m.piece_count() - 1) << " bytes)\n"
              << "files:\n";

    for (const mt::FileEntry& file : m.files) {
        std::cout << "  offset " << file.offset << ", " << file.length
                  << " bytes: " << mt::printable(file.path.generic_string()) << '\n';
    }
}

std::string count_text(std::int64_t n) {
    return n < 0 ? std::string("unknown") : std::to_string(n);
}

void announce_to_tracker(const mt::Metainfo& m) {
    mt::AnnounceParams params;
    params.info_hash = m.info_hash;
    params.peer_id = mt::generate_peer_id();
    params.port = 6881;
    params.left = m.total_length;  // nothing downloaded yet
    params.event = mt::AnnounceEvent::started;

    mt::TrackerOptions options;
    options.udp.max_retransmissions = 2;  // a dead UDP tracker costs at most 15 + 30 + 60 = 105 s

    const mt::TrackerResponse reply = mt::announce(m.announce, params, options);

    std::cout << "\ntracker reply:\n"
              << "  interval:  " << reply.interval.count() << " s\n"
              << "  seeders:   " << count_text(reply.complete) << '\n'
              << "  leechers:  " << count_text(reply.incomplete) << '\n';
    if (!reply.warning.empty()) {
        std::cout << "  warning:   " << mt::printable(reply.warning) << '\n';
    }
    std::cout << "  peers:     " << reply.peers.size() << '\n';
    for (const mt::Peer& peer : reply.peers) {
        std::cout << "    " << peer.ip << ':' << peer.port << '\n';
    }
}

}  // namespace

int main(int argc, char** argv) {
    const bool announce_requested = argc == 3 && std::string_view(argv[2]) == "--announce";
    if (argc != 2 && !announce_requested) {
        std::cerr << "mytorrent " << mt::version() << "\n"
                  << "usage: " << (argc > 0 ? argv[0] : "mytorrent")
                  << " <file.torrent> [--announce]\n";
        return 2;
    }

    try {
        const std::string bytes = mt::read_file(argv[1]);
        const mt::Metainfo m = mt::parse_metainfo(bytes);
        print_summary(m);
        if (announce_requested) {
            announce_to_tracker(m);
        }
    } catch (const std::exception& e) {
        // Error texts can contain text from the network, so they are sanitised too.
        std::cerr << "error: " << mt::printable(e.what(), 500) << '\n';
        return 1;
    }
    return 0;
}