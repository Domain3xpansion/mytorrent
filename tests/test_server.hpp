#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace support {

// Accepts ONE connection on 127.0.0.1, reads the request head, waits for
// `delay`, sends `reply` (raw bytes, exactly as given) and closes.
class OneShotServer {
public:
    explicit OneShotServer(std::string reply,
                           std::chrono::milliseconds delay = std::chrono::milliseconds(0))
        : reply_(std::move(reply)), delay_(delay) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            throw std::runtime_error("socket() failed");
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;  // port 0: let the operating system pick a free one

        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address),
                   static_cast<socklen_t>(sizeof(address))) != 0 ||
            ::listen(listen_fd_, 1) != 0) {
            ::close(listen_fd_);
            throw std::runtime_error("cannot listen on 127.0.0.1");
        }

        socklen_t length = static_cast<socklen_t>(sizeof(address));
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            ::close(listen_fd_);
            throw std::runtime_error("getsockname() failed");
        }
        port_ = ntohs(address.sin_port);

        thread_ = std::thread([this] { serve(); });
    }

    ~OneShotServer() {
        // If nobody ever connected, this wakes the thread out of accept().
        ::shutdown(listen_fd_, SHUT_RDWR);
        if (thread_.joinable()) {
            thread_.join();
        }
        ::close(listen_fd_);
    }

    OneShotServer(const OneShotServer&) = delete;
    OneShotServer& operator=(const OneShotServer&) = delete;

    std::uint16_t port() const noexcept { return port_; }

    // The request head the client sent. Call it only after a client has
    // connected and its request has finished.
    std::string request() {
        if (thread_.joinable()) {
            thread_.join();
        }
        return request_;
    }

private:
    void serve() {
        const int client = ::accept(listen_fd_, nullptr, nullptr);
        if (client < 0) {
            return;  // the listening socket was shut down: nobody connected
        }

        // Read until the blank line that ends the request head.
        std::string head;
        char buffer[1024];
        while (head.find("\r\n\r\n") == std::string::npos && head.size() < 16384) {
            const ssize_t n = ::recv(client, buffer, sizeof(buffer), 0);
            if (n <= 0) {
                break;
            }
            head.append(buffer, static_cast<std::size_t>(n));
        }
        request_ = head;

        if (delay_ > std::chrono::milliseconds(0)) {
            std::this_thread::sleep_for(delay_);
        }

        std::size_t sent = 0;
        while (sent < reply_.size()) {
            const ssize_t n =
                ::send(client, reply_.data() + sent, reply_.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) {
                break;  // the client went away; that is fine for a test server
            }
            sent += static_cast<std::size_t>(n);
        }
        ::shutdown(client, SHUT_WR);
        ::close(client);
    }

    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::string reply_;
    std::chrono::milliseconds delay_;
    std::string request_;
    std::thread thread_;  // declared last: it starts only after everything above exists
};

}  // namespace support