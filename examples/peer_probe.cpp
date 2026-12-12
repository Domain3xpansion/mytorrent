// Talks to one real BitTorrent peer: handshake, bitfield, interested, unchoke, and then
// downloads piece 0 and checks its SHA-1 against the torrent file.
// usage: peer_probe <file.torrent> <ipv4-address:port>

#include <asio/io_context.hpp>
#include <asio/ip/address_v4.hpp>
#include <asio/ip/tcp.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>
#include <vector>

#include "peer/peer_connection.hpp"
#include "torrent/metainfo.hpp"
#include "tracker/announce.hpp"
#include "util/bytes.hpp"
#include "util/file.hpp"
#include "util/sha1.hpp"
#include "util/text.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::uint32_t block_length = 16384;

const Clock::time_point program_start = Clock::now();

void say(const std::string& text) {
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - program_start);
    std::cout << '[' << elapsed.count() << " ms] " << text << '\n';
}

// "127.0.0.1:51413" -> an endpoint. Only dotted-quad IPv4 addresses.
bool parse_endpoint(std::string_view text, asio::ip::tcp::endpoint& out) {
    const std::size_t colon = text.rfind(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    const std::string host(text.substr(0, colon));
    const std::string_view port_text = text.substr(colon + 1);

    unsigned port = 0;
    const char* const first = port_text.data();
    const char* const last = first + port_text.size();
    const auto result = std::from_chars(first, last, port);
    if (result.ec != std::errc{} || result.ptr != last || port == 0 || port > 65535) {
        return false;
    }

    asio::error_code error;
    const asio::ip::address_v4 address = asio::ip::make_address_v4(host, error);
    if (error) {
        return false;
    }
    out = asio::ip::tcp::endpoint(address, static_cast<std::uint16_t>(port));
    return true;
}

std::string describe(const mt::Message& message) {
    return std::visit(
        [](const auto& m) -> std::string {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, mt::KeepAlive>) {
                return "keep-alive";
            } else if constexpr (std::is_same_v<T, mt::Choke>) {
                return "choke";
            } else if constexpr (std::is_same_v<T, mt::Unchoke>) {
                return "unchoke";
            } else if constexpr (std::is_same_v<T, mt::Interested>) {
                return "interested";
            } else if constexpr (std::is_same_v<T, mt::NotInterested>) {
                return "not interested";
            } else if constexpr (std::is_same_v<T, mt::Have>) {
                return "have " + std::to_string(m.piece);
            } else if constexpr (std::is_same_v<T, mt::BitfieldMessage>) {
                return "bitfield " + mt::to_hex(m.bits);
            } else if constexpr (std::is_same_v<T, mt::Request>) {
                return "request piece " + std::to_string(m.piece) + " begin " +
                       std::to_string(m.begin) + " length " + std::to_string(m.length);
            } else if constexpr (std::is_same_v<T, mt::Cancel>) {
                return "cancel piece " + std::to_string(m.piece) + " begin " +
                       std::to_string(m.begin) + " length " + std::to_string(m.length);
            } else if constexpr (std::is_same_v<T, mt::PieceMessage>) {
                return "piece " + std::to_string(m.piece) + " begin " + std::to_string(m.begin) +
                       " (" + std::to_string(m.block.size()) + " bytes)";
            } else if constexpr (std::is_same_v<T, mt::PortMessage>) {
                return "port " + std::to_string(m.port);
            } else {
                return "unknown message id " + std::to_string(static_cast<int>(m.id)) + " (" +
                       std::to_string(m.payload_size) + " payload bytes)";
            }
        },
        message);
}

// Piece 0, assembled block by block.
struct PieceDownload {
    explicit PieceDownload(std::size_t size)
        : data(size),
          received((size + block_length - 1) / block_length, false),
          missing(received.size()) {}

    std::vector<std::uint8_t> data;
    std::vector<bool> received;  // one flag per block
    std::size_t missing;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: " << (argc > 0 ? argv[0] : "peer_probe")
                  << " <file.torrent> <ipv4-address:port>\n";
        return 2;
    }

    try {
        const std::string torrent_bytes = mt::read_file(argv[1]);
        const mt::Metainfo meta = mt::parse_metainfo(torrent_bytes);

        asio::ip::tcp::endpoint endpoint;
        if (!parse_endpoint(argv[2], endpoint)) {
            std::cerr << "error: the address must look like 127.0.0.1:51413\n";
            return 2;
        }

        say("torrent " + mt::printable(meta.name) + ", infohash " + mt::to_hex(meta.info_hash) +
            ", " + std::to_string(meta.piece_count()) + " pieces");

        // Declaration order matters: the objects the callbacks use must outlive the
        // connection, which holds the callbacks, and the io_context must outlive both.
        asio::io_context io;
        PieceDownload download(static_cast<std::size_t>(meta.piece_size(0)));
        bool verified = false;
        std::shared_ptr<mt::PeerConnection> connection;

        const auto request_missing = [&] {
            for (std::size_t i = 0; i < download.received.size(); ++i) {
                if (download.received[i]) {
                    continue;
                }
                const std::size_t begin = i * block_length;
                const std::size_t length =
                    std::min<std::size_t>(block_length, download.data.size() - begin);
                if (!connection->send_request(0, static_cast<std::uint32_t>(begin),
                                              static_cast<std::uint32_t>(length))) {
                    say("a request was refused locally");
                    return;
                }
            }
            say("sent: requests for the missing blocks of piece 0");
        };

        const auto take_block = [&](const mt::PieceMessage& block_message) {
            if (block_message.piece != 0 || block_message.begin % block_length != 0 ||
                block_message.begin >= download.data.size()) {
                say("  (a block we did not ask for: ignored)");
                return;
            }
            const std::size_t index = block_message.begin / block_length;
            const std::size_t expected =
                std::min<std::size_t>(block_length, download.data.size() - block_message.begin);
            if (block_message.block.size() != expected || download.received[index]) {
                say("  (a block of the wrong size, or one we already have: ignored)");
                return;
            }

            std::copy(block_message.block.begin(), block_message.block.end(),
                      download.data.begin() + static_cast<std::ptrdiff_t>(block_message.begin));
            download.received[index] = true;
            --download.missing;
            if (download.missing != 0) {
                return;
            }

            const mt::Sha1Hash hash = mt::sha1(std::span<const std::uint8_t>(download.data));
            verified = (hash == meta.piece_hashes[0]);
            say("piece 0 is complete. SHA-1 " + mt::to_hex(hash) +
                (verified ? " matches the torrent's hash: VERIFIED"
                          : " does NOT match the torrent's hash: MISMATCH"));
            connection->close(verified ? "piece 0 verified" : "piece 0 failed verification");
        };

        mt::PeerCallbacks callbacks;
        callbacks.on_handshake = [&](const mt::Handshake& peer) {
            say("handshake OK. peer id " + mt::printable(peer.peer_id) + ", reserved bits " +
                mt::to_hex(peer.reserved));
            connection->send_interested();
            say("sent: interested");
        };
        callbacks.on_message = [&](const mt::Message& message) {
            say("received: " + describe(message));

            if (std::holds_alternative<mt::BitfieldMessage>(message)) {
                say("  the peer has " + std::to_string(connection->state().peer_piece_count()) +
                    " of " + std::to_string(meta.piece_count()) + " pieces");
            }
            if (std::holds_alternative<mt::Unchoke>(message)) {
                if (!connection->state().peer_has(0)) {
                    connection->close("the peer does not have piece 0");
                    return;
                }
                request_missing();  // after a choke, this asks again for what is still missing
            }
            if (const auto* block_message = std::get_if<mt::PieceMessage>(&message)) {
                take_block(*block_message);
            }
        };
        callbacks.on_closed = [&](std::string_view reason) {
            say("connection closed: " + mt::printable(reason));
        };

        mt::PeerConnectionConfig config;
        config.info_hash = meta.info_hash;
        config.our_peer_id = mt::generate_peer_id();
        config.piece_count = meta.piece_count();
        config.timeouts.connect = 5s;
        config.timeouts.handshake = 5s;
        config.timeouts.idle = 20s;

        connection = mt::PeerConnection::create(io, config, std::move(callbacks));
        say("connecting to " + std::string(argv[2]));
        connection->connect(endpoint);

        static_cast<void>(io.run_for(30s));
        connection->close("the probe is finished");  // does nothing if it is closed already

        say(verified ? "RESULT: piece 0 came from a real peer and its SHA-1 matches"
                     : "RESULT: piece 0 was not verified");
        return verified ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "error: " << mt::printable(e.what(), 500) << '\n';
        return 1;
    }
}