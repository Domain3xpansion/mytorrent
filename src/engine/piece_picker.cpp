#include "engine/piece_picker.hpp"

#include <algorithm>
#include <stdexcept>

namespace mt {
namespace {

// What the picker knows about one piece it could take blocks from.
struct Candidate {
    std::size_t piece = 0;
    std::size_t received = 0;   // blocks we already have
    bool started = false;       // some block received or in flight
    bool requestable = false;   // at least one block is neither received nor in flight
};

Candidate examine(const PickerView& view, std::size_t piece) {
    Candidate c;
    c.piece = piece;
    const std::size_t blocks = view.block_count(piece);
    for (std::size_t b = 0; b < blocks; ++b) {
        const bool received = view.block_received(piece, b);
        const bool requested = view.block_requested(piece, b);
        if (received) {
            ++c.received;
        }
        if (received || requested) {
            c.started = true;
        } else {
            c.requestable = true;
        }
    }
    return c;
}

// Appends the requestable blocks of `piece`, in ascending order, until `depth` is reached.
void take_blocks(const PickerView& view, std::size_t piece, std::size_t depth,
                 std::vector<BlockRequest>& out) {
    const std::size_t blocks = view.block_count(piece);
    for (std::size_t b = 0; b < blocks && out.size() < depth; ++b) {
        if (view.block_received(piece, b) || view.block_requested(piece, b)) {
            continue;
        }
        out.push_back(BlockRequest{static_cast<std::uint32_t>(piece),
                                   static_cast<std::uint32_t>(b * 16384),
                                   view.block_length(piece, b)});
    }
}

// A uniformly random element of a non-empty vector.
std::size_t pick_one(const std::vector<std::size_t>& items, std::mt19937_64& rng) {
    std::uniform_int_distribution<std::size_t> dist(0, items.size() - 1);
    return items[dist(rng)];
}

}  // namespace

std::vector<BlockRequest> PiecePicker::pick(const PickerView& view,
                                            const std::vector<bool>& peer_has,
                                            std::size_t depth, std::mt19937_64& rng) const {
    if (peer_has.size() != view.piece_count()) {
        throw std::invalid_argument("the peer's piece set has the wrong size");
    }

    std::vector<BlockRequest> out;
    if (depth == 0) {
        return out;
    }

    // Look at every piece the peer could serve us.
    std::vector<Candidate> started;
    std::vector<std::size_t> fresh;  // new pieces: nothing received, nothing in flight
    for (std::size_t piece = 0; piece < view.piece_count(); ++piece) {
        if (!peer_has[piece] || view.have_piece(piece)) {
            continue;
        }
        const Candidate c = examine(view, piece);
        if (!c.requestable) {
            continue;  // everything is received or in flight
        }
        if (c.started) {
            started.push_back(c);
        } else if (view.availability().count(piece) > 0) {
            fresh.push_back(piece);  // a piece nobody has cannot be requested
        }
    }

    // 1. Finish what is started: the most progressed piece first, then the lower index.
    std::stable_sort(started.begin(), started.end(), [](const Candidate& a, const Candidate& b) {
        return a.received > b.received;  // stable: equal progress keeps the index order
    });
    for (const Candidate& c : started) {
        take_blocks(view, c.piece, depth, out);
        if (out.size() >= depth) {
            return out;
        }
    }

    // 2. New pieces, one at a time, until the depth is reached.
    const bool random_phase = view.verified_count() < settings_.random_first_pieces;
    while (out.size() < depth && !fresh.empty()) {
        std::size_t chosen = 0;
        if (random_phase) {
            chosen = pick_one(fresh, rng);
        } else {
            const std::vector<std::size_t> tied = view.availability().rarest(fresh);
            chosen = pick_one(tied, rng);
        }
        take_blocks(view, chosen, depth, out);
        fresh.erase(std::find(fresh.begin(), fresh.end(), chosen));
    }
    return out;
}

}  // namespace mt