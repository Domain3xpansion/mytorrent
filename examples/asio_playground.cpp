// A small program to watch the Asio event loop at work.
// usage: asio_playground queue | timers | echo | deadline-fast | deadline-slow

#include <asio.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <utility>

namespace {

using asio::ip::tcp;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

const Clock::time_point program_start = Clock::now();

// Prints a line with the milliseconds since the program started, so the output
// shows WHEN each handler ran.
void say(const std::string& text) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - program_start);
    std::cout << '[' << elapsed.count() << " ms] " << text << '\n';
}

// ---------------------------------------------------------------- demo 1: queue

void demo_queue() {
    asio::io_context io;

    say("posting three handlers");
    for (int i = 1; i <= 3; ++i) {
        if (i == 2) {
            asio::post(io, [&io] {
                say("handler 2 runs and posts handler 2b");
                asio::post(io, [] {
                    say("handler 2b runs (it went to the BACK of the queue)");
                });
            });
        } else {
            asio::post(io, [i] { say("handler " + std::to_string(i) + " runs"); });
        }
    }
    say("nothing has run yet: handlers run only inside run()");

    say("calling run()");
    io.run();
    say("run() returned: no work left");
}

// --------------------------------------------------------------- demo 2: timers

void demo_timers() {
    asio::io_context io;
    asio::steady_timer slow(io, 300ms);
    asio::steady_timer fast(io, 100ms);
    asio::steady_timer cancelled(io, 200ms);

    slow.async_wait([](const asio::error_code& ec) {
        say(std::string("300 ms timer: ") + (ec ? ec.message() : "expired"));
    });
    cancelled.async_wait([](const asio::error_code& ec) {
        say(std::string("200 ms timer: ") + (ec ? ec.message() : "expired"));
    });
    fast.async_wait([&cancelled](const asio::error_code& ec) {
        say(std::string("100 ms timer: ") + (ec ? ec.message() : "expired") +
            "; cancelling the 200 ms timer");
        cancelled.cancel();  // its handler still runs, with operation_aborted
    });

    say("three timers started, calling run()");
    io.run();
    say("run() returned: no work left");
}

// ------------------------------------------------------------------ demo 3: echo

// The server side of one connection. It reads what arrives and writes it back.
// Every pending operation holds a shared_ptr to the session (`self`), so the
// session stays alive exactly as long as something is still waiting on it.
class EchoSession : public std::enable_shared_from_this<EchoSession> {
public:
    explicit EchoSession(tcp::socket socket) : socket_(std::move(socket)) {}

    void start() { read(); }

private:
    void read() {
        auto self = shared_from_this();
        socket_.async_read_some(
            asio::buffer(buffer_), [this, self](const asio::error_code& ec, std::size_t n) {
                if (ec) {
                    say("server: reading ended: " + ec.message());
                    return;  // `self` is released here, and the session is destroyed
                }
                say("server: received " + std::to_string(n) + " bytes, echoing them back");
                write(n);
            });
    }

    void write(std::size_t n) {
        auto self = shared_from_this();
        asio::async_write(socket_, asio::buffer(buffer_, n),
                          [this, self](const asio::error_code& ec, std::size_t) {
                              if (ec) {
                                  say("server: writing failed: " + ec.message());
                                  return;
                              }
                              read();  // wait for more
                          });
    }

    tcp::socket socket_;
    std::array<char, 1024> buffer_{};
};

struct EchoClient {
    explicit EchoClient(asio::io_context& io) : socket(io) {}

    tcp::socket socket;
    std::string outgoing = "hello from the client";
    std::array<char, 1024> incoming{};
};

void demo_echo() {
    asio::io_context io;
    tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();
    say("server: listening on 127.0.0.1:" + std::to_string(port));

    acceptor.async_accept([](const asio::error_code& ec, tcp::socket socket) {
        if (ec) {
            say("server: accept failed: " + ec.message());
            return;
        }
        asio::error_code ignored;
        const tcp::endpoint peer = socket.remote_endpoint(ignored);
        say("server: accepted a connection from port " + std::to_string(peer.port()));
        std::make_shared<EchoSession>(std::move(socket))->start();
    });

    // The client, written as a chain of handlers: connect, then write, then read.
    // Each step starts the next one from inside its handler.
    auto client = std::make_shared<EchoClient>(io);
    say("client: connecting");
    client->socket.async_connect(
        tcp::endpoint(asio::ip::address_v4::loopback(), port),
        [client](const asio::error_code& ec_connect) {
            if (ec_connect) {
                say("client: connect failed: " + ec_connect.message());
                return;
            }
            say("client: connected, sending a message");
            asio::async_write(
                client->socket, asio::buffer(client->outgoing),
                [client](const asio::error_code& ec_write, std::size_t sent) {
                    if (ec_write) {
                        say("client: write failed: " + ec_write.message());
                        return;
                    }
                    say("client: sent " + std::to_string(sent) + " bytes, waiting for the echo");
                    asio::async_read(
                        client->socket,
                        asio::buffer(client->incoming.data(), client->outgoing.size()),
                        [client](const asio::error_code& ec_read, std::size_t got) {
                            if (ec_read) {
                                say("client: read failed: " + ec_read.message());
                                return;
                            }
                            say("client: the echo came back: \"" +
                                std::string(client->incoming.data(), got) + "\"");
                            client->socket.close();
                        });
                });
        });

    say("calling run()");
    io.run();
    say("run() returned: no work left");
}

// -------------------------------------------------- demo 4: a read with a deadline

// A server session that answers only after `delay`.
class SlowSession : public std::enable_shared_from_this<SlowSession> {
public:
    SlowSession(tcp::socket socket, std::chrono::milliseconds delay)
        : socket_(std::move(socket)), timer_(socket_.get_executor(), delay) {}

    void start() {
        auto self = shared_from_this();
        timer_.async_wait([this, self](const asio::error_code& ec) {
            if (ec) {
                return;
            }
            asio::async_write(socket_, asio::buffer(reply_),
                              [self](const asio::error_code& ec_write, std::size_t) {
                                  say(ec_write ? "server: could not send the reply: " +
                                                     ec_write.message()
                                               : std::string("server: reply sent"));
                              });
        });
    }

private:
    tcp::socket socket_;  // declared before timer_: the timer is built from its executor
    asio::steady_timer timer_;
    std::string reply_ = "hello";
};

struct TimedClient {
    explicit TimedClient(asio::io_context& io) : socket(io), timer(io) {}

    tcp::socket socket;
    asio::steady_timer timer;
    std::array<char, 64> buffer{};
    bool finished = false;  // set by whichever of "reply" and "deadline" happens first
};

// The pattern every peer connection needs: start the read AND a timer. Whichever
// finishes first does its work and cancels the other.
void read_with_deadline(asio::io_context& io, std::uint16_t port,
                        std::chrono::milliseconds timeout) {
    auto client = std::make_shared<TimedClient>(io);

    client->socket.async_connect(
        tcp::endpoint(asio::ip::address_v4::loopback(), port),
        [client, timeout](const asio::error_code& ec_connect) {
            if (ec_connect) {
                say("client: connect failed: " + ec_connect.message());
                return;
            }
            say("client: connected, waiting for a reply (deadline: " +
                std::to_string(timeout.count()) + " ms)");

            client->timer.expires_after(timeout);
            client->timer.async_wait([client](const asio::error_code& ec_timer) {
                // Two reasons to do nothing: the read cancelled us (operation_aborted), or
                // the read finished at the very moment the timer expired, so the cancel
                // came too late and this handler still runs with "success".
                if (ec_timer == asio::error::operation_aborted || client->finished) {
                    return;
                }
                client->finished = true;
                say("client: DEADLINE passed, closing the socket");
                client->socket.close();  // completes the pending read with operation_aborted
            });

            client->socket.async_read_some(
                asio::buffer(client->buffer),
                [client](const asio::error_code& ec_read, std::size_t got) {
                    if (ec_read == asio::error::operation_aborted) {
                        say("client: the read was aborted (the deadline closed the socket)");
                        return;
                    }
                    if (ec_read) {
                        say("client: read failed: " + ec_read.message());
                        return;
                    }
                    client->finished = true;
                    say("client: a reply of " + std::to_string(got) +
                        " bytes arrived in time, disarming the deadline");
                    client->timer.cancel();
                    client->socket.close();
                });
        });
}

void demo_deadline(std::chrono::milliseconds server_delay, std::chrono::milliseconds timeout) {
    asio::io_context io;
    tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();

    acceptor.async_accept([server_delay](const asio::error_code& ec, tcp::socket socket) {
        if (ec) {
            return;
        }
        say("server: accepted, will reply after " + std::to_string(server_delay.count()) + " ms");
        std::make_shared<SlowSession>(std::move(socket), server_delay)->start();
    });

    read_with_deadline(io, port, timeout);

    say("calling run()");
    io.run();
    say("run() returned: no work left");
}

}  // namespace

int main(int argc, char** argv) {
    const std::string demo = argc > 1 ? argv[1] : "";

    try {
        if (demo == "queue") {
            demo_queue();
        } else if (demo == "timers") {
            demo_timers();
        } else if (demo == "echo") {
            demo_echo();
        } else if (demo == "deadline-fast") {
            demo_deadline(100ms, 300ms);  // the server answers before the deadline
        } else if (demo == "deadline-slow") {
            demo_deadline(600ms, 200ms);  // the deadline passes before the server answers
        } else {
            std::cerr << "usage: asio_playground queue | timers | echo | deadline-fast | "
                         "deadline-slow\n";
            return 2;
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
    return 0;
}