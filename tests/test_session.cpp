#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/peer_link.hpp"
#include "engine/session.hpp"
#include "hex.hpp"
#include "support.hpp"
#include "torrent/metainfo.hpp"
#include "torrent/piece_manager.hpp"
#include "torrent/storage.hpp"
#include "util/bytes.hpp"
#include "util/sha1.hpp"

using support::Bytes;
using support::from_hex;

namespace {

constexpr std::int64_t block = 16384;

// ---------------------------------------------------------------------------
// A link that records everything the session does, and refuses like a real one.
// It uses a real PeerState, so the flag rules are exactly those of PeerConnection.
// ---------------------------------------------------------------------------
class FakeLink final : public mt::PeerLink {
public:
    struct SentRequest {
        std::uint32_t piece = 0;
        std::uint32_t begin = 0;
        std::uint32_t length = 0;
        bool operator==(const SentRequest&) const = default;
    };

    explicit FakeLink(std::size_t piece_count) : state_(piece_count) {}

    bool send_interested() override {
        if (throw_on_interested) {
            throw std::runtime_error("the link broke");
        }
        if (closed || state_.am_interested()) {
            return false;
        }
        record("interested");
        state_.note_sent_interested();
        return true;
    }
    bool send_not_interested() override {
        if (closed || !state_.am_interested()) {
            return false;
        }
        record("not interested");
        state_.note_sent_not_interested();
        return true;
    }
    bool send_have(std::uint32_t piece) override {
        if (closed) {
            return false;
        }
        record("have " + std::to_string(piece));
        return true;
    }
    bool send_bitfield(std::span<const std::uint8_t> bits) override {
        if (closed || queued_ != 0) {
            return false;  // only as the first message
        }
        record("bitfield " + mt::to_hex(bits));
        return true;
    }
    bool send_request(std::uint32_t piece, std::uint32_t begin, std::uint32_t length) override {
        if (on_request) {
            on_request(piece, begin);
        }
        if (closed || !state_.can_request() || requests.size() >= max_requests) {
            return false;
        }
        requests.push_back(SentRequest{piece, begin, length});
        record("request " + std::to_string(piece) + " " + std::to_string(begin) + " " +
               std::to_string(length));
        return true;
    }
    bool send_cancel(std::uint32_t piece, std::uint32_t begin, std::uint32_t length) override {
        if (on_cancel) {
            on_cancel(piece, begin);  // runs at the START of the send
        }
        if (closed) {
            return false;
        }
        record("cancel " + std::to_string(piece) + " " + std::to_string(begin) + " " +
               std::to_string(length));
        return true;
    }
    bool send_keep_alive() override {
        if (closed) {
            return false;
        }
        calls.push_back("keep-alive");  // not a message that counts for "first"
        return true;
    }
    void close(std::string_view reason) override {
        closed = true;
        calls.push_back("close: " + std::string(reason));
    }
    const mt::PeerState& state() const override { return state_; }

    mt::PeerState& state_mut() { return state_; }

    std::vector<std::string> calls;
    std::vector<SentRequest> requests;
    std::size_t max_requests = std::numeric_limits<std::size_t>::max();
    bool throw_on_interested = false;
    bool closed = false;
    std::function<void(std::uint32_t, std::uint32_t)> on_request;  // runs at the START of a send
    std::function<void(std::uint32_t, std::uint32_t)> on_cancel;

private:
    void record(std::string text) {
        calls.push_back(std::move(text));
        ++queued_;
    }

    mt::PeerState state_;
    std::size_t queued_ = 0;
};

// ---------------------------------------------------------------------------
// A real download state over real bytes, and a Session on top of it.
// ---------------------------------------------------------------------------
mt::Metainfo make_meta(const Bytes& stream, std::int64_t piece_length) {
    mt::Metainfo m;
    m.name = "test";
    m.piece_length = piece_length;
    m.total_length = static_cast<std::int64_t>(stream.size());
    m.files.push_back(mt::FileEntry{"single.bin", m.total_length, 0});
    for (std::int64_t pos = 0; pos < m.total_length; pos += piece_length) {
        const std::int64_t size = std::min(piece_length, m.total_length - pos);
        m.piece_hashes.push_back(mt::sha1(
            std::span<const std::uint8_t>(stream.data() + pos, static_cast<std::size_t>(size))));
    }
    return m;
}

// A PieceManager that already holds the pieces in `held`.
mt::PieceManager make_pieces(const mt::Metainfo& meta, const std::filesystem::path& dir,
                             const Bytes& stream, const std::vector<std::size_t>& held) {
    mt::PieceManager pm(meta, mt::Storage(meta, dir));
    for (const std::size_t piece : held) {
        for (std::size_t b = 0; b < pm.block_count(piece); ++b) {
            const std::int64_t offset = static_cast<std::int64_t>(b) * block;
            const std::int64_t position = static_cast<std::int64_t>(piece) * meta.piece_length + offset;
            const auto length = static_cast<std::size_t>(pm.block_length(piece, b));
            static_cast<void>(pm.on_block(
                piece, offset, std::span<const std::uint8_t>(stream.data() + position, length)));
        }
        if (!pm.has_piece(piece)) {
            throw std::logic_error("test setup: a held piece did not verify");
        }
    }
    return pm;
}

struct World {
    World(const std::string& name, std::int64_t piece_length, std::int64_t total,
          mt::SessionSettings settings, const std::vector<std::size_t>& held = {})
        : dir(name),
          stream(support::pattern(static_cast<std::size_t>(total))),
          meta(make_meta(stream, piece_length)),
          session(make_pieces(meta, dir.path(), stream, held), settings, 1234) {}

    support::TempDir dir;
    Bytes stream;
    mt::Metainfo meta;
    mt::Session session;
};

mt::SessionSettings plain_settings() {
    mt::SessionSettings s;
    s.picker = mt::PickerSettings{0, 0, 3};  // rarest first from the start, no endgame
    return s;
}

// Six pieces of two blocks. Three pieces of 4, 4 and 2 blocks. One piece of two blocks.
constexpr std::int64_t six_piece_length = 32768;
constexpr std::int64_t six_total = 196608;
constexpr std::int64_t uneven_piece_length = 65536;
constexpr std::int64_t uneven_total = 163840;

// What PieceManager would see: the peer sends a message, its state changes, the session hears.
void deliver(World& w, mt::PeerHandle handle, FakeLink& link, const mt::Message& message,
             std::int64_t now = 0) {
    REQUIRE(link.state_mut().on_message(message).ok);
    w.session.on_message(handle, message, now);
}

std::vector<std::uint32_t> counts_of(const mt::Availability& a) {
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < a.piece_count(); ++i) {
        out.push_back(a.count(i));
    }
    return out;
}

using Strings = std::vector<std::string>;
using Counts = std::vector<std::uint32_t>;

// Records the session's reports, and whether the link was already closed when a ban came.
class FakeObserver final : public mt::SessionObserver {
public:
    struct Ban {
        mt::PeerHandle peer = 0;
        std::int64_t until = 0;
        bool link_already_closed = false;
    };

    void ban_peer(mt::PeerHandle peer, std::int64_t until_ms) override {
        bans.push_back(Ban{peer, until_ms, watch != nullptr && watch->closed});
    }
    void download_complete() override { ++completed; }

    std::vector<Ban> bans;
    int completed = 0;
    const FakeLink* watch = nullptr;
};

// The CORRECT bytes of one block of the torrent, as a message. The bytes live in w.stream.
mt::Message block_message(const World& w, std::uint32_t piece, std::uint32_t begin,
                          std::uint32_t length) {
    const std::size_t position = static_cast<std::size_t>(w.meta.piece_length) * piece + begin;
    return mt::Message{mt::PieceMessage{
        piece, begin, std::span<const std::uint8_t>(w.stream.data() + position, length)}};
}

std::size_t count_starting(const std::vector<std::string>& calls, std::string_view prefix) {
    return static_cast<std::size_t>(std::count_if(
        calls.begin(), calls.end(),
        [prefix](const std::string& call) { return call.rfind(prefix, 0) == 0; }));
}

}  // namespace

TEST_CASE("exercise 1 (a): a handshake sends our bitfield first, when we have pieces",
          "[engine][session]") {
    World w("session_bitfield", six_piece_length, six_total, plain_settings(), {0, 5});
    FakeLink link(6);

    const mt::PeerHandle h = w.session.on_handshake(link, 0);

    REQUIRE(h != 0);
    REQUIRE(w.session.peer_count() == 1);
    REQUIRE(link.calls == Strings{"bitfield 84"});  // pieces 0 and 5: 1000 0100
}

TEST_CASE("exercise 1 (b): with nothing to share, no bitfield is sent", "[engine][session]") {
    World w("session_empty", six_piece_length, six_total, plain_settings());
    FakeLink link(6);

    REQUIRE(w.session.on_handshake(link, 0) != 0);

    REQUIRE(link.calls.empty());
}

TEST_CASE("exercise 1 (c): pieces already in state() at the handshake are counted at once",
          "[engine][session]") {
    World w("session_prefilled", six_piece_length, six_total, plain_settings());
    FakeLink link(6);
    const Bytes all = from_hex("FC");
    REQUIRE(link.state_mut().on_message(mt::Message{mt::BitfieldMessage{all}}).ok);

    REQUIRE(w.session.on_handshake(link, 0) != 0);

    REQUIRE(counts_of(w.session.availability()) == Counts{1, 1, 1, 1, 1, 1});
    REQUIRE(link.calls == Strings{"interested"});
}

TEST_CASE("exercise 1 (c): a bitfield that arrives afterwards is counted when it arrives",
          "[engine][session]") {
    World w("session_late_bitfield", six_piece_length, six_total, plain_settings());
    FakeLink link(6);
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    REQUIRE(counts_of(w.session.availability()) == Counts{0, 0, 0, 0, 0, 0});

    const Bytes bits = from_hex("A8");  // pieces 0, 2 and 4
    deliver(w, h, link, mt::Message{mt::BitfieldMessage{bits}});

    REQUIRE(counts_of(w.session.availability()) == Counts{1, 0, 1, 0, 1, 0});
    REQUIRE(link.calls == Strings{"interested"});
}

TEST_CASE("exercise 2: the counts follow what each peer was counted for", "[engine][session]") {
    World w("session_counts", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    FakeLink b(6);
    const Bytes all = from_hex("FC");
    const Bytes only_zero = from_hex("80");

    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const mt::PeerHandle hb = w.session.on_handshake(b, 0);

    deliver(w, hb, b, mt::Message{mt::BitfieldMessage{only_zero}});
    REQUIRE(counts_of(w.session.availability()) == Counts{1, 0, 0, 0, 0, 0});

    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    REQUIRE(counts_of(w.session.availability()) == Counts{2, 1, 1, 1, 1, 1});

    // The same have twice, for a piece already counted: it must not be counted again.
    deliver(w, ha, a, mt::Message{mt::Have{1}});
    deliver(w, ha, a, mt::Message{mt::Have{1}});
    REQUIRE(counts_of(w.session.availability()) == Counts{2, 1, 1, 1, 1, 1});

    deliver(w, hb, b, mt::Message{mt::Have{3}});  // new for B
    deliver(w, hb, b, mt::Message{mt::Have{3}});  // and again
    REQUIRE(counts_of(w.session.availability()) == Counts{2, 1, 1, 2, 1, 1});

    w.session.on_closed(ha, 10);  // A leaves: only what A was counted for goes
    REQUIRE(counts_of(w.session.availability()) == Counts{1, 0, 0, 1, 0, 0});
    REQUIRE(w.session.peer_count() == 1);

    w.session.on_closed(ha, 11);  // a second report changes nothing
    REQUIRE(counts_of(w.session.availability()) == Counts{1, 0, 0, 1, 0, 0});

    w.session.on_closed(hb, 12);
    REQUIRE(counts_of(w.session.availability()) == Counts{0, 0, 0, 0, 0, 0});
    REQUIRE(w.session.peer_count() == 0);
    REQUIRE_FALSE(w.session.failed());
}

TEST_CASE("exercise 3: interested exactly when the peer has a piece we lack", "[engine][session]") {
    SECTION("(a) the peer has everything and we have nothing") {
        World w("session_interest_a", six_piece_length, six_total, plain_settings());
        FakeLink link(6);
        const mt::PeerHandle h = w.session.on_handshake(link, 0);
        const Bytes all = from_hex("FC");

        deliver(w, h, link, mt::Message{mt::BitfieldMessage{all}});

        REQUIRE(link.calls == Strings{"interested"});
    }
    SECTION("(b) the peer has only what we have, then announces something new") {
        World w("session_interest_b", six_piece_length, six_total, plain_settings(), {0, 5});
        FakeLink link(6);
        const mt::PeerHandle h = w.session.on_handshake(link, 0);
        const Bytes same = from_hex("84");

        deliver(w, h, link, mt::Message{mt::BitfieldMessage{same}});
        REQUIRE(link.calls == Strings{"bitfield 84"});  // nothing to ask for

        deliver(w, h, link, mt::Message{mt::Have{1}});  // a piece we lack
        REQUIRE(link.calls == Strings{"bitfield 84", "interested"});

        deliver(w, h, link, mt::Message{mt::Have{2}});  // already interested: nothing more
        REQUIRE(link.calls == Strings{"bitfield 84", "interested"});
    }
    SECTION("a have for a piece we already hold says nothing") {
        World w("session_interest_held", six_piece_length, six_total, plain_settings(), {0});
        FakeLink link(6);
        const mt::PeerHandle h = w.session.on_handshake(link, 0);
        const Bytes zero = from_hex("80");

        deliver(w, h, link, mt::Message{mt::BitfieldMessage{zero}});
        deliver(w, h, link, mt::Message{mt::Have{0}});

        REQUIRE(link.calls == Strings{"bitfield 80"});
    }
}

TEST_CASE("an unchoke makes the session fill the pipeline", "[engine][session]") {
    World w("session_unchoke", six_piece_length, six_total, plain_settings());
    FakeLink link(6);
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    const Bytes all = from_hex("FC");

    deliver(w, h, link, mt::Message{mt::BitfieldMessage{all}});
    REQUIRE(link.requests.empty());  // interested, but still choked

    deliver(w, h, link, mt::Message{mt::Unchoke{}});

    // The default depth for a peer we know nothing about is 4 blocks: two pieces of two.
    REQUIRE(link.requests.size() == 4);
    REQUIRE(w.session.tracker().in_flight(h) == 4);
    REQUIRE(link.requests[0].piece == link.requests[1].piece);
    REQUIRE(link.requests[2].piece == link.requests[3].piece);
    REQUIRE(link.requests[0].piece != link.requests[2].piece);
    REQUIRE(link.requests[0].begin == 0);
    REQUIRE(link.requests[1].begin == 16384);
    REQUIRE(link.requests[2].begin == 0);
    REQUIRE(link.requests[3].begin == 16384);
    for (const auto& r : link.requests) {
        REQUIRE(r.length == 16384);
        REQUIRE(w.session.tracker().asked(
            h, mt::BlockKey{r.piece, static_cast<std::uint32_t>(r.begin / block)}));
    }
    REQUIRE(w.session.tracker().consistent());
}

TEST_CASE("a request is recorded in the tracker BEFORE it is sent", "[engine][session]") {
    World w("session_order", six_piece_length, six_total, plain_settings());
    FakeLink link(6);
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    const Bytes all = from_hex("FC");

    std::vector<bool> known_when_sent;
    link.on_request = [&](std::uint32_t p, std::uint32_t b) {
        known_when_sent.push_back(
            w.session.tracker().asked(h, mt::BlockKey{p, static_cast<std::uint32_t>(b / block)}));
    };

    deliver(w, h, link, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, h, link, mt::Message{mt::Unchoke{}});

    REQUIRE(known_when_sent == std::vector<bool>(4, true));
}

TEST_CASE("exercise 4: two in flight, depth six: the picker's four blocks go out in order",
          "[engine][session]") {
    mt::SessionSettings settings = plain_settings();
    settings.min_pipeline = 6;
    World w("session_depth_six", uneven_piece_length, uneven_total, settings);  // pieces of 4, 4, 2 blocks
    FakeLink link(3);
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    const Bytes only_last = from_hex("20");  // piece 2, the short one

    deliver(w, h, link, mt::Message{mt::BitfieldMessage{only_last}});
    deliver(w, h, link, mt::Message{mt::Unchoke{}});
    REQUIRE(link.requests.size() == 2);  // the only blocks this peer can give us
    REQUIRE(w.session.tracker().in_flight(h) == 2);

    deliver(w, h, link, mt::Message{mt::Have{0}});  // 2 of 6 in flight: below the low-water mark

    REQUIRE(link.requests.size() == 6);
    REQUIRE(link.requests[2] == FakeLink::SentRequest{0, 0, 16384});
    REQUIRE(link.requests[3] == FakeLink::SentRequest{0, 16384, 16384});
    REQUIRE(link.requests[4] == FakeLink::SentRequest{0, 32768, 16384});
    REQUIRE(link.requests[5] == FakeLink::SentRequest{0, 49152, 16384});
    REQUIRE(w.session.tracker().in_flight(h) == 6);

    // A full pipeline is left alone: a new piece alone does not trigger more requests.
    deliver(w, h, link, mt::Message{mt::Have{1}});
    REQUIRE(link.requests.size() == 6);
    REQUIRE(w.session.tracker().in_flight(h) == 6);
}

TEST_CASE("exercise 4: a refused send is taken back, and the rest are never recorded",
          "[engine][session]") {
    mt::SessionSettings settings = plain_settings();
    settings.min_pipeline = 6;
    World w("session_refused", uneven_piece_length, uneven_total, settings);
    FakeLink link(3);
    link.max_requests = 2;  // the peer "chokes us" after two requests
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    const Bytes only_first = from_hex("80");

    deliver(w, h, link, mt::Message{mt::BitfieldMessage{only_first}});
    deliver(w, h, link, mt::Message{mt::Unchoke{}});

    REQUIRE(link.requests.size() == 2);
    REQUIRE(w.session.tracker().in_flight(h) == 2);
    REQUIRE(w.session.tracker().is_requested(mt::BlockKey{0, 0}));
    REQUIRE(w.session.tracker().is_requested(mt::BlockKey{0, 1}));
    REQUIRE_FALSE(w.session.tracker().is_requested(mt::BlockKey{0, 2}));  // refused: taken back
    REQUIRE_FALSE(w.session.tracker().is_requested(mt::BlockKey{0, 3}));  // never added
    REQUIRE(w.session.tracker().consistent());
    REQUIRE_FALSE(w.session.failed());
}

TEST_CASE("a choke frees the requests, and the next unchoke asks again", "[engine][session]") {
    World w("session_choke", six_piece_length, six_total, plain_settings());
    FakeLink link(6);
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    const Bytes all = from_hex("FC");

    deliver(w, h, link, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, h, link, mt::Message{mt::Unchoke{}});
    REQUIRE(w.session.tracker().in_flight(h) == 4);
    const std::vector<FakeLink::SentRequest> first_round = link.requests;

    deliver(w, h, link, mt::Message{mt::Choke{}}, 100);
    REQUIRE(w.session.tracker().in_flight(h) == 0);
    for (const auto& r : first_round) {
        REQUIRE_FALSE(w.session.tracker().is_requested(
            mt::BlockKey{r.piece, static_cast<std::uint32_t>(r.begin / block)}));
    }
    REQUIRE(link.requests.size() == 4);  // nothing is sent to a peer that is choking us

    deliver(w, h, link, mt::Message{mt::Unchoke{}}, 200);
    REQUIRE(link.requests.size() == 8);
    REQUIRE(w.session.tracker().in_flight(h) == 4);
    REQUIRE(w.session.tracker().consistent());
}

TEST_CASE("exercise 5: a close frees its requests, and endgame copies need the raised limit",
          "[engine][session]") {
    mt::SessionSettings settings = plain_settings();
    settings.picker = mt::PickerSettings{0, 20, 3};  // endgame on
    World w("session_endgame_close", 32768, 32768, settings);  // one piece of two blocks
    FakeLink p(1);
    FakeLink q(1);
    const Bytes has_it = from_hex("80");

    const mt::PeerHandle hp = w.session.on_handshake(p, 0);
    deliver(w, hp, p, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, hp, p, mt::Message{mt::Unchoke{}});
    REQUIRE(p.requests.size() == 2);  // both blocks: nothing is left to ask for first time

    const mt::PeerHandle hq = w.session.on_handshake(q, 0);
    deliver(w, hq, q, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, hq, q, mt::Message{mt::Unchoke{}});

    // Endgame: Q is asked to help with the same two blocks, which the tracker only allows
    // because the session raised its copy limit.
    REQUIRE(q.requests == std::vector<FakeLink::SentRequest>{{0, 0, 16384}, {0, 16384, 16384}});
    REQUIRE(w.session.tracker().copy_count(mt::BlockKey{0, 0}) == 2);
    REQUIRE(w.session.tracker().copy_count(mt::BlockKey{0, 1}) == 2);

    w.session.on_closed(hp, 100);

    REQUIRE(w.session.peer_count() == 1);
    REQUIRE(w.session.tracker().in_flight(hp) == 0);
    REQUIRE(w.session.tracker().in_flight(hq) == 2);
    REQUIRE(w.session.tracker().copy_count(mt::BlockKey{0, 0}) == 1);  // Q's copy stays
    REQUIRE(w.session.tracker().is_requested(mt::BlockKey{0, 1}));
    REQUIRE(w.session.availability().count(0) == 1);
    REQUIRE(w.session.tracker().consistent());
}

TEST_CASE("an exception from a link becomes a failure, and the session stops", "[engine][session]") {
    World w("session_failure", six_piece_length, six_total, plain_settings());
    FakeLink link(6);
    link.throw_on_interested = true;
    const mt::PeerHandle h = w.session.on_handshake(link, 0);
    const Bytes all = from_hex("FC");
    const mt::Message message{mt::BitfieldMessage{all}};
    REQUIRE(link.state_mut().on_message(message).ok);

    REQUIRE_NOTHROW(w.session.on_message(h, message, 0));  // the link throws inside

    REQUIRE(w.session.failed());
    REQUIRE(w.session.failure().find("the link broke") != std::string::npos);

    FakeLink another(6);
    REQUIRE(w.session.on_handshake(another, 0) == 0);  // nothing new is accepted
    REQUIRE(another.calls.empty());
    REQUIRE_NOTHROW(w.session.on_message(h, mt::Message{mt::Unchoke{}}, 0));
    REQUIRE_NOTHROW(w.session.on_closed(h, 0));
}

TEST_CASE("a link for another torrent is a programming error", "[engine][session]") {
    World w("session_wrong_link", six_piece_length, six_total, plain_settings());
    FakeLink wrong(3);

    REQUIRE_THROWS_AS(w.session.on_handshake(wrong, 0), std::invalid_argument);
    REQUIRE(w.session.peer_count() == 0);
    REQUIRE_FALSE(w.session.failed());
}

TEST_CASE("messages and closes for a peer that is not registered are ignored", "[engine][session]") {
    World w("session_unknown", six_piece_length, six_total, plain_settings());

    REQUIRE_NOTHROW(w.session.on_message(42, mt::Message{mt::Unchoke{}}, 0));
    REQUIRE_NOTHROW(w.session.on_closed(42, 0));

    REQUIRE(w.session.peer_count() == 0);
    REQUIRE_FALSE(w.session.failed());
}

TEST_CASE("the pipeline depth follows the rate, within limits", "[engine][session]") {
    const mt::SessionSettings s;  // 4 .. 250 blocks, 2 seconds

    REQUIRE(mt::pipeline_depth(0, s) == 4);                  // no measurement: the minimum
    REQUIRE(mt::pipeline_depth(1'000'000, s) == 123);        // exercise 2: P1
    REQUIRE(mt::pipeline_depth(100'000, s) == 13);           // exercise 2: P2
    REQUIRE(mt::pipeline_depth(16'384, s) == 4);             // 2 blocks wanted: raised to 4
    REQUIRE(mt::pipeline_depth(32'768, s) == 4);             // exactly 4
    REQUIRE(mt::pipeline_depth(32'769, s) == 5);             // one byte more: one block more
    REQUIRE(mt::pipeline_depth(2'048'000, s) == 250);        // exactly the cap
    REQUIRE(mt::pipeline_depth(std::numeric_limits<std::uint64_t>::max(), s) == 250);  // no overflow
}

TEST_CASE("settings that cannot work are a programming error", "[engine][session]") {
    const auto make = [](auto change) {
        mt::SessionSettings s;
        change(s);
        return s;
    };

    REQUIRE_NOTHROW(World("session_ok", 32768, 32768, mt::SessionSettings{}));
    REQUIRE_THROWS_AS(World("session_bad1", 32768, 32768, make([](auto& s) { s.min_pipeline = 0; })),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(World("session_bad2", 32768, 32768,
                            make([](auto& s) { s.min_pipeline = 10; s.max_pipeline = 9; })),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(World("session_bad3", 32768, 32768, make([](auto& s) { s.pipeline_seconds = 0; })),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(World("session_bad4", 32768, 32768,
                            make([](auto& s) { s.refill_below_percent = 0; })),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(World("session_bad5", 32768, 32768,
                            make([](auto& s) { s.refill_below_percent = 101; })),
                      std::invalid_argument);
    REQUIRE_THROWS_AS(World("session_bad6", 32768, 32768,
                            make([](auto& s) { s.max_pipeline = 1'000'000; })),
                      std::invalid_argument);
}



// ---------------------------------------------------------------------------
// 9.3b: blocks, verification, cancels, ticks, snubs and completion
// ---------------------------------------------------------------------------

TEST_CASE("a verified piece is announced to the peers that lack it", "[engine][session]") {
    World w("session_have_broadcast", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    FakeLink b(6);
    const Bytes all = from_hex("FC");
    const Bytes none = from_hex("00");

    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const mt::PeerHandle hb = w.session.on_handshake(b, 0);
    deliver(w, hb, b, mt::Message{mt::BitfieldMessage{none}});
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    REQUIRE(a.requests.size() == 4);
    const std::uint32_t piece = a.requests[0].piece;
    REQUIRE(a.requests[1].piece == piece);

    deliver(w, ha, a, block_message(w, piece, 0, 16384), 100);
    REQUIRE_FALSE(w.session.pieces().has_piece(piece));
    REQUIRE(b.calls.empty());

    deliver(w, ha, a, block_message(w, piece, 16384, 16384), 200);
    REQUIRE(w.session.pieces().has_piece(piece));
    REQUIRE(b.calls == Strings{"have " + std::to_string(piece)});
    REQUIRE(count_starting(a.calls, "have") == 0);  // A has it already
    REQUIRE(w.session.consistent());
}

TEST_CASE("a duplicate is cancelled only after the block is stored, and completion drops seeds",
          "[engine][session]") {
    mt::SessionSettings settings = plain_settings();
    settings.picker = mt::PickerSettings{0, 20, 3};  // endgame on
    World w("session_cancel_order", 32768, 32768, settings);
    FakeLink p(1);
    FakeLink q(1);
    FakeObserver observer;
    w.session.set_observer(&observer);
    const Bytes has_it = from_hex("80");

    const mt::PeerHandle hp = w.session.on_handshake(p, 0);
    deliver(w, hp, p, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, hp, p, mt::Message{mt::Unchoke{}});
    const mt::PeerHandle hq = w.session.on_handshake(q, 0);
    deliver(w, hq, q, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, hq, q, mt::Message{mt::Unchoke{}});
    REQUIRE(p.requests.size() == 2);
    REQUIRE(q.requests.size() == 2);  // endgame: the same two blocks

    bool stored_when_cancelled = false;
    q.on_cancel = [&](std::uint32_t piece, std::uint32_t begin) {
        stored_when_cancelled =
            w.session.pieces().block_received(piece, static_cast<std::size_t>(begin / 16384));
    };

    deliver(w, hp, p, block_message(w, 0, 0, 16384), 100);
    REQUIRE(stored_when_cancelled);
    REQUIRE(q.calls.back() == "cancel 0 0 16384");

    deliver(w, hp, p, block_message(w, 0, 16384, 16384), 200);
    REQUIRE(w.session.pieces().complete());
    REQUIRE(observer.completed == 1);
    REQUIRE(p.closed);  // two seeds have nothing to exchange
    REQUIRE(q.closed);
    REQUIRE(w.session.peer_count() == 0);
    REQUIRE(observer.bans.size() == 2);
    REQUIRE(observer.bans[0].until == 200 + 600'000);
}

TEST_CASE("a block just after a choke is kept; one nobody asked for is not", "[engine][session]") {
    World w("session_late", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    REQUIRE(a.requests.size() == 4);
    const FakeLink::SentRequest first = a.requests[0];

    deliver(w, ha, a, mt::Message{mt::Choke{}}, 100);
    REQUIRE(w.session.tracker().in_flight(ha) == 0);

    deliver(w, ha, a, block_message(w, first.piece, first.begin, first.length), 150);
    REQUIRE(w.session.pieces().block_received(first.piece, first.begin / 16384));
    REQUIRE(w.session.unsolicited(ha) == 0);

    std::uint32_t other = 0;
    for (std::uint32_t p = 0; p < 6; ++p) {
        const bool asked = std::any_of(a.requests.begin(), a.requests.end(),
                                       [p](const auto& r) { return r.piece == p; });
        if (!asked) {
            other = p;
            break;
        }
    }
    deliver(w, ha, a, block_message(w, other, 0, 16384), 200);

    REQUIRE(w.session.unsolicited(ha) == 1);
    REQUIRE_FALSE(w.session.pieces().block_received(other, 0));
    REQUIRE(w.session.consistent());
}

TEST_CASE("a peer that keeps sending blocks we did not ask for is banned, then closed",
          "[engine][session]") {
    mt::SessionSettings settings = plain_settings();
    settings.unsolicited_limit = 3;
    World w("session_unsolicited", six_piece_length, six_total, settings);
    FakeLink a(6);
    FakeObserver observer;
    observer.watch = &a;
    w.session.set_observer(&observer);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});  // choked: nothing is requested

    for (int i = 0; i < 3; ++i) {
        REQUIRE_FALSE(a.closed);
        deliver(w, ha, a, block_message(w, 0, 0, 16384), 1000 + i);
    }

    REQUIRE(a.closed);
    REQUIRE(w.session.peer_count() == 0);
    REQUIRE(observer.bans.size() == 1);
    REQUIRE(observer.bans[0].until == 1002 + 3'600'000);
    REQUIRE_FALSE(observer.bans[0].link_already_closed);  // announced BEFORE the close
    REQUIRE(a.calls.back() == "close: it keeps sending blocks we did not ask for");
}

TEST_CASE("a misaligned or wrong-sized block is ignored and leaves the request open",
          "[engine][session]") {
    World w("session_malformed", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    const FakeLink::SentRequest r = a.requests[0];
    const Bytes junk(100, 0x42);

    deliver(w, ha, a, mt::Message{mt::PieceMessage{r.piece, r.begin + 100, junk}});
    REQUIRE(w.session.unsolicited(ha) == 1);
    deliver(w, ha, a, mt::Message{mt::PieceMessage{r.piece, r.begin, junk}});  // 100, not 16384
    REQUIRE(w.session.unsolicited(ha) == 2);

    REQUIRE(w.session.tracker().asked(
        ha, mt::BlockKey{r.piece, static_cast<std::uint32_t>(r.begin / 16384)}));
    REQUIRE(w.session.tracker().in_flight(ha) == 4);
    REQUIRE_FALSE(w.session.failed());
}

TEST_CASE("the sole sender of a failed piece is banned and dropped at once", "[engine][session]") {
    World w("session_failed_sole", 32768, 32768, plain_settings());  // one piece, two blocks
    FakeLink a(1);
    FakeObserver observer;
    observer.watch = &a;
    w.session.set_observer(&observer);
    const Bytes has_it = from_hex("80");
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    REQUIRE(a.requests.size() == 2);

    const Bytes junk(16384, 0x55);
    deliver(w, ha, a, block_message(w, 0, 0, 16384), 100);
    deliver(w, ha, a, mt::Message{mt::PieceMessage{0, 16384, junk}}, 200);

    REQUIRE_FALSE(w.session.pieces().has_piece(0));
    REQUIRE_FALSE(w.session.pieces().block_received(0, 0));  // the piece starts over
    REQUIRE(a.closed);
    REQUIRE(observer.bans.size() == 1);
    REQUIRE(observer.bans[0].until == 200 + 3'600'000);
    REQUIRE_FALSE(observer.bans[0].link_already_closed);
}

TEST_CASE("two senders of a failed piece share the blame and stay connected", "[engine][session]") {
    World w("session_failed_shared", 32768, 32768, plain_settings());
    FakeLink a(1);
    FakeLink b(1);
    a.max_requests = 1;  // A is asked for block 0 only; B then gets block 1
    const Bytes has_it = from_hex("80");

    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    const mt::PeerHandle hb = w.session.on_handshake(b, 0);
    deliver(w, hb, b, mt::Message{mt::BitfieldMessage{has_it}});
    deliver(w, hb, b, mt::Message{mt::Unchoke{}});
    REQUIRE(a.requests.size() == 1);
    REQUIRE(b.requests.size() == 1);

    const Bytes junk(16384, 0x55);
    deliver(w, ha, a, block_message(w, 0, 0, 16384), 100);
    deliver(w, hb, b, mt::Message{mt::PieceMessage{0, 16384, junk}}, 200);

    REQUIRE_FALSE(w.session.pieces().has_piece(0));
    REQUIRE(w.session.peer_count() == 2);
    REQUIRE(w.session.blame(ha) == 0.5);
    REQUIRE(w.session.blame(hb) == 0.5);
    REQUIRE_FALSE(a.closed);
    REQUIRE_FALSE(b.closed);
}

TEST_CASE("the download rate is a sum over a window of whole seconds", "[engine][session]") {
    World w("session_rate", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    const std::vector<FakeLink::SentRequest> first_four = a.requests;
    REQUIRE(first_four.size() == 4);
    REQUIRE(w.session.download_rate(ha, 0) == 0);

    for (const auto& r : first_four) {
        deliver(w, ha, a, block_message(w, r.piece, r.begin, r.length), 1000);
    }

    REQUIRE(w.session.download_rate(ha, 1500) == 4 * 16384 / 5);  // 13107
    REQUIRE(w.session.download_rate(ha, 5999) == 4 * 16384 / 5);  // second 5: still inside
    REQUIRE(w.session.download_rate(ha, 6000) == 0);              // second 6: the sample left
    REQUIRE(w.session.download_rate(99, 1500) == 0);              // unknown peer
    REQUIRE(w.session.consistent());
}

TEST_CASE("a tick cancels and re-asks requests that were never answered", "[engine][session]") {
    World w("session_tick_expire", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});
    REQUIRE(a.requests.size() == 4);

    w.session.tick(29999);
    REQUIRE(count_starting(a.calls, "cancel") == 0);

    w.session.tick(30000);
    REQUIRE(count_starting(a.calls, "cancel") == 4);
    REQUIRE(a.requests.size() == 8);  // the same blocks are free again: the pipeline is refilled
    REQUIRE(w.session.tracker().in_flight(ha) == 4);
    REQUIRE_FALSE(a.closed);
    REQUIRE(w.session.consistent());
}

TEST_CASE("a peer that never delivers is dropped as a snub", "[engine][session]") {
    World w("session_snub", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    FakeObserver observer;
    observer.watch = &a;
    w.session.set_observer(&observer);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});
    deliver(w, ha, a, mt::Message{mt::Unchoke{}});

    w.session.tick(30000);  // requests expire and are asked again: the waiting goes on
    REQUIRE_FALSE(a.closed);
    w.session.tick(59999);
    REQUIRE_FALSE(a.closed);

    w.session.tick(60000);

    REQUIRE(a.closed);
    REQUIRE(w.session.peer_count() == 0);
    REQUIRE(observer.bans.size() == 1);
    REQUIRE(observer.bans[0].until == 60000 + 600'000);
    REQUIRE_FALSE(observer.bans[0].link_already_closed);
    REQUIRE(a.calls.back() == "close: it stopped delivering");
    REQUIRE(w.session.tracker().total_in_flight() == 0);
}

TEST_CASE("a quiet connection gets a keep-alive after a minute without writes", "[engine][session]") {
    World w("session_keepalive", six_piece_length, six_total, plain_settings());
    FakeLink a(6);
    const mt::PeerHandle ha = w.session.on_handshake(a, 0);
    const Bytes all = from_hex("FC");
    deliver(w, ha, a, mt::Message{mt::BitfieldMessage{all}});  // we say "interested" at 0

    w.session.tick(59999);
    REQUIRE(count_starting(a.calls, "keep-alive") == 0);

    w.session.tick(60000);
    REQUIRE(count_starting(a.calls, "keep-alive") == 1);

    w.session.tick(60001);  // that keep-alive was a write
    REQUIRE(count_starting(a.calls, "keep-alive") == 1);
    w.session.tick(120000);
    REQUIRE(count_starting(a.calls, "keep-alive") == 2);
    REQUIRE_FALSE(a.closed);
}