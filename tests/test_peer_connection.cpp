#include <catch2/catch_test_macros.hpp>

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "fake_peer.hpp"
#include "hex.hpp"
#include "peer/handshake.hpp"
#include "peer/messages.hpp"
#include "peer/peer_connection.hpp"
#include "support.hpp"

using asio::ip::tcp;
using support::connect_and_talk;
using support::FakePeer;
using support::from_hex;
using support::PeerSocket;
using namespace std::chrono_literals;

namespace {

using Bytes = std::vector<std::uint8_t>;

mt::Sha1Hash sample_hash() {
    return {0x76, 0x03, 0x1c, 0xbb, 0xac, 0x03, 0xd0, 0xe7, 0x12, 0xe1,
            0x15, 0x2c, 0x3c, 0x4c, 0xd9, 0xed, 0xd7, 0xbe, 0x6c, 0xa0};
}

mt::PeerId id_from(std::string_view text) {
    mt::PeerId id{};
    REQUIRE(text.size() == id.size());
    for (std::size_t i = 0; i < id.size(); ++i) {
        id[i] = static_cast<std::uint8_t>(text[i]);
    }
    return id;
}

mt::PeerId our_id() {
    return id_from("-MT0001-ZZZZZZZZZZZZ");
}

mt::PeerId their_id() {
    return id_from("-XX0001-abcdefghijkl");
}

mt::Handshake handshake_of(const mt::PeerId& id) {
    mt::Handshake h;
    h.info_hash = sample_hash();
    h.peer_id = id;
    return h;
}

Bytes bytes_of(const mt::Handshake& h) {
    const auto packet = mt::encode_handshake(h);
    return Bytes(packet.begin(), packet.end());
}

mt::PeerConnectionConfig make_config(std::chrono::milliseconds handshake_timeout = 5s) {
    mt::PeerConnectionConfig config;
    config.info_hash = sample_hash();
    config.our_peer_id = our_id();
    config.piece_count = 4;  // as multi.torrent
    config.timeouts.connect = 5s;
    config.timeouts.handshake = handshake_timeout;
    config.timeouts.idle = 60s;  // long: tests about the idle clock set their own
    return config;
}

struct Events {
    int handshakes = 0;
    int closes = 0;
    std::string close_reason;
    mt::Handshake peer_handshake{};

    // Every message the owner was given, re-encoded AT ONCE (the views die when
    // the callback returns).
    std::vector<Bytes> messages;

    // If set, the loop is stopped as soon as the handshake is done. A live
    // connection always has an idle timer pending, so without this, run() would
    // only return when its time limit passes.
    asio::io_context* stop_on_handshake = nullptr;
};

mt::PeerCallbacks callbacks_for(Events& events) {
    mt::PeerCallbacks callbacks;
    callbacks.on_handshake = [&events](const mt::Handshake& peer) {
        ++events.handshakes;
        events.peer_handshake = peer;
        if (events.stop_on_handshake != nullptr) {
            events.stop_on_handshake->stop();
        }
    };
    callbacks.on_message = [&events](const mt::Message& message) {
        events.messages.push_back(mt::encode_message(message));  // copy NOW
    };
    callbacks.on_closed = [&events](std::string_view reason) {
        ++events.closes;
        events.close_reason = std::string(reason);
    };
    return callbacks;
}

tcp::endpoint loopback(std::uint16_t port) {
    return tcp::endpoint(asio::ip::address_v4::loopback(), port);
}

// Runs the event loop until it has no work left, or the limit passes.
void run_io(asio::io_context& io, std::chrono::milliseconds limit) {
    static_cast<void>(io.run_for(limit));
}

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

std::int64_t milliseconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
        .count();
}

// A peer that answers an outgoing connection with `reply`, then waits for us to hang up.
void expect_reply_to_be_refused_at_once(const Bytes& reply) {
    FakePeer peer([&reply](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);  // read ours, so that closing is clean
        link.send(reply);
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, make_config(5s), callbacks_for(events));

    const auto started = std::chrono::steady_clock::now();
    connection->connect(loopback(peer.port()));
    run_io(io, 10s);
    const std::int64_t elapsed = milliseconds_since(started);

    REQUIRE(events.handshakes == 0);
    REQUIRE(events.closes == 1);
    REQUIRE(contains(events.close_reason, "invalid handshake"));
    REQUIRE(elapsed < 2000);  // the handshake timeout is 5 s: this was NOT the timeout
    peer.finish();
}

// A peer that sends `start` (maybe nothing) and then goes quiet.
void expect_quiet_peer_to_time_out(const Bytes& start) {
    FakePeer peer([&start](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        link.send(start);
        link.wait_for_close(3s);  // returns when we give up and hang up
    });

    asio::io_context io;
    Events events;
    const auto connection =
        mt::PeerConnection::create(io, make_config(150ms), callbacks_for(events));

    const auto started = std::chrono::steady_clock::now();
    connection->connect(loopback(peer.port()));
    run_io(io, 10s);
    const std::int64_t elapsed = milliseconds_since(started);

    REQUIRE(events.handshakes == 0);
    REQUIRE(events.closes == 1);
    REQUIRE(contains(events.close_reason, "in time"));
    REQUIRE(elapsed >= 150);
    REQUIRE(elapsed < 3000);
    peer.finish();
}

// Listens, hands every accepted socket to a PeerConnection, and counts what happens.
struct IncomingServer {
    explicit IncomingServer(std::chrono::milliseconds handshake_timeout)
        : acceptor(io, tcp::endpoint(asio::ip::address_v4::loopback(), 0)),
          port(acceptor.local_endpoint().port()) {
        acceptor.async_accept(
            [this, handshake_timeout](const asio::error_code& ec, tcp::socket accepted) {
                if (ec) {
                    return;
                }
                connection = mt::PeerConnection::create(io, make_config(handshake_timeout),
                                                        callbacks_for(events));
                connection->accept(std::move(accepted));
            });
    }

    asio::io_context io;
    tcp::acceptor acceptor;
    std::uint16_t port;
    Events events;
    std::shared_ptr<mt::PeerConnection> connection;
};

}  // namespace

TEST_CASE("an outgoing connection completes the handshake", "[peer][connection]") {
    Bytes received_by_peer;
    FakePeer peer([&received_by_peer](PeerSocket& link) {
        received_by_peer = link.receive_exactly(mt::handshake_size, 3s);
        link.send(bytes_of(handshake_of(their_id())));
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    events.stop_on_handshake = &io;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));
    REQUIRE(connection->stage() == mt::PeerStage::idle);

    connection->connect(loopback(peer.port()));
    run_io(io, 5s);

    REQUIRE(events.handshakes == 1);
    REQUIRE(events.closes == 0);
    REQUIRE(connection->stage() == mt::PeerStage::connected);
    REQUIRE(events.peer_handshake.info_hash == sample_hash());
    REQUIRE(events.peer_handshake.peer_id == their_id());

    connection->close("the test is finished");
    peer.finish();

    // What the peer received from us is exactly our handshake.
    REQUIRE(received_by_peer == bytes_of(handshake_of(our_id())));
}

TEST_CASE("the handshake may arrive one byte at a time", "[peer][connection]") {
    FakePeer peer([](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        link.send_in_pieces(bytes_of(handshake_of(their_id())), 1, 2ms);  // 68 pieces
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    events.stop_on_handshake = &io;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    connection->connect(loopback(peer.port()));
    run_io(io, 10s);

    REQUIRE(events.handshakes == 1);
    REQUIRE(events.closes == 0);
    REQUIRE(events.peer_handshake.peer_id == their_id());
    REQUIRE(connection->stage() == mt::PeerStage::connected);

    connection->close("the test is finished");
    peer.finish();
}

TEST_CASE("a handshake for the wrong torrent, or from ourselves, is refused",
          "[peer][connection]") {
    mt::Handshake reply = handshake_of(their_id());
    std::string expected_reason;

    SECTION("another torrent") {
        reply.info_hash[0] = static_cast<std::uint8_t>(reply.info_hash[0] ^ 0x01);
        expected_reason = "different torrent";
    }
    SECTION("our own peer id: we have connected to ourselves") {
        reply.peer_id = our_id();
        expected_reason = "ourselves";
    }

    FakePeer peer([&reply](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        link.send(bytes_of(reply));
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    connection->connect(loopback(peer.port()));
    run_io(io, 5s);

    REQUIRE(events.handshakes == 0);
    REQUIRE(events.closes == 1);
    REQUIRE(contains(events.close_reason, expected_reason));
    REQUIRE(connection->stage() == mt::PeerStage::closed);
    peer.finish();
}

TEST_CASE("invalid handshakes are rejected at once, not after the timeout",
          "[peer][connection]") {
    SECTION("somebody answers with HTTP") {
        const std::string text = "HTTP/1.1 400 Bad Request\r\n\r\n";
        expect_reply_to_be_refused_at_once(Bytes(text.begin(), text.end()));
    }

    SECTION("the last letter of the protocol name is wrong") {
        Bytes wrong = bytes_of(handshake_of(their_id()));
        wrong.resize(20);  // the length byte and the 19 letters, and nothing more
        wrong[19] = 'L';   // "BitTorrent protocoL"
        expect_reply_to_be_refused_at_once(wrong);
    }
}

TEST_CASE("a peer that stops answering is dropped when the handshake timeout passes",
          "[peer][connection]") {
    SECTION("it sends nothing at all") {
        expect_quiet_peer_to_time_out(Bytes{});
    }

    SECTION("it sends a good start and then stops") {
        // The slow-loris case: every byte so far is fine, so only the timer can end it.
        Bytes start = bytes_of(handshake_of(their_id()));
        start.resize(30);
        expect_quiet_peer_to_time_out(start);
    }
}

TEST_CASE("the handshake timeout is disarmed once the handshake is done", "[peer][connection]") {
    FakePeer peer([](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        link.send(bytes_of(handshake_of(their_id())));
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    const auto connection =
        mt::PeerConnection::create(io, make_config(400ms), callbacks_for(events));

    connection->connect(loopback(peer.port()));
    run_io(io, 900ms);  // past the 400 ms handshake timeout: if it were still armed, it fires here

    // If the timer were still armed, the loop would still have work: it would wait
    // for the 400 ms and then close a connection that did nothing wrong.
    REQUIRE(events.handshakes == 1);
    REQUIRE(events.closes == 0);
    REQUIRE(connection->stage() == mt::PeerStage::connected);

    connection->close("the test is finished");
    peer.finish();
}

TEST_CASE("a peer that hangs up during the handshake", "[peer][connection]") {
    FakePeer peer([](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);  // read ours, then return: the socket closes
    });

    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    const auto started = std::chrono::steady_clock::now();
    connection->connect(loopback(peer.port()));
    run_io(io, 10s);

    REQUIRE(events.handshakes == 0);
    REQUIRE(events.closes == 1);
    REQUIRE(contains(events.close_reason, "closed the connection"));
    REQUIRE(milliseconds_since(started) < 2000);
    peer.finish();
}

TEST_CASE("nothing is listening: the connect fails at once", "[peer][connection]") {
    std::uint16_t closed_port = 0;
    {
        FakePeer temporary([](PeerSocket&) {});
        closed_port = temporary.port();
    }  // the listening socket is closed again

    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    const auto started = std::chrono::steady_clock::now();
    connection->connect(loopback(closed_port));
    run_io(io, 10s);

    REQUIRE(events.handshakes == 0);
    REQUIRE(events.closes == 1);
    REQUIRE(contains(events.close_reason, "connect failed"));
    REQUIRE(milliseconds_since(started) < 2000);  // the connect timeout is 5 s
}

TEST_CASE("close() is safe to call twice and from inside a callback", "[peer][connection]") {
    SECTION("twice, before anything started") {
        asio::io_context io;
        Events events;
        const auto connection =
            mt::PeerConnection::create(io, make_config(), callbacks_for(events));

        connection->close("first reason");
        connection->close("second reason");

        REQUIRE(connection->stage() == mt::PeerStage::closed);
        REQUIRE(events.closes == 1);
        REQUIRE(events.close_reason == "first reason");
    }

    SECTION("from the handshake callback") {
        FakePeer peer([](PeerSocket& link) {
            link.receive_exactly(mt::handshake_size, 3s);
            link.send(bytes_of(handshake_of(their_id())));
            link.wait_for_close(3s);
        });

        asio::io_context io;
        Events events;
        std::shared_ptr<mt::PeerConnection> connection;
        mt::PeerCallbacks callbacks = callbacks_for(events);
        callbacks.on_handshake = [&events, &connection](const mt::Handshake&) {
            ++events.handshakes;
            connection->close("the owner is done");
        };
        connection = mt::PeerConnection::create(io, make_config(), std::move(callbacks));

        connection->connect(loopback(peer.port()));
        run_io(io, 5s);

        REQUIRE(events.handshakes == 1);
        REQUIRE(events.closes == 1);
        REQUIRE(events.close_reason == "the owner is done");
        REQUIRE(connection->stage() == mt::PeerStage::closed);
        peer.finish();
    }

    SECTION("while the connect is still in progress") {
        FakePeer peer([](PeerSocket& link) { link.wait_for_close(1s); });

        asio::io_context io;
        Events events;
        const auto connection =
            mt::PeerConnection::create(io, make_config(), callbacks_for(events));

        connection->connect(loopback(peer.port()));
        connection->close("changed my mind");
        run_io(io, 2s);  // the cancelled connect finishes here and must not report again

        REQUIRE(events.handshakes == 0);
        REQUIRE(events.closes == 1);
        REQUIRE(events.close_reason == "changed my mind");
        peer.finish();
    }
}

TEST_CASE("an incoming connection is answered only after its handshake checks out",
          "[peer][connection]") {
    SECTION("a peer for our torrent gets our handshake back") {
        IncomingServer server(5s);
        server.events.stop_on_handshake = &server.io;
        Bytes reply;
        const std::uint16_t port = server.port;
        std::jthread client([&reply, port] {
            reply = connect_and_talk(port, bytes_of(handshake_of(their_id())),
                                     mt::handshake_size, 3s);
        });

        run_io(server.io, 10s);
        client.join();

        REQUIRE(reply == bytes_of(handshake_of(our_id())));
        REQUIRE(server.events.handshakes == 1);
        REQUIRE(server.events.closes == 0);
        REQUIRE(server.events.peer_handshake.peer_id == their_id());
        REQUIRE(server.connection->stage() == mt::PeerStage::connected);
        server.connection->close("the test is finished");
    }

    SECTION("a peer for an unknown torrent gets silence") {
        IncomingServer server(5s);
        mt::Handshake other = handshake_of(their_id());
        other.info_hash[0] = static_cast<std::uint8_t>(other.info_hash[0] ^ 0x01);

        Bytes reply;
        const std::uint16_t port = server.port;
        std::jthread client([&reply, &other, port] {
            reply = connect_and_talk(port, bytes_of(other), mt::handshake_size, 3s);
        });

        run_io(server.io, 10s);
        client.join();

        REQUIRE(reply.empty());  // we did not reveal what we share
        REQUIRE(server.events.handshakes == 0);
        REQUIRE(server.events.closes == 1);
        REQUIRE(contains(server.events.close_reason, "different torrent"));
    }

    SECTION("garbage gets silence too") {
        IncomingServer server(5s);
        const std::string text = "GET / HTTP/1.1\r\n\r\n";

        Bytes reply;
        const std::uint16_t port = server.port;
        std::jthread client([&reply, &text, port] {
            reply = connect_and_talk(
                port, Bytes(text.begin(), text.end()), mt::handshake_size, 3s);
        });

        run_io(server.io, 10s);
        client.join();

        REQUIRE(reply.empty());
        REQUIRE(server.events.closes == 1);
        REQUIRE(contains(server.events.close_reason, "invalid handshake"));
    }

    SECTION("a peer that connects and stays silent is dropped by the timeout") {
        IncomingServer server(150ms);

        Bytes reply;
        const std::uint16_t port = server.port;
        std::jthread client(
            [&reply, port] { reply = connect_and_talk(port, Bytes{}, mt::handshake_size, 3s); });

        run_io(server.io, 10s);
        client.join();

        REQUIRE(reply.empty());
        REQUIRE(server.events.closes == 1);
        REQUIRE(contains(server.events.close_reason, "in time"));
    }
}

TEST_CASE("misusing a connection is a programming error", "[peer][connection]") {
    asio::io_context io;
    Events events;

    mt::PeerConnectionConfig bad = make_config();
    bad.timeouts.handshake = 0ms;
    REQUIRE_THROWS_AS(mt::PeerConnection::create(io, bad, callbacks_for(events)),
                      std::invalid_argument);

    bad = make_config();
    bad.timeouts.connect = -1ms;
    REQUIRE_THROWS_AS(mt::PeerConnection::create(io, bad, callbacks_for(events)),
                      std::invalid_argument);

    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));
    connection->connect(loopback(1));  // nothing is expected to answer; we never run the loop
    REQUIRE_THROWS_AS(connection->connect(loopback(1)), std::logic_error);
    REQUIRE_THROWS_AS(connection->accept(tcp::socket(io)), std::logic_error);

    connection->close("done");
    REQUIRE_THROWS_AS(connection->connect(loopback(1)), std::logic_error);  // closed: no reuse
}


// ---------------------------------------------------------------------------
// After the handshake: the read loop (Part C1)
// ---------------------------------------------------------------------------

namespace {

// A peer that completes the handshake, then runs `after` with its socket.
template <typename After>
void with_handshaken_peer(After after, std::chrono::milliseconds run_for,
                          const std::function<void(asio::io_context&, Events&,
                                                   const std::shared_ptr<mt::PeerConnection>&)>& check,
                          mt::PeerConnectionConfig config = make_config()) {
    FakePeer peer([&after](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        link.send(bytes_of(handshake_of(their_id())));
        after(link);
    });

    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, config, callbacks_for(events));

    connection->connect(loopback(peer.port()));
    run_io(io, run_for);
    check(io, events, connection);

    connection->close("the test is finished");
    peer.finish();
}

}  // namespace

TEST_CASE("messages after the handshake reach the owner, state first", "[peer][connection][read]") {
    const Bytes unchoke = from_hex("00 00 00 01 01");
    const Bytes have = from_hex("00 00 00 05 04 00 00 00 02");
    const Bytes interested = from_hex("00 00 00 01 02");

    Bytes stream = unchoke;
    stream.insert(stream.end(), have.begin(), have.end());
    stream.insert(stream.end(), interested.begin(), interested.end());

    with_handshaken_peer(
        [&stream](PeerSocket& link) {
            link.send(stream);
            link.wait_for_close(3s);
        },
        400ms,
        [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>& connection) {
            REQUIRE(events.closes == 0);
            REQUIRE(events.messages == std::vector<Bytes>{unchoke, have, interested});

            const mt::PeerState& state = connection->state();
            REQUIRE_FALSE(state.peer_choking());
            REQUIRE(state.peer_interested());
            REQUIRE(state.peer_has(2));
            REQUIRE(state.peer_piece_count() == 1);
        });
}

TEST_CASE("a bitfield that arrives together with the handshake is not lost", "[peer][connection][read]") {
    const Bytes bitfield = from_hex("00 00 00 02 05 90");

    // One write: the handshake and the bitfield travel in the same TCP segment.
    FakePeer peer([&bitfield](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        Bytes packet = bytes_of(handshake_of(their_id()));
        packet.insert(packet.end(), bitfield.begin(), bitfield.end());
        link.send(packet);
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    connection->connect(loopback(peer.port()));
    run_io(io, 400ms);

    REQUIRE(events.closes == 0);
    REQUIRE(events.messages == std::vector<Bytes>{bitfield});
    REQUIRE(connection->state().peer_has(0));
    REQUIRE(connection->state().peer_has(3));
    REQUIRE(connection->state().peer_piece_count() == 2);

    connection->close("the test is finished");
    peer.finish();
}

TEST_CASE("keep-alives and ignorable requests are not passed to the owner", "[peer][connection][read]") {
    const Bytes keep_alive = from_hex("00 00 00 00");
    const Bytes request = from_hex("00 00 00 0D 06 00 00 00 01 00 00 40 00 00 00 40 00");
    const Bytes unchoke = from_hex("00 00 00 01 01");

    Bytes stream = keep_alive;
    stream.insert(stream.end(), request.begin(), request.end());  // we are choking: ignored
    stream.insert(stream.end(), unchoke.begin(), unchoke.end());

    with_handshaken_peer(
        [&stream](PeerSocket& link) {
            link.send(stream);
            link.wait_for_close(3s);
        },
        400ms,
        [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>&) {
            REQUIRE(events.closes == 0);
            REQUIRE(events.messages == std::vector<Bytes>{unchoke});
        });
}

TEST_CASE("a protocol violation closes the connection", "[peer][connection][read]") {
    std::string expected;
    Bytes bad;
    std::vector<Bytes> delivered;  // what the owner may have been told before the violation

    SECTION("a have for a piece that does not exist") {
        bad = from_hex("00 00 00 05 04 00 00 00 09");
        expected = "piece that does not exist";
    }
    SECTION("a malformed bitfield: a spare bit is set") {
        bad = from_hex("00 00 00 02 05 9F");
        expected = "malformed bitfield";
    }
    SECTION("a bitfield that is not the first message") {
        bad = from_hex("00 00 00 01 01   00 00 00 02 05 90");
        expected = "first message";
        delivered = {from_hex("00 00 00 01 01")};  // the unchoke before it was legitimate
    }
    SECTION("a have with the wrong payload size") {
        bad = from_hex("00 00 00 03 04 00 00");
        expected = "wrong size";
    }
    SECTION("a length prefix above the limit") {
        bad = from_hex("00 10 00 00");  // 1 MiB announced
        expected = "longer than the limit";
    }

    with_handshaken_peer(
        [&bad](PeerSocket& link) {
            link.send(bad);
            link.wait_for_close(3s);
        },
        3s,
        [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>& connection) {
            REQUIRE(events.closes == 1);
            REQUIRE(events.messages == delivered);  // the offending message never reaches the owner
            REQUIRE(contains(events.close_reason, "protocol violation"));
            REQUIRE(contains(events.close_reason, expected));
            REQUIRE(connection->stage() == mt::PeerStage::closed);
        });
}

TEST_CASE("a message cut into single bytes is delivered once, when it is complete",
          "[peer][connection][read]") {
    const Bytes have = from_hex("00 00 00 05 04 00 00 00 01");

    with_handshaken_peer(
        [&have](PeerSocket& link) {
            link.send_in_pieces(have, 1, 5ms);
            link.wait_for_close(3s);
        },
        600ms,
        [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>&) {
            REQUIRE(events.closes == 0);
            REQUIRE(events.messages == std::vector<Bytes>{have});
        });
}

TEST_CASE("only a complete message restarts the idle clock", "[peer][connection][read]") {
    mt::PeerConnectionConfig config = make_config();
    config.timeouts.idle = 250ms;

    SECTION("a peer that trickles a message is dropped") {
        // The prefix says 5 bytes follow. One byte every 80 ms never completes it in
        // 250 ms, although bytes keep arriving: the clock is not restarted by bytes.
        const Bytes slow = from_hex("00 00 00 05 04 00 00 00 01");
        const auto started = std::chrono::steady_clock::now();

        with_handshaken_peer(
            [&slow](PeerSocket& link) {
                link.send_in_pieces(slow, 1, 80ms);  // 9 bytes: about 720 ms in all
                link.wait_for_close(3s);
            },
            5s,
            [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>&) {
                REQUIRE(events.closes == 1);
                REQUIRE(contains(events.close_reason, "idle"));
                REQUIRE(events.messages.empty());
                REQUIRE(milliseconds_since(started) < 2000);
            },
            config);
    }

    SECTION("a peer that completes messages in time stays connected") {
        // A keep-alive every 100 ms keeps resetting the 250 ms clock.
        with_handshaken_peer(
            [](PeerSocket& link) {
                for (int i = 0; i < 8; ++i) {
                    link.send(from_hex("00 00 00 00"));
                    std::this_thread::sleep_for(100ms);
                }
                link.wait_for_close(3s);
            },
            600ms,  // longer than the 250 ms idle timeout, shorter than the 800 ms of keep-alives
            [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>&) {
                REQUIRE(events.closes == 0);
            },
            config);
    }

    SECTION("a silent peer is dropped") {
        with_handshaken_peer(
            [](PeerSocket& link) { link.wait_for_close(3s); },
            5s,
            [&](asio::io_context&, Events& events, const std::shared_ptr<mt::PeerConnection>&) {
                REQUIRE(events.closes == 1);
                REQUIRE(contains(events.close_reason, "idle"));
            },
            config);
    }
}

TEST_CASE("the owner may close from inside on_message", "[peer][connection][read]") {
    // Three messages arrive in one read. The owner closes at the first one, so the
    // second and third must never be delivered.
    const Bytes a = from_hex("00 00 00 01 01");        // unchoke
    const Bytes b = from_hex("00 00 00 01 02");        // interested
    const Bytes c = from_hex("00 00 00 05 04 00 00 00 01");  // have 1
    Bytes stream = a;
    stream.insert(stream.end(), b.begin(), b.end());
    stream.insert(stream.end(), c.begin(), c.end());

    FakePeer peer([&stream](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        Bytes packet = bytes_of(handshake_of(their_id()));
        packet.insert(packet.end(), stream.begin(), stream.end());
        link.send(packet);
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    std::shared_ptr<mt::PeerConnection> connection;

    mt::PeerCallbacks callbacks = callbacks_for(events);
    callbacks.on_message = [&events, &connection](const mt::Message& message) {
        events.messages.push_back(mt::encode_message(message));
        connection->close("the owner has seen enough");
    };
    connection = mt::PeerConnection::create(io, make_config(), std::move(callbacks));

    connection->connect(loopback(peer.port()));
    run_io(io, 3s);

    REQUIRE(events.messages == std::vector<Bytes>{a});  // nothing after the close
    REQUIRE(events.closes == 1);
    REQUIRE(events.close_reason == "the owner has seen enough");
    peer.finish();
}

TEST_CASE("state() exists only after the handshake", "[peer][connection][read]") {
    asio::io_context io;
    Events events;
    const auto connection = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    REQUIRE_THROWS_AS(connection->state(), std::logic_error);
}

TEST_CASE("the owner sees the state already updated by the message it is told about",
          "[peer][connection][read]") {
    const Bytes unchoke = from_hex("00 00 00 01 01");
    const Bytes have = from_hex("00 00 00 05 04 00 00 00 02");
    const Bytes interested = from_hex("00 00 00 01 02");

    Bytes stream = unchoke;
    stream.insert(stream.end(), have.begin(), have.end());
    stream.insert(stream.end(), interested.begin(), interested.end());

    FakePeer peer([&stream](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        Bytes packet = bytes_of(handshake_of(their_id()));
        packet.insert(packet.end(), stream.begin(), stream.end());
        link.send(packet);
        link.wait_for_close(3s);
    });

    asio::io_context io;
    Events events;
    std::shared_ptr<mt::PeerConnection> connection;
    std::vector<std::string> seen;  // what state() said AT THE MOMENT of each callback

    mt::PeerCallbacks callbacks = callbacks_for(events);
    callbacks.on_message = [&](const mt::Message& message) {
        const mt::PeerState& state = connection->state();
        if (std::holds_alternative<mt::Unchoke>(message)) {
            seen.push_back(state.peer_choking() ? "unchoke: still choking" : "unchoke: ok");
        } else if (std::holds_alternative<mt::Have>(message)) {
            seen.push_back(state.peer_has(2) ? "have: ok" : "have: piece 2 missing");
        } else if (std::holds_alternative<mt::Interested>(message)) {
            seen.push_back(state.peer_interested() ? "interested: ok" : "interested: not set");
        }
    };
    connection = mt::PeerConnection::create(io, make_config(), std::move(callbacks));

    connection->connect(loopback(peer.port()));
    run_io(io, 400ms);

    REQUIRE(seen == std::vector<std::string>{"unchoke: ok", "have: ok", "interested: ok"});

    connection->close("the test is finished");
    peer.finish();
}


// ---------------------------------------------------------------------------
// Sending (Part C2)
// ---------------------------------------------------------------------------

namespace {

struct Outcome {
    Bytes handshake;           // the first 68 bytes the peer received: our handshake
    Bytes after;               // everything it received after that, until the connection closed
    int closes = 0;            // how often on_closed had been called when the loop stopped
    std::string close_reason;  // and why
};

// Connects to a fake peer that completes the handshake, runs `act` inside on_handshake,
// and lets the loop run for a moment so that the writes go out. Then the connection is
// closed, which ends the peer's reading, and the result says what the peer received.
Outcome send_after_handshake(const std::function<void(mt::PeerConnection&)>& act,
                             mt::PeerConnectionConfig config = make_config(),
                             bool peer_hangs_up = false) {
    Outcome outcome;
    FakePeer peer([&outcome, peer_hangs_up](PeerSocket& link) {
        outcome.handshake = link.receive_exactly(mt::handshake_size, 3s);
        link.send(bytes_of(handshake_of(their_id())));
        if (!peer_hangs_up) {
            outcome.after = link.receive_exactly(std::size_t{1} << 20, 3s);  // until we hang up
        }
    });

    asio::io_context io;
    Events events;
    std::shared_ptr<mt::PeerConnection> connection;

    mt::PeerCallbacks callbacks = callbacks_for(events);
    callbacks.on_handshake = [&events, &connection, &act](const mt::Handshake& handshake) {
        ++events.handshakes;
        events.peer_handshake = handshake;
        act(*connection);
    };
    connection = mt::PeerConnection::create(io, std::move(config), std::move(callbacks));

    connection->connect(loopback(peer.port()));
    run_io(io, 150ms);

    outcome.closes = events.closes;  // before our own close below
    outcome.close_reason = events.close_reason;

    connection->close("the test is finished");
    peer.finish();
    return outcome;
}

}  // namespace

TEST_CASE("messages we send reach the peer in order, behind our handshake",
          "[peer][connection][send]") {
    std::vector<bool> queued;
    bool interested = false;
    bool choking = true;

    const Outcome outcome = send_after_handshake([&](mt::PeerConnection& c) {
        queued.push_back(c.send_interested());
        queued.push_back(c.send_unchoke());
        queued.push_back(c.send_have(2));
        queued.push_back(c.send_keep_alive());
        interested = c.state().am_interested();  // our flags show what we decided, at once
        choking = c.state().am_choking();
    });

    REQUIRE(queued == std::vector<bool>{true, true, true, true});
    REQUIRE(outcome.handshake == bytes_of(handshake_of(our_id())));
    REQUIRE(outcome.after ==
            from_hex("00 00 00 01 02   00 00 00 01 01   00 00 00 05 04 00 00 00 02   00 00 00 00"));
    REQUIRE(interested);
    REQUIRE_FALSE(choking);
}

TEST_CASE("flag messages that would change nothing are not sent", "[peer][connection][send]") {
    std::vector<bool> queued;
    bool interested = true;  // set to the opposite of the expected value, so that
    bool choking = false;    // a lambda that never ran would be noticed

    const Outcome outcome = send_after_handshake([&](mt::PeerConnection& c) {
        queued.push_back(c.send_interested());      // true:  not interested -> interested
        queued.push_back(c.send_interested());      // false: already interested
        queued.push_back(c.send_unchoke());         // true:  choking -> not choking
        queued.push_back(c.send_unchoke());         // false: already unchoked
        queued.push_back(c.send_choke());           // true:  back to choking
        queued.push_back(c.send_not_interested());  // true:  interested -> not interested
        queued.push_back(c.send_not_interested());  // false: already not interested
        interested = c.state().am_interested();
        choking = c.state().am_choking();
    });

    REQUIRE(queued == std::vector<bool>{true, false, true, false, true, true, false});
    REQUIRE(outcome.after ==
            from_hex("00 00 00 01 02   00 00 00 01 01   00 00 00 01 00   00 00 00 01 03"));
    REQUIRE_FALSE(interested);
    REQUIRE(choking);
}

TEST_CASE("a burst of messages arrives complete and in order", "[peer][connection][send]") {
    // None of the 300 messages can be written before the loop runs, so all but the
    // first are queued behind a write that is still in flight.
    std::size_t refused = 0;

    const Outcome outcome = send_after_handshake([&refused](mt::PeerConnection& c) {
        for (std::uint32_t i = 0; i < 300; ++i) {
            if (!c.send_have(i % 4)) {
                ++refused;
            }
        }
    });

    Bytes expected;
    for (std::uint32_t i = 0; i < 300; ++i) {
        const Bytes one = mt::encode_message(mt::Have{i % 4});
        expected.insert(expected.end(), one.begin(), one.end());
    }

    REQUIRE(refused == 0);
    REQUIRE(outcome.after.size() == 300 * 9);
    INFO(support::first_difference(outcome.after, expected));
    REQUIRE(support::same(outcome.after, expected));
}

TEST_CASE("a large bitfield is delivered intact", "[peer][connection][send]") {
    constexpr std::size_t pieces = 200000;  // a multiple of 8: no spare bits
    mt::PeerConnectionConfig config = make_config();
    config.piece_count = pieces;

    const Bytes bits = support::pattern(pieces / 8);
    bool queued = false;

    const Outcome outcome =
        send_after_handshake([&](mt::PeerConnection& c) { queued = c.send_bitfield(bits); }, config);

    REQUIRE(queued);
    REQUIRE(outcome.after.size() == 4 + 1 + 25000);
    const Bytes expected = mt::encode_message(mt::BitfieldMessage{bits});
    INFO(support::first_difference(outcome.after, expected));
    REQUIRE(support::same(outcome.after, expected));
}

TEST_CASE("a bitfield may only be the first message we send", "[peer][connection][send]") {
    const Bytes bits = from_hex("90");
    std::vector<bool> queued;
    std::function<void(mt::PeerConnection&)> act;
    std::vector<bool> expected_queued;
    Bytes expected_bytes;

    SECTION("as the very first message") {
        act = [&](mt::PeerConnection& c) { queued.push_back(c.send_bitfield(bits)); };
        expected_queued = {true};
        expected_bytes = from_hex("00 00 00 02 05 90");
    }
    SECTION("after a have: refused") {
        act = [&](mt::PeerConnection& c) {
            queued.push_back(c.send_have(2));
            queued.push_back(c.send_bitfield(bits));
        };
        expected_queued = {true, false};
        expected_bytes = from_hex("00 00 00 05 04 00 00 00 02");
    }
    SECTION("after a keep-alive: allowed, a keep-alive is not a message") {
        act = [&](mt::PeerConnection& c) {
            queued.push_back(c.send_keep_alive());
            queued.push_back(c.send_bitfield(bits));
        };
        expected_queued = {true, true};
        expected_bytes = from_hex("00 00 00 00   00 00 00 02 05 90");
    }
    SECTION("after a flag message that was not sent: allowed") {
        act = [&](mt::PeerConnection& c) {
            queued.push_back(c.send_not_interested());  // we are not interested already: nothing queued
            queued.push_back(c.send_bitfield(bits));
        };
        expected_queued = {false, true};
        expected_bytes = from_hex("00 00 00 02 05 90");
    }
    SECTION("only one, ever") {
        act = [&](mt::PeerConnection& c) {
            queued.push_back(c.send_bitfield(bits));
            queued.push_back(c.send_bitfield(bits));
        };
        expected_queued = {true, false};
        expected_bytes = from_hex("00 00 00 02 05 90");
    }

    const Outcome outcome = send_after_handshake(act);

    REQUIRE(queued == expected_queued);
    REQUIRE(outcome.after == expected_bytes);
}

TEST_CASE("a request is sent only when we are interested and the peer has unchoked us",
          "[peer][connection][send]") {
    Bytes received;
    FakePeer peer([&received](PeerSocket& link) {
        link.receive_exactly(mt::handshake_size, 3s);
        link.send(bytes_of(handshake_of(their_id())));
        link.send(from_hex("00 00 00 01 01   00 00 00 01 00"));  // unchoke, then choke again
        received = link.receive_exactly(std::size_t{1} << 20, 3s);
    });

    asio::io_context io;
    Events events;
    std::vector<bool> queued;
    std::shared_ptr<mt::PeerConnection> connection;

    mt::PeerCallbacks callbacks = callbacks_for(events);
    callbacks.on_handshake = [&queued, &connection](const mt::Handshake&) {
        queued.push_back(connection->send_request(1, 0, 16384));  // not interested, choked
        connection->send_interested();
        queued.push_back(connection->send_request(1, 0, 16384));  // interested, still choked
    };
    callbacks.on_message = [&queued, &connection](const mt::Message&) {
        // Called for the unchoke (then a request is allowed) and for the choke (then it is not).
        queued.push_back(connection->send_request(1, 0, 16384));
    };
    connection = mt::PeerConnection::create(io, make_config(), std::move(callbacks));

    connection->connect(loopback(peer.port()));
    run_io(io, 150ms);
    const bool choked_at_the_end = connection->state().peer_choking();
    connection->close("the test is finished");
    peer.finish();

    REQUIRE(queued == std::vector<bool>{false, false, true, false});
    REQUIRE(choked_at_the_end);
    // interested (5 bytes), then exactly ONE request: piece 1, begin 0, length 16384.
    REQUIRE(received ==
            from_hex("00 00 00 01 02   00 00 00 0D 06 00 00 00 01 00 00 00 00 00 00 40 00"));
}

TEST_CASE("bad arguments are programming errors, even before the connection is up",
          "[peer][connection][send]") {
    asio::io_context io;
    Events events;
    const auto c = mt::PeerConnection::create(io, make_config(), callbacks_for(events));

    const Bytes spare_bit = from_hex("9F");
    const Bytes too_long = from_hex("90 00");
    const Bytes empty;

    SECTION("a connection that never connected") {
        REQUIRE(c->stage() == mt::PeerStage::idle);
    }
    SECTION("a connection that has been closed") {
        c->close("done");
        REQUIRE(c->stage() == mt::PeerStage::closed);
    }

    // The piece count is 4 and the block limit is 16 KiB.
    REQUIRE_THROWS_AS(c->send_have(4), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_have(0xFFFFFFFF), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_request(4, 0, 16384), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_request(0, 0, 0), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_request(0, 0, 16385), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_cancel(4, 0, 16384), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_cancel(0, 0, 0), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_bitfield(spare_bit), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_bitfield(too_long), std::invalid_argument);
    REQUIRE_THROWS_AS(c->send_bitfield(empty), std::invalid_argument);

    // Valid arguments on a connection that is not connected: nothing is queued, nothing is thrown.
    const Bytes good_bits = from_hex("90");
    REQUIRE_FALSE(c->send_keep_alive());
    REQUIRE_FALSE(c->send_interested());
    REQUIRE_FALSE(c->send_not_interested());
    REQUIRE_FALSE(c->send_choke());
    REQUIRE_FALSE(c->send_unchoke());
    REQUIRE_FALSE(c->send_have(3));
    REQUIRE_FALSE(c->send_bitfield(good_bits));
    REQUIRE_FALSE(c->send_request(3, 0, 16384));
    REQUIRE_FALSE(c->send_cancel(3, 0, 16384));

    // The largest legal block, to show where the limit is.
    REQUIRE_NOTHROW(c->send_request(0, 0, 16384));
    REQUIRE_NOTHROW(c->send_request(0, 0, 1));
}

TEST_CASE("the write queue has a limit", "[peer][connection][send]") {
    mt::PeerConnectionConfig config = make_config();
    config.max_queued_bytes = 200;

    std::size_t accepted = 0;
    std::size_t refused = 0;

    // 100 messages of 9 bytes are queued without the loop getting a turn, so nothing
    // leaves the queue. Our handshake may or may not still be in it (68 bytes), so the
    // number that fit is somewhere between (200 - 68) / 9 and 200 / 9.
    const Outcome outcome = send_after_handshake(
        [&](mt::PeerConnection& c) {
            for (std::uint32_t i = 0; i < 100; ++i) {
                if (c.send_have(i % 4)) {
                    ++accepted;
                } else {
                    ++refused;
                }
            }
        },
        config);

    REQUIRE(accepted + refused == 100);
    REQUIRE(accepted >= 14);
    REQUIRE(accepted <= 22);
    REQUIRE(outcome.closes == 1);
    REQUIRE(contains(outcome.close_reason, "too slow"));
}

TEST_CASE("a peer that hangs up while we are sending closes the connection once",
          "[peer][connection][send]") {
    const Outcome outcome = send_after_handshake(
        [](mt::PeerConnection& c) {
            for (std::uint32_t i = 0; i < 50; ++i) {
                static_cast<void>(c.send_have(i % 4));
            }
        },
        make_config(), /*peer_hangs_up=*/true);

    // Whatever the connection noticed first (the end of the stream or a failed write), it
    // closed exactly once, before our own close at the end of the helper.
    REQUIRE(outcome.closes == 1);
    REQUIRE_FALSE(outcome.close_reason.empty());
    REQUIRE(outcome.close_reason != "the test is finished");
}

TEST_CASE("an incoming connection sends our handshake first, then what the owner queued",
          "[peer][connection][send]") {
    asio::io_context io;
    tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();

    Events events;
    std::shared_ptr<mt::PeerConnection> connection;

    acceptor.async_accept([&](const asio::error_code& ec, tcp::socket accepted) {
        if (ec) {
            return;
        }
        mt::PeerCallbacks callbacks = callbacks_for(events);
        callbacks.on_handshake = [&events, &connection](const mt::Handshake&) {
            ++events.handshakes;
            connection->send_interested();  // queued while our handshake may still be in flight
            connection->send_have(1);
        };
        connection = mt::PeerConnection::create(io, make_config(), std::move(callbacks));
        connection->accept(std::move(accepted));
    });

    Bytes expected = bytes_of(handshake_of(our_id()));
    const Bytes tail = from_hex("00 00 00 01 02   00 00 00 05 04 00 00 00 01");
    expected.insert(expected.end(), tail.begin(), tail.end());

    Bytes reply;
    const std::size_t expected_size = expected.size();
    std::jthread client([&reply, port, expected_size, hello = bytes_of(handshake_of(their_id()))] {
        reply = connect_and_talk(port, hello, expected_size, 3s);
    });

    run_io(io, 300ms);
    client.join();
    if (connection) {
        connection->close("the test is finished");
    }

    REQUIRE(events.handshakes == 1);
    REQUIRE(reply == expected);
}

TEST_CASE("a queue limit smaller than a handshake is a programming error",
          "[peer][connection][send]") {
    asio::io_context io;
    Events events;

    mt::PeerConnectionConfig bad = make_config();
    bad.max_queued_bytes = 0;
    REQUIRE_THROWS_AS(mt::PeerConnection::create(io, bad, callbacks_for(events)),
                      std::invalid_argument);

    bad.max_queued_bytes = mt::handshake_size - 1;
    REQUIRE_THROWS_AS(mt::PeerConnection::create(io, bad, callbacks_for(events)),
                      std::invalid_argument);

    bad.max_queued_bytes = mt::handshake_size;  // exactly enough for the handshake
    REQUIRE_NOTHROW(mt::PeerConnection::create(io, bad, callbacks_for(events)));
}