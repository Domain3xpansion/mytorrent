#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "hex.hpp"
#include "peer/messages.hpp"
#include "peer/peer_state.hpp"

using mt::Message;
using mt::PeerState;
using mt::StateUpdate;
using support::from_hex;

namespace {

using Bytes = std::vector<std::uint8_t>;

// The bytes must outlive the message: a BitfieldMessage holds a view of them.
StateUpdate bitfield(PeerState& state, const Bytes& bits) {
    return state.on_message(Message{mt::BitfieldMessage{bits}});
}

StateUpdate send(PeerState& state, const Message& message) {
    return state.on_message(message);
}

std::vector<std::size_t> pieces_of(const PeerState& state) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < state.piece_count(); ++i) {
        if (state.peer_has(i)) {
            out.push_back(i);
        }
    }
    return out;
}

}  // namespace

TEST_CASE("a fresh connection starts choked, uninterested and empty", "[peer][state]") {
    const PeerState state(4);

    REQUIRE(state.am_choking());
    REQUIRE_FALSE(state.am_interested());
    REQUIRE(state.peer_choking());
    REQUIRE_FALSE(state.peer_interested());
    REQUIRE_FALSE(state.can_request());

    REQUIRE(state.piece_count() == 4);
    REQUIRE(state.peer_piece_count() == 0);
    REQUIRE_FALSE(state.peer_is_seed());
    REQUIRE(state.messages_received() == 0);
    REQUIRE(pieces_of(state).empty());
    REQUIRE(state.peer_pieces().size() == 4);
}

TEST_CASE("the peer's four flag messages change the peer's flags", "[peer][state]") {
    PeerState state(4);

    REQUIRE(send(state, mt::Unchoke{}).ok);
    REQUIRE_FALSE(state.peer_choking());

    REQUIRE(send(state, mt::Interested{}).ok);
    REQUIRE(state.peer_interested());

    REQUIRE(send(state, mt::Choke{}).ok);
    REQUIRE(state.peer_choking());

    REQUIRE(send(state, mt::NotInterested{}).ok);
    REQUIRE_FALSE(state.peer_interested());

    // Our own flags are untouched by what the peer sends.
    REQUIRE(state.am_choking());
    REQUIRE_FALSE(state.am_interested());
}

TEST_CASE("what we send changes our flags", "[peer][state]") {
    PeerState state(4);

    state.note_sent_interested();
    REQUIRE(state.am_interested());
    state.note_sent_unchoke();
    REQUIRE_FALSE(state.am_choking());

    // The paper exercise: interested, not interested, interested.
    state.note_sent_not_interested();
    REQUIRE_FALSE(state.am_interested());
    state.note_sent_interested();
    REQUIRE(state.am_interested());

    state.note_sent_choke();
    REQUIRE(state.am_choking());

    // The peer's flags are untouched by what we send.
    REQUIRE(state.peer_choking());
    REQUIRE_FALSE(state.peer_interested());
}

TEST_CASE("requests are allowed only when we are interested and not choked",
          "[peer][state]") {
    PeerState state(4);
    REQUIRE_FALSE(state.can_request());     // neither

    state.note_sent_interested();
    REQUIRE_FALSE(state.can_request());     // interested, but still choked by the peer

    REQUIRE(send(state, mt::Unchoke{}).ok);
    REQUIRE(state.can_request());           // both

    REQUIRE(send(state, mt::Choke{}).ok);
    REQUIRE_FALSE(state.can_request());     // choked again: earlier requests are dropped

    REQUIRE(send(state, mt::Unchoke{}).ok);
    state.note_sent_not_interested();
    REQUIRE_FALSE(state.can_request());     // unchoked, but we no longer want anything
}

TEST_CASE("exercise 2 (a): a bitfield as the first message", "[peer][state]") {
    PeerState state(4);
    const Bytes bits = from_hex("90");

    const StateUpdate update = bitfield(state, bits);

    REQUIRE(update.ok);
    REQUIRE(pieces_of(state) == std::vector<std::size_t>{0, 3});
    REQUIRE(state.peer_piece_count() == 2);
    REQUIRE_FALSE(state.peer_is_seed());
}

TEST_CASE("exercise 2 (b): a bitfield after another message is a violation", "[peer][state]") {
    PeerState state(4);
    REQUIRE(send(state, mt::Unchoke{}).ok);

    const Bytes bits = from_hex("90");
    const StateUpdate update = bitfield(state, bits);

    REQUIRE_FALSE(update.ok);
    REQUIRE_FALSE(update.reason.empty());
    REQUIRE(state.peer_piece_count() == 0);  // a violation changes nothing
}

TEST_CASE("exercise 2 (c): a second bitfield is a violation", "[peer][state]") {
    PeerState state(4);
    const Bytes first = from_hex("90");
    const Bytes second = from_hex("F0");

    REQUIRE(bitfield(state, first).ok);
    const StateUpdate update = bitfield(state, second);

    REQUIRE_FALSE(update.ok);
    REQUIRE(pieces_of(state) == std::vector<std::size_t>{0, 3});  // the first one stands
}

TEST_CASE("exercise 2 (f): a keep-alive does not use up the first-message slot",
          "[peer][state]") {
    PeerState state(4);
    REQUIRE(send(state, mt::KeepAlive{}).ok);
    REQUIRE(state.messages_received() == 0);

    const Bytes bits = from_hex("90");
    REQUIRE(bitfield(state, bits).ok);
    REQUIRE(state.messages_received() == 1);
}

TEST_CASE("a bitfield with the wrong size or spare bits is a violation", "[peer][state]") {
    const std::vector<Bytes> bad = {
        from_hex("9F"),     // spare bits set
        from_hex("98"),     // only the highest spare bit set
        from_hex("90 00"),  // too long
        Bytes{},            // too short
    };

    for (const Bytes& bits : bad) {
        PeerState state(4);
        const StateUpdate update = bitfield(state, bits);

        INFO("payload size: " << bits.size());
        REQUIRE_FALSE(update.ok);
        REQUIRE_FALSE(update.reason.empty());
        REQUIRE(state.peer_piece_count() == 0);
    }
}

TEST_CASE("a bitfield for a bigger torrent", "[peer][state]") {
    PeerState state(10);
    const Bytes bits = from_hex("81 40");

    REQUIRE(bitfield(state, bits).ok);
    REQUIRE(pieces_of(state) == std::vector<std::size_t>{0, 7, 9});
    REQUIRE(state.peer_piece_count() == 3);

    PeerState strict(10);
    const Bytes bad = from_hex("81 41");  // a spare bit is set
    REQUIRE_FALSE(bitfield(strict, bad).ok);
}

TEST_CASE("have adds a piece, and repeating it changes nothing", "[peer][state]") {
    PeerState state(4);

    REQUIRE(send(state, mt::Have{2}).ok);
    REQUIRE(state.peer_has(2));
    REQUIRE(state.peer_piece_count() == 1);

    // Exercise 2 (e): the same piece again.
    REQUIRE(send(state, mt::Have{2}).ok);
    REQUIRE(state.peer_piece_count() == 1);  // counted once
    REQUIRE(pieces_of(state) == std::vector<std::size_t>{2});
}

TEST_CASE("exercise 2 (d): a have for a piece that does not exist is a violation",
          "[peer][state]") {
    PeerState state(4);

    REQUIRE_FALSE(send(state, mt::Have{9}).ok);
    REQUIRE_FALSE(send(state, mt::Have{4}).ok);  // one past the last piece
    REQUIRE_FALSE(send(state, mt::Have{0xFFFFFFFF}).ok);
    REQUIRE(state.peer_piece_count() == 0);

    REQUIRE(send(state, mt::Have{3}).ok);  // the last valid piece
    REQUIRE(state.peer_has(3));
}

TEST_CASE("exercise 3: when is the peer a seed", "[peer][state]") {
    SECTION("through have messages") {
        PeerState state(4);
        for (std::uint32_t piece = 0; piece < 4; ++piece) {
            REQUIRE_FALSE(state.peer_is_seed());
            REQUIRE(send(state, mt::Have{piece}).ok);
        }
        REQUIRE(state.peer_is_seed());
    }

    SECTION("through a bitfield, then a duplicate have") {
        PeerState state(4);
        const Bytes bits = from_hex("F0");
        REQUIRE(bitfield(state, bits).ok);
        REQUIRE(state.peer_is_seed());

        REQUIRE(send(state, mt::Have{1}).ok);
        REQUIRE(state.peer_piece_count() == 4);  // not 5
        REQUIRE(state.peer_is_seed());
    }

    SECTION("a torrent with no pieces has no seeds") {
        const PeerState state(0);
        REQUIRE_FALSE(state.peer_is_seed());
    }
}

TEST_CASE("requests: range, and the ones we must not serve", "[peer][state]") {
    PeerState state(4);

    // A request for a piece that does not exist is a violation.
    REQUIRE_FALSE(send(state, mt::Request{4, 0, 16384}).ok);   // exercise 2 (h)
    REQUIRE_FALSE(send(state, mt::Cancel{4, 0, 16384}).ok);

    // Exercise 2 (g): interested, then a request while we are still choking it.
    REQUIRE(send(state, mt::Interested{}).ok);
    StateUpdate update = send(state, mt::Request{1, 0, 16384});
    REQUIRE(update.ok);
    REQUIRE(update.ignore_request);  // a race with our choke: not a violation, but not served

    // Unchoked and interested: the request is for the owner to serve.
    state.note_sent_unchoke();
    update = send(state, mt::Request{1, 0, 16384});
    REQUIRE(update.ok);
    REQUIRE_FALSE(update.ignore_request);

    // Unchoked, but the peer never said it was interested: do not serve either.
    PeerState uninterested(4);
    uninterested.note_sent_unchoke();
    update = send(uninterested, mt::Request{0, 0, 16384});
    REQUIRE(update.ok);
    REQUIRE(update.ignore_request);

    // A cancel is always fine: it withdraws something, so it never needs serving.
    REQUIRE(send(state, mt::Cancel{1, 0, 16384}).ok);
}

TEST_CASE("a block for a piece that does not exist is a violation", "[peer][state]") {
    PeerState state(4);
    const Bytes block = from_hex("AA BB");

    REQUIRE_FALSE(send(state, mt::PieceMessage{4, 0, block}).ok);
    REQUIRE(send(state, mt::PieceMessage{3, 0, block}).ok);  // the geometry is for PieceManager
}

TEST_CASE("port and unknown messages never kill the connection", "[peer][state]") {
    PeerState state(4);

    REQUIRE(send(state, mt::PortMessage{6881}).ok);
    REQUIRE(send(state, mt::UnknownMessage{20, 3}).ok);   // the extension protocol
    REQUIRE(send(state, mt::UnknownMessage{255, 0}).ok);

    REQUIRE(state.peer_choking());       // no flag changed
    REQUIRE(state.peer_piece_count() == 0);
}

TEST_CASE("every message but a keep-alive counts as received", "[peer][state]") {
    PeerState state(4);
    const Bytes block = from_hex("AA");

    REQUIRE(send(state, mt::KeepAlive{}).ok);
    REQUIRE(state.messages_received() == 0);

    REQUIRE(send(state, mt::Choke{}).ok);
    REQUIRE(send(state, mt::Unchoke{}).ok);
    REQUIRE(send(state, mt::Interested{}).ok);
    REQUIRE(send(state, mt::NotInterested{}).ok);
    REQUIRE(send(state, mt::Have{1}).ok);
    REQUIRE(send(state, mt::Request{1, 0, 16384}).ok);
    REQUIRE(send(state, mt::Cancel{1, 0, 16384}).ok);
    REQUIRE(send(state, mt::PieceMessage{1, 0, block}).ok);
    REQUIRE(send(state, mt::PortMessage{1}).ok);
    REQUIRE(send(state, mt::UnknownMessage{20, 0}).ok);
    REQUIRE(state.messages_received() == 10);
}

TEST_CASE("a violation is not counted as a message", "[peer][state]") {
    PeerState state(4);

    REQUIRE_FALSE(send(state, mt::Have{9}).ok);
    REQUIRE(state.messages_received() == 0);  // nothing was applied

    // ...so a valid bitfield is still allowed as the first message.
    const Bytes bits = from_hex("90");
    REQUIRE(bitfield(state, bits).ok);
}

TEST_CASE("peer_has rejects an index that does not exist", "[peer][state]") {
    const PeerState state(4);

    REQUIRE_FALSE(state.peer_has(3));
    REQUIRE_THROWS_AS(state.peer_has(4), std::out_of_range);
    REQUIRE_THROWS_AS(state.peer_has(1000), std::out_of_range);
}


TEST_CASE("port and unknown messages do not close the bitfield window", "[peer][state]") {
    const Bytes bits = from_hex("90");

    SECTION("port, then an extension message, then the bitfield: allowed") {
        PeerState state(4);
        REQUIRE(send(state, mt::PortMessage{6881}).ok);
        REQUIRE(send(state, mt::UnknownMessage{20, 5}).ok);
        REQUIRE(state.messages_received() == 2);  // still counted as received

        REQUIRE(bitfield(state, bits).ok);
        REQUIRE(state.peer_piece_count() == 2);
    }
    SECTION("a flag message does close it, even after a port message") {
        PeerState state(4);
        REQUIRE(send(state, mt::PortMessage{6881}).ok);
        REQUIRE(send(state, mt::Unchoke{}).ok);

        REQUIRE_FALSE(bitfield(state, bits).ok);
    }
    SECTION("only one bitfield, even with port messages around it") {
        PeerState state(4);
        REQUIRE(send(state, mt::PortMessage{6881}).ok);
        REQUIRE(bitfield(state, bits).ok);
        REQUIRE(send(state, mt::PortMessage{6881}).ok);

        REQUIRE_FALSE(bitfield(state, bits).ok);
        REQUIRE(state.peer_piece_count() == 2);  // the first bitfield stands
    }
}