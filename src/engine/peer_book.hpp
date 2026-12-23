#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "tracker/response.hpp"  // Peer: an IPv4 address and a port

namespace mt {

struct BookSettings {
    // After the n-th failure in a row an address waits min(cap, base * 2^(n-1)).
    std::int64_t backoff_base_ms = 30'000;
    std::int64_t backoff_cap_ms = 1'800'000;

    // live + connecting never exceeds max_connections; connecting never exceeds max_half_open.
    std::size_t max_connections = 50;
    std::size_t max_half_open = 10;

    // The most addresses the book remembers: a hostile tracker cannot make it grow further.
    std::size_t max_addresses = 2000;

    // A connection that lasted at least this long was useful: its failures are forgiven.
    std::int64_t min_useful_session_ms = 60'000;
};

// How long an address waits after `failures` failures in a row. 0 for no failure.
// The wait doubles each time and never exceeds the cap, whatever the count.
[[nodiscard]] std::int64_t backoff_delay_ms(const BookSettings& settings, int failures) noexcept;

// Which addresses we know, which to dial next, and which to leave alone for now.
//
// LIFECYCLE of an address:  idle -> take_candidates() -> connecting
//     connecting -> connected()  -> connected  -> closed() -> idle
//     connecting -> failed()     -> idle (and it waits)
// Time is a number of milliseconds passed in by the caller (a monotonic clock).
// All functions that report a transition return false, and change nothing, if the
// address is unknown or not in the state the transition needs.
class PeerBook {
public:
    // Throws std::invalid_argument for settings that cannot work.
    explicit PeerBook(BookSettings settings = {});

    // Remembers the addresses we do not know yet and returns how many were new. When the
    // book is full, a newcomer is admitted only by evicting an idle, unbanned address that
    // has failed at least once (the most failures first, then the oldest). If there is no
    // such address, the newcomer is dropped.
    std::size_t add(const std::vector<Peer>& peers, std::int64_t now_ms);

    // Up to as many addresses as the budgets allow, all marked "connecting". Never an
    // address that is connecting or connected, banned, known to be ourselves, or still
    // waiting after a failure. Never-tried addresses come first, then the one tried
    // longest ago.
    std::vector<Peer> take_candidates(std::int64_t now_ms);

    // The handshake succeeded.
    bool connected(const Peer& peer, std::int64_t now_ms);

    // The connect or the handshake failed: one more failure, and the address waits.
    bool failed(const Peer& peer, std::int64_t now_ms);

    // A connected peer went away. A session of at least min_useful_session_ms clears the
    // failures; a shorter one counts as a failure.
    bool closed(const Peer& peer, std::int64_t now_ms);

    // Leaves the address alone until `until_ms`. The ban never shortens an earlier one.
    bool ban(const Peer& peer, std::int64_t until_ms);

    // The handshake showed that this address is us: never dial it again. Also releases a
    // connecting or connected slot.
    bool mark_self(const Peer& peer);

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] std::size_t live() const;       // connected
    [[nodiscard]] std::size_t half_open() const;  // connecting
    [[nodiscard]] bool known(const Peer& peer) const;
    [[nodiscard]] std::optional<int> failures(const Peer& peer) const;
    [[nodiscard]] std::optional<std::int64_t> eligible_at(const Peer& peer) const;

private:
    enum class State { idle, connecting, connected };

    struct Entry {
        State state = State::idle;
        int failures = 0;
        std::int64_t last_attempt_ms = -1;  // -1: never tried
        std::int64_t eligible_ms = 0;       // not before this time
        std::int64_t banned_until_ms = 0;
        std::int64_t connected_since_ms = 0;
        std::uint64_t seq = 0;              // the order in which addresses were added
        bool self = false;
    };

    using Key = std::pair<std::string, std::uint16_t>;
    using Entries = std::map<Key, Entry>;

    [[nodiscard]] Entry* find(const Peer& peer);
    [[nodiscard]] const Entry* find(const Peer& peer) const;
    [[nodiscard]] std::size_t count(State state) const;
    void record_failure(Entry& entry, std::int64_t now_ms) const;
    bool evict_one(std::int64_t now_ms);

    BookSettings settings_;
    Entries entries_;
    std::uint64_t next_seq_ = 0;
};

}  // namespace mt