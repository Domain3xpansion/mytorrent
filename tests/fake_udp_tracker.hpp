#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "util/fd.hpp"

namespace support {

struct UdpRequest {
    std::size_t index = 0;  // 0 for the first datagram received, 1 for the second, ...
    std::vector<std::uint8_t> bytes;
};

struct UdpReply {
    std::vector<std::uint8_t> bytes;
    bool from_other_port = false;  // send it from a second socket: a forged source
};

// Called on the server's thread for every datagram. It must not throw.
using UdpHandler = std::function<std::vector<UdpReply>(const UdpRequest&)>;

class FakeUdpTracker {
public:
    explicit FakeUdpTracker(UdpHandler handler)
        : handler_(std::move(handler)),
          main_socket_(bind_loopback(port_)),
          other_socket_(bind_loopback(other_port_)) {
        thread_ = std::thread([this] { serve(); });
    }

    ~FakeUdpTracker() {
        stop_.store(true);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    FakeUdpTracker(const FakeUdpTracker&) = delete;
    FakeUdpTracker& operator=(const FakeUdpTracker&) = delete;

    std::uint16_t port() const noexcept { return port_; }
    std::uint16_t other_port() const noexcept { return other_port_; }

    // Every datagram received so far, in order.
    std::vector<std::vector<std::uint8_t>> requests() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

private:
    // A UDP socket on 127.0.0.1 with a free port chosen by the operating system.
    static mt::FileDescriptor bind_loopback(std::uint16_t& port) {
        mt::FileDescriptor fd(::socket(AF_INET, SOCK_DGRAM, 0));
        if (!fd.valid()) {
            throw std::runtime_error("socket() failed");
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;  // port 0: let the operating system pick a free one

        if (::bind(fd.get(), reinterpret_cast<sockaddr*>(&address),
                   static_cast<socklen_t>(sizeof(address))) != 0) {
            throw std::runtime_error("cannot bind a UDP socket on 127.0.0.1");
        }

        socklen_t length = static_cast<socklen_t>(sizeof(address));
        if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            throw std::runtime_error("getsockname() failed");
        }
        port = ntohs(address.sin_port);
        return fd;
    }

    void serve() {
        std::vector<std::uint8_t> buffer(65536);
        std::size_t index = 0;

        while (!stop_.load()) {
            pollfd entry{};
            entry.fd = main_socket_.get();
            entry.events = POLLIN;
            if (::poll(&entry, 1, 20) <= 0) {
                continue;  // timeout (or a signal): look at stop_ again
            }

            sockaddr_in from{};
            socklen_t from_length = static_cast<socklen_t>(sizeof(from));
            const ssize_t received =
                ::recvfrom(main_socket_.get(), buffer.data(), buffer.size(), 0,
                           reinterpret_cast<sockaddr*>(&from), &from_length);
            if (received < 0) {
                continue;
            }

            UdpRequest request;
            request.index = index++;
            request.bytes.assign(buffer.begin(), buffer.begin() + received);

            {
                const std::lock_guard<std::mutex> lock(mutex_);
                requests_.push_back(request.bytes);  // recorded BEFORE any reply goes out
            }

            for (const UdpReply& reply : handler_(request)) {
                const int fd = reply.from_other_port ? other_socket_.get() : main_socket_.get();
                static_cast<void>(::sendto(fd, reply.bytes.data(), reply.bytes.size(), 0,
                                           reinterpret_cast<const sockaddr*>(&from), from_length));
            }
        }
    }

    // Members are initialised in this order: the ports must exist before the
    // sockets that fill them in, and the thread starts last.
    UdpHandler handler_;
    std::uint16_t port_ = 0;
    std::uint16_t other_port_ = 0;
    mt::FileDescriptor main_socket_;
    mt::FileDescriptor other_socket_;
    mutable std::mutex mutex_;
    std::vector<std::vector<std::uint8_t>> requests_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace support