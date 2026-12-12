#include "tracker/udp_tracker.hpp"

#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "tracker/udp_packets.hpp"
#include "tracker/udp_url.hpp"
#include "util/fd.hpp"

namespace mt {
namespace {

using Clock = std::chrono::steady_clock;  // a clock that never jumps backwards

constexpr int max_retransmissions_limit = 16;  // 15 s * 2^16 is already about 11 days
constexpr std::size_t datagram_buffer_size = 65536;

struct AddrInfoDeleter {
    void operator()(addrinfo* list) const noexcept { ::freeaddrinfo(list); }
};

// Resolves the tracker's name and returns a UDP socket "connected" to it.
// For UDP, connect() sends nothing: it tells the kernel to discard every
// datagram that does not come from exactly this address and port.
FileDescriptor open_connected_socket(const UdpTrackerAddress& target) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    addrinfo* raw = nullptr;
    const int code = ::getaddrinfo(target.host.c_str(), std::to_string(target.port).c_str(),
                                   &hints, &raw);
    if (code != 0) {
        throw TrackerError(std::string("cannot resolve the tracker's address: ") +
                           ::gai_strerror(code));
    }
    const std::unique_ptr<addrinfo, AddrInfoDeleter> list(raw);

    for (const addrinfo* entry = list.get(); entry != nullptr; entry = entry->ai_next) {
        FileDescriptor fd(::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol));
        if (!fd.valid()) {
            continue;
        }
        if (::connect(fd.get(), entry->ai_addr, entry->ai_addrlen) == 0) {
            return fd;
        }
    }
    throw TrackerError("cannot open a UDP socket to the tracker");
}

void send_packet(int fd, std::span<const std::uint8_t> packet) {
    if (::send(fd, packet.data(), packet.size(), MSG_NOSIGNAL) < 0) {
        const int error = errno;
        if (error == ECONNREFUSED) {
            throw TrackerError("nothing is listening at the tracker's address");
        }
        throw TrackerError(std::string("sending to the tracker failed: ") + std::strerror(error));
    }
}

// Waits until `deadline` for one datagram and returns its size in `buffer`,
// or std::nullopt if the time ran out first.
std::optional<std::size_t> receive_until(int fd, Clock::time_point deadline,
                                         std::vector<std::uint8_t>& buffer) {
    for (;;) {
        const Clock::time_point now = Clock::now();
        if (now >= deadline) {
            return std::nullopt;
        }

        // poll() takes whole milliseconds. Round up so we never wake just before
        // the deadline and spin.
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const std::int64_t wait =
            std::min<std::int64_t>(remaining.count() + 1, std::numeric_limits<int>::max());

        pollfd entry{};
        entry.fd = fd;
        entry.events = POLLIN;
        const int ready = ::poll(&entry, 1, static_cast<int>(wait));
        if (ready < 0) {
            const int error = errno;
            if (error == EINTR) {
                continue;
            }
            throw TrackerError(std::string("waiting for the tracker failed: ") +
                               std::strerror(error));
        }
        if (ready == 0) {
            continue;  // timed out: the loop re-checks the deadline
        }

        const ssize_t received = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (received < 0) {
            const int error = errno;
            if (error == EINTR || error == EAGAIN || error == EWOULDBLOCK) {
                continue;
            }
            if (error == ECONNREFUSED) {
                // The kernel got an ICMP "port unreachable" for an earlier packet.
                throw TrackerError("nothing is listening at the tracker's address");
            }
            throw TrackerError(std::string("receiving from the tracker failed: ") +
                               std::strerror(error));
        }
        return static_cast<std::size_t>(received);
    }
}

// Sends `packet`, then keeps reading datagrams until `decode` accepts one or
// the deadline passes. `decode` gets the datagram and returns an optional:
// std::nullopt means "not a reply to our request: ignore it", and it throws
// TrackerError for an error packet. A datagram that is ignored does NOT reset
// the deadline.
template <typename Decode>
auto send_and_wait(int fd, std::span<const std::uint8_t> packet, Clock::time_point deadline,
                   std::vector<std::uint8_t>& buffer, Decode&& decode)
    -> std::invoke_result_t<Decode&, std::span<const std::uint8_t>> {
    send_packet(fd, packet);
    for (;;) {
        const std::optional<std::size_t> size = receive_until(fd, deadline, buffer);
        if (!size) {
            return std::nullopt;
        }
        auto result = decode(std::span<const std::uint8_t>(buffer.data(), *size));
        if (result) {
            return result;
        }
    }
}

}  // namespace

TrackerResponse udp_announce(std::string_view announce_url, const AnnounceParams& params,
                             const UdpTimings& timings) {
    // Programming errors first, before any network work.
    if (params.uploaded < 0 || params.downloaded < 0 || params.left < 0) {
        throw std::invalid_argument("announce counters must not be negative");
    }
    if (timings.initial_timeout <= std::chrono::milliseconds(0) ||
        timings.initial_timeout > std::chrono::hours(1) ||
        timings.connection_lifetime <= std::chrono::milliseconds(0) ||
        timings.max_retransmissions < 0 ||
        timings.max_retransmissions > max_retransmissions_limit) {
        throw std::invalid_argument("invalid UDP tracker timings");
    }

    const UdpTrackerAddress target = parse_udp_url(announce_url);
    const FileDescriptor udp_socket = open_connected_socket(target);

    std::random_device entropy;
    const auto random32 = [&entropy]() { return static_cast<std::uint32_t>(entropy()); };
    const std::uint32_t key = random32();
    std::vector<std::uint8_t> buffer(datagram_buffer_size);

    std::optional<std::uint64_t> connection_id;
    Clock::time_point connection_requested_at{};

    for (int attempt = 0; attempt <= timings.max_retransmissions; ++attempt) {
        // Attempt n waits initial_timeout * 2^n for both packets together.
        const Clock::time_point deadline =
            Clock::now() + timings.initial_timeout * (std::int64_t{1} << attempt);

        // A connection id is a ticket that expires. Measure its age from the
        // moment we ASKED for it, which is the safe (earlier) side.
        if (connection_id && Clock::now() - connection_requested_at >= timings.connection_lifetime) {
            connection_id.reset();
        }

        if (!connection_id) {
            const std::uint32_t connect_transaction = random32();
            const std::vector<std::uint8_t> connect_request =
                encode_udp_connect_request(connect_transaction);
            const Clock::time_point requested_at = Clock::now();

            const std::optional<std::uint64_t> granted =
                send_and_wait(udp_socket.get(), connect_request, deadline, buffer,
                              [connect_transaction](std::span<const std::uint8_t> packet) {
                                  return decode_udp_connect_response(packet, connect_transaction);
                              });
            if (!granted) {
                continue;  // no answer in time: next attempt, with a longer wait
            }
            connection_id = granted;
            connection_requested_at = requested_at;
        }

        // A fresh transaction id for every announce packet, retransmissions included:
        // a late reply to an older packet is then recognisably old.
        const std::uint32_t announce_transaction = random32();
        const std::vector<std::uint8_t> announce_request =
            encode_udp_announce_request(*connection_id, announce_transaction, params, key);

        std::optional<TrackerResponse> response =
            send_and_wait(udp_socket.get(), announce_request, deadline, buffer,
                          [announce_transaction](std::span<const std::uint8_t> packet) {
                              return decode_udp_announce_response(packet, announce_transaction);
                          });
        if (response) {
            return std::move(*response);
        }
    }

    throw TrackerError("the tracker did not answer");
}

}  // namespace mt