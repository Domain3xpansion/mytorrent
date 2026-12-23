#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "util/fd.hpp"

namespace support {

// One end of a blocking TCP connection, for scripts that run on a helper thread.
// Scripts must not use Catch2 assertions: they only record what they saw.
class PeerSocket {
public:
    explicit PeerSocket(mt::FileDescriptor fd) : fd_(std::move(fd)) {
        const int one = 1;
        // Send small writes at once, instead of waiting to merge them.
        static_cast<void>(::setsockopt(fd_.get(), IPPROTO_TCP, TCP_NODELAY, &one,
                                       static_cast<socklen_t>(sizeof(one))));
    }

    // Blocks until everything is sent. Gives up quietly if the other side went away.
    void send(std::span<const std::uint8_t> bytes) {
        std::size_t sent = 0;
        while (sent < bytes.size()) {
            const ssize_t n =
                ::send(fd_.get(), bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) {
                return;
            }
            sent += static_cast<std::size_t>(n);
        }
    }

    // Sends `piece` bytes at a time with a pause after each piece.
    void send_in_pieces(std::span<const std::uint8_t> bytes, std::size_t piece,
                        std::chrono::milliseconds pause) {
        for (std::size_t pos = 0; pos < bytes.size(); pos += piece) {
            send(bytes.subspan(pos, std::min(piece, bytes.size() - pos)));
            std::this_thread::sleep_for(pause);
        }
    }

    // Reads until `count` bytes arrived, the other side closed, or the time ran out.
    // Returns what it got, which is fewer than `count` bytes if it stopped early.
    std::vector<std::uint8_t> receive_exactly(std::size_t count, std::chrono::milliseconds timeout) {
        std::vector<std::uint8_t> out;
        const Clock::time_point deadline = Clock::now() + timeout;

        while (out.size() < count) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) {
                break;
            }
            pollfd entry{};
            entry.fd = fd_.get();
            entry.events = POLLIN;
            const int ready = ::poll(&entry, 1, static_cast<int>(remaining.count()));
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (ready <= 0) {
                break;
            }

            std::uint8_t buffer[4096];
            const std::size_t want = std::min(sizeof(buffer), count - out.size());
            const ssize_t n = ::recv(fd_.get(), buffer, want, 0);
            if (n <= 0) {
                break;  // closed, or an error such as a reset
            }
            out.insert(out.end(), buffer, buffer + n);
        }
        return out;
    }

    // Waits until the other side closes the connection (true) or the time runs out
    // (false). Anything the other side sends meanwhile is read and thrown away.
    bool wait_for_close(std::chrono::milliseconds timeout) {
        const Clock::time_point deadline = Clock::now() + timeout;

        for (;;) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) {
                return false;
            }
            pollfd entry{};
            entry.fd = fd_.get();
            entry.events = POLLIN;
            const int ready = ::poll(&entry, 1, static_cast<int>(remaining.count()));
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return true;
            }
            if (ready == 0) {
                return false;
            }

            std::uint8_t buffer[512];
            const ssize_t n = ::recv(fd_.get(), buffer, sizeof(buffer), 0);
            if (n <= 0) {
                return true;  // end of stream, or a reset
            }
        }
    }

private:
    using Clock = std::chrono::steady_clock;

    mt::FileDescriptor fd_;
};

// Listens on 127.0.0.1, accepts ONE connection and runs `script` on a helper thread
// with it. When the script returns, the connection is closed.
class FakePeer {
public:
    using Script = std::function<void(PeerSocket&)>;

    explicit FakePeer(Script script)
        : script_(std::move(script)), listener_(open_listener(port_)) {
        thread_ = std::thread([this] { serve(); });
    }

    ~FakePeer() {
        stop_.store(true);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    FakePeer(const FakePeer&) = delete;
    FakePeer& operator=(const FakePeer&) = delete;

    std::uint16_t port() const noexcept { return port_; }

    // Waits until the script has finished. Call it before reading anything the
    // script wrote, so that the two threads are not touching it at once.
    void finish() {
        if (thread_.joinable()) {
            thread_.join();
        }
    }

private:
    static mt::FileDescriptor open_listener(std::uint16_t& port) {
        mt::FileDescriptor fd(::socket(AF_INET, SOCK_STREAM, 0));
        if (!fd.valid()) {
            throw std::runtime_error("socket() failed");
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;  // port 0: let the operating system pick a free one

        if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&address),
                   static_cast<socklen_t>(sizeof(address))) != 0 ||
            ::listen(fd.get(), 4) != 0) {
            throw std::runtime_error("cannot listen on 127.0.0.1");
        }

        socklen_t length = static_cast<socklen_t>(sizeof(address));
        if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            throw std::runtime_error("getsockname() failed");
        }
        port = ntohs(address.sin_port);
        return fd;
    }

    void serve() {
        while (!stop_.load()) {
            pollfd entry{};
            entry.fd = listener_.get();
            entry.events = POLLIN;
            if (::poll(&entry, 1, 20) <= 0) {
                continue;  // nobody yet: look at stop_ again
            }
            const int client = ::accept(listener_.get(), nullptr, nullptr);
            if (client < 0) {
                continue;
            }
            PeerSocket link{mt::FileDescriptor(client)};
            try {
                script_(link);
            } catch (...) {
                // A script is test code: if it throws, the test's own assertions will fail
                // on what it did not do, instead of the whole program aborting.
            }
            return;  // one connection per fake peer
        }
    }

    Script script_;
    std::uint16_t port_ = 0;  // declared before listener_: open_listener() fills it in
    mt::FileDescriptor listener_;
    std::atomic<bool> stop_{false};
    std::thread thread_;  // last: it starts only when everything above exists
};

// The other direction: connects to 127.0.0.1:port, sends `to_send` (if any), then
// reads until `expect` bytes arrived, the other side closed, or the time ran out.
inline std::vector<std::uint8_t> connect_and_talk(std::uint16_t port,
                                                  std::span<const std::uint8_t> to_send,
                                                  std::size_t expect,
                                                  std::chrono::milliseconds timeout) {
    mt::FileDescriptor fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (!fd.valid()) {
        return {};
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&address),
                  static_cast<socklen_t>(sizeof(address))) != 0) {
        return {};
    }

    PeerSocket link{std::move(fd)};
    link.send(to_send);
    return link.receive_exactly(expect, timeout);
}

}  // namespace support