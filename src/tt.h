#pragma once

#include <cstdint>
#include <vector>
#include <array>
#include <mutex>

#include "types.h"

namespace seger {

// Transposition-table entry bound types.
enum BoundType : uint8_t {
    BOUND_NONE  = 0,
    BOUND_UPPER = 1,  // fail-low: no move here beats alpha
    BOUND_LOWER = 2,  // fail-high: some move here beats beta
    BOUND_EXACT = 3   // exact score, stored from a PV node
};

struct TTEntry {
    uint64_t key = 0;
    int32_t score = 0;
    int16_t depth = 0;      // signed so we can store -1 for a "no data" probe
    uint8_t bound = BOUND_NONE;
    uint8_t gen = 0;        // search generation that last wrote this entry
    Move move{};            // MOVE_NONE when no move was stored
};

class TranspositionTable {
public:
    TranspositionTable() { resize(64); }

    // Resizes the table to roughly `mb` megabytes (rounded to a power of two).
    void resize(size_t mb);

    void clear();

    // Change only while all searches are stopped.
    void setShared(bool shared) { shared_ = shared; }

    // Stores into the bucket's slot for this key, or into the shallower of the
    // bucket's two slots. A deeper entry for another position is not evicted by
    // a shallower one, so the depth-0 entries quiescence writes every capture
    // node no longer wipe out the deep main-search results they collide with.
    void store(uint64_t key, int score, int depth, BoundType bound, const Move& move);

    // Returns a pointer to the entry for `key`, or nullptr if neither slot in
    // the bucket holds a matching key.
    const TTEntry* probe(uint64_t key) const;

    size_t sizeEntries() const { return entries_.size() / 2; }

    // Marks the start of a new search. Entries written by an earlier search
    // become stale, so they are the first to be overwritten on a collision.
    void newSearch() { ++generation_; }

private:
    // Two entries per bucket, addressed by the low key bits. The second slot
    // gives a colliding position somewhere to go instead of overwriting a deep
    // entry, which is what a single-slot table did.
    std::vector<TTEntry> entries_;
    size_t mask_ = 0;
    uint8_t generation_ = 0;
    bool shared_ = false;
    mutable std::array<std::mutex, 1024> locks_;
};

}  // namespace seger
