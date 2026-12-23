#include "engine/peer_book.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace mt {

std::int64_t backoff_delay_ms(const BookSettings& settings, int failures) noexcept {
    if (failures <= 0) {
        return 0;
    }
    // Doubling one step at a time, and stopping at the cap, cannot overflow: a value
    // above half the cap jumps straight to the cap instead of being doubled.
    std::int64_t wait = settings.backoff_base_ms;
    for (int i = 1; i < failures && wait < settings.backoff_cap_ms; ++i) {
        wait = (wait > settings.backoff_cap_ms / 2) ? settings.backoff_cap_ms : wait * 2;
    }
    return std::min(wait, settings.backoff_cap_ms);
}

PeerBook::PeerBook(BookSettings settings) : settings_(settings) {
    if (settings_.backoff_base_ms <= 0 || settings_.backoff_cap_ms < settings_.backoff_base_ms ||
        settings_.max_connections == 0 || settings_.max_half_open == 0 ||
        settings_.max_addresses == 0 || settings_.min_useful_session_ms < 0) {
        throw std::invalid_argument("invalid peer book settings");
    }
}

PeerBook::Entry* PeerBook::find(const Peer& peer) {
    const auto it = entries_.find(Key{peer.ip, peer.port});
    return it == entries_.end() ? nullptr : &it->second;
}

const PeerBook::Entry* PeerBook::find(const Peer& peer) const {
    const auto it = entries_.find(Key{peer.ip, peer.port});
    return it == entries_.end() ? nullptr : &it->second;
}

std::size_t PeerBook::count(State state) const {
    std::size_t n = 0;
    for (const auto& item : entries_) {
        if (item.second.state == state) {
            ++n;
        }
    }
    return n;
}

std::size_t PeerBook::live() const {
    return count(State::connected);
}

std::size_t PeerBook::half_open() const {
    return count(State::connecting);
}

bool PeerBook::known(const Peer& peer) const {
    return find(peer) != nullptr;
}

std::optional<int> PeerBook::failures(const Peer& peer) const {
    const Entry* entry = find(peer);
    if (entry == nullptr) {
        return std::nullopt;
    }
    return entry->failures;
}

std::optional<std::int64_t> PeerBook::eligible_at(const Peer& peer) const {
    const Entry* entry = find(peer);
    if (entry == nullptr) {
        return std::nullopt;
    }
    return entry->eligible_ms;
}

void PeerBook::record_failure(Entry& entry, std::int64_t now_ms) const {
    if (entry.failures < std::numeric_limits<int>::max()) {
        ++entry.failures;
    }
    entry.eligible_ms = now_ms + backoff_delay_ms(settings_, entry.failures);
}

bool PeerBook::evict_one(std::int64_t now_ms) {
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        const Entry& entry = it->second;
        // Only an idle address that has already let us down can be given up. A fresh one
        // is never evicted: otherwise a flood of new addresses would replace the whole book.
        if (entry.state != State::idle || entry.self || entry.banned_until_ms > now_ms ||
            entry.failures == 0) {
            continue;
        }
        if (victim == entries_.end() || entry.failures > victim->second.failures ||
            (entry.failures == victim->second.failures && entry.seq < victim->second.seq)) {
            victim = it;
        }
    }
    if (victim == entries_.end()) {
        return false;
    }
    entries_.erase(victim);
    return true;
}

std::size_t PeerBook::add(const std::vector<Peer>& peers, std::int64_t now_ms) {
    std::size_t added = 0;
    for (const Peer& peer : peers) {
        const Key key{peer.ip, peer.port};
        if (entries_.find(key) != entries_.end()) {
            continue;  // already known: its history stays
        }
        if (entries_.size() >= settings_.max_addresses && !evict_one(now_ms)) {
            continue;  // full, and nothing can be given up
        }
        Entry entry;
        entry.seq = next_seq_++;
        entries_.emplace(key, entry);
        ++added;
    }
    return added;
}

std::vector<Peer> PeerBook::take_candidates(std::int64_t now_ms) {
    std::vector<Peer> result;

    const std::size_t connecting = count(State::connecting);
    const std::size_t in_use = connecting + count(State::connected);
    if (connecting >= settings_.max_half_open || in_use >= settings_.max_connections) {
        return result;
    }
    const std::size_t budget = std::min(settings_.max_half_open - connecting,
                                        settings_.max_connections - in_use);

    std::vector<Entries::iterator> ready;
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        const Entry& entry = it->second;
        if (entry.state != State::idle || entry.self || entry.banned_until_ms > now_ms ||
            entry.eligible_ms > now_ms) {
            continue;
        }
        ready.push_back(it);
    }

    // Never tried (-1) first, then the one tried longest ago, then the order of adding.
    std::sort(ready.begin(), ready.end(),
              [](const Entries::iterator& a, const Entries::iterator& b) {
                  if (a->second.last_attempt_ms != b->second.last_attempt_ms) {
                      return a->second.last_attempt_ms < b->second.last_attempt_ms;
                  }
                  return a->second.seq < b->second.seq;
              });

    for (const Entries::iterator& it : ready) {
        if (result.size() >= budget) {
            break;
        }
        it->second.state = State::connecting;
        it->second.last_attempt_ms = now_ms;
        result.push_back(Peer{it->first.first, it->first.second});
    }
    return result;
}

bool PeerBook::connected(const Peer& peer, std::int64_t now_ms) {
    Entry* entry = find(peer);
    if (entry == nullptr || entry->state != State::connecting) {
        return false;
    }
    entry->state = State::connected;
    entry->connected_since_ms = now_ms;
    return true;
}

bool PeerBook::failed(const Peer& peer, std::int64_t now_ms) {
    Entry* entry = find(peer);
    if (entry == nullptr || entry->state != State::connecting) {
        return false;
    }
    entry->state = State::idle;
    record_failure(*entry, now_ms);
    return true;
}

bool PeerBook::closed(const Peer& peer, std::int64_t now_ms) {
    Entry* entry = find(peer);
    if (entry == nullptr || entry->state != State::connected) {
        return false;
    }
    entry->state = State::idle;
    if (now_ms - entry->connected_since_ms >= settings_.min_useful_session_ms) {
        entry->failures = 0;  // it was a real peer: forgive the past
        entry->eligible_ms = now_ms;
    } else {
        record_failure(*entry, now_ms);  // it hung up at once: do not redial it in a loop
    }
    return true;
}

bool PeerBook::ban(const Peer& peer, std::int64_t until_ms) {
    Entry* entry = find(peer);
    if (entry == nullptr) {
        return false;
    }
    entry->banned_until_ms = std::max(entry->banned_until_ms, until_ms);
    return true;
}

bool PeerBook::mark_self(const Peer& peer) {
    Entry* entry = find(peer);
    if (entry == nullptr) {
        return false;
    }
    entry->self = true;
    entry->state = State::idle;
    return true;
}

}  // namespace mt