#include "engine/request_tracker.hpp"

#include <algorithm>

namespace mt {

void RequestTracker::prune_grace(std::int64_t now_ms) {
    newest_time_ = std::max(newest_time_, now_ms);  // a backwards clock cannot move us back
    // Release times are non-decreasing, so the oldest entries are at the front.
    while (!grace_.empty() && newest_time_ - grace_.front().released_ms >= settings_.grace_ms) {
        grace_.pop_front();
    }
}

void RequestTracker::add_to_grace(TrackedPeer peer, BlockKey key, std::int64_t now_ms) {
    grace_.push_back(Graced{peer, key, std::max(now_ms, newest_time_)});
}

bool RequestTracker::take_from_grace(TrackedPeer peer, BlockKey key) {
    for (auto it = grace_.begin(); it != grace_.end(); ++it) {
        if (it->peer == peer && it->key == key) {
            grace_.erase(it);
            return true;
        }
    }
    return false;
}

void RequestTracker::erase_from_peer(TrackedPeer peer, BlockKey key) {
    const auto it = by_peer_.find(peer);
    if (it == by_peer_.end()) {
        return;
    }
    it->second.erase(key);
    if (it->second.empty()) {
        by_peer_.erase(it);  // never keep an empty container
    }
}

bool RequestTracker::add(TrackedPeer peer, BlockKey key, std::int64_t now_ms) {
    newest_time_ = std::max(newest_time_, now_ms);

    auto block_it = by_block_.find(key);
    if (block_it != by_block_.end()) {
        const std::vector<Copy>& copies = block_it->second;
        if (copies.size() >= settings_.max_copies) {
            return false;  // enough peers have been asked already
        }
        for (const Copy& copy : copies) {
            if (copy.peer == peer) {
                return false;  // asking the same peer twice helps nobody
            }
        }
    }

    by_block_[key].push_back(Copy{peer, now_ms});
    by_peer_[peer].insert(key);
    ++total_;
    return true;
}

ReceiveResult RequestTracker::received(TrackedPeer peer, BlockKey key, std::int64_t now_ms) {
    prune_grace(now_ms);

    ReceiveResult result;

    const auto block_it = by_block_.find(key);
    if (block_it != by_block_.end()) {
        std::vector<Copy>& copies = block_it->second;
        const auto mine = std::find_if(copies.begin(), copies.end(),
                                       [peer](const Copy& c) { return c.peer == peer; });
        if (mine != copies.end()) {
            // Expected: clear every copy, and tell the caller whom to cancel.
            for (const Copy& copy : copies) {
                erase_from_peer(copy.peer, key);
                --total_;
                if (copy.peer != peer) {
                    result.cancel_to.push_back(copy.peer);
                    add_to_grace(copy.peer, key, now_ms);  // their block may be on its way
                }
            }
            by_block_.erase(block_it);

            result.outcome = ReceiveOutcome::expected;
            std::int64_t& last = last_received_[peer];
            last = std::max(last, now_ms);
            return result;
        }
    }

    if (take_from_grace(peer, key)) {
        result.outcome = ReceiveOutcome::late;
        std::int64_t& last = last_received_[peer];
        last = std::max(last, now_ms);
        return result;
    }

    result.outcome = ReceiveOutcome::unsolicited;
    return result;
}

std::vector<BlockKey> RequestTracker::release_peer(TrackedPeer peer, std::int64_t now_ms) {
    prune_grace(now_ms);

    std::vector<BlockKey> released;
    const auto peer_it = by_peer_.find(peer);
    if (peer_it == by_peer_.end()) {
        return released;
    }

    const std::set<BlockKey> keys = peer_it->second;  // a copy: we change the original below
    for (const BlockKey& key : keys) {
        const auto block_it = by_block_.find(key);
        if (block_it != by_block_.end()) {
            std::vector<Copy>& copies = block_it->second;
            copies.erase(std::remove_if(copies.begin(), copies.end(),
                                        [peer](const Copy& c) { return c.peer == peer; }),
                         copies.end());
            --total_;
            if (copies.empty()) {
                by_block_.erase(block_it);  // never keep an empty container
            }
        }
        add_to_grace(peer, key, now_ms);
        released.push_back(key);
    }
    by_peer_.erase(peer);
    return released;
}

std::vector<ReleasedRequest> RequestTracker::expire(std::int64_t now_ms, std::int64_t timeout_ms) {
    prune_grace(now_ms);

    // Collect first, change afterwards: the loops below modify the maps.
    std::vector<ReleasedRequest> old;
    for (const auto& [key, copies] : by_block_) {
        for (const Copy& copy : copies) {
            const std::int64_t age = now_ms - copy.sent_ms;  // signed: negative means "not yet"
            if (age >= timeout_ms && age >= 0) {
                old.push_back(ReleasedRequest{copy.peer, key});
            }
        }
    }

    for (const ReleasedRequest& r : old) {
        const auto block_it = by_block_.find(r.key);
        std::vector<Copy>& copies = block_it->second;
        copies.erase(std::remove_if(copies.begin(), copies.end(),
                                    [&r](const Copy& c) { return c.peer == r.peer; }),
                     copies.end());
        --total_;
        if (copies.empty()) {
            by_block_.erase(block_it);
        }
        erase_from_peer(r.peer, r.key);
        add_to_grace(r.peer, r.key, now_ms);
    }
    return old;
}

bool RequestTracker::is_requested(BlockKey key) const {
    return by_block_.find(key) != by_block_.end();
}

std::size_t RequestTracker::copy_count(BlockKey key) const {
    const auto it = by_block_.find(key);
    return it == by_block_.end() ? 0 : it->second.size();
}

bool RequestTracker::asked(TrackedPeer peer, BlockKey key) const {
    const auto it = by_peer_.find(peer);
    return it != by_peer_.end() && it->second.count(key) != 0;
}

bool RequestTracker::forget(TrackedPeer peer, BlockKey key) {
    const auto block_it = by_block_.find(key);
    if (block_it == by_block_.end()) {
        return false;
    }
    std::vector<Copy>& holders = block_it->second;
    const auto mine = std::find_if(holders.begin(), holders.end(),
                                   [peer](const Copy& c) { return c.peer == peer; });
    if (mine == holders.end()) {
        return false;
    }
    holders.erase(mine);
    --total_;
    if (holders.empty()) {
        by_block_.erase(block_it);  // never keep an empty container
    }
    erase_from_peer(peer, key);
    return true;
}

std::size_t RequestTracker::in_flight(TrackedPeer peer) const {
    const auto it = by_peer_.find(peer);
    return it == by_peer_.end() ? 0 : it->second.size();
}

std::optional<std::int64_t> RequestTracker::last_received(TrackedPeer peer) const {
    const auto it = last_received_.find(peer);
    if (it == last_received_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<std::int64_t> RequestTracker::oldest_request(TrackedPeer peer) const {
    const auto peer_it = by_peer_.find(peer);
    if (peer_it == by_peer_.end()) {
        return std::nullopt;
    }
    std::optional<std::int64_t> oldest;
    for (const BlockKey& key : peer_it->second) {
        for (const Copy& copy : by_block_.at(key)) {
            if (copy.peer == peer && (!oldest || copy.sent_ms < *oldest)) {
                oldest = copy.sent_ms;
            }
        }
    }
    return oldest;
}

bool RequestTracker::consistent() const {
    std::size_t count = 0;

    for (const auto& [key, copies] : by_block_) {
        if (copies.empty()) {
            return false;  // an empty container must not be kept
        }
        for (const Copy& copy : copies) {
            const auto peer_it = by_peer_.find(copy.peer);
            if (peer_it == by_peer_.end() || peer_it->second.count(key) == 0) {
                return false;  // in the block view, missing from the peer view
            }
            ++count;
        }
    }

    std::size_t from_peers = 0;
    for (const auto& [peer, keys] : by_peer_) {
        if (keys.empty()) {
            return false;
        }
        for (const BlockKey& key : keys) {
            const auto block_it = by_block_.find(key);
            if (block_it == by_block_.end()) {
                return false;  // in the peer view, missing from the block view
            }
            const auto& copies = block_it->second;
            if (std::none_of(copies.begin(), copies.end(),
                             [peer = peer](const Copy& c) { return c.peer == peer; })) {
                return false;
            }
            ++from_peers;
        }
    }
    return count == from_peers && count == total_;
}

}  // namespace mt