#include "tt.h"

#include <algorithm>

namespace seger {

// Two 32-byte entries fill one 64-byte cache line, so probing a bucket costs a
// single line and the second slot never spills into a neighbour's line.
static_assert(sizeof(TTEntry) == 32, "TTEntry should be 32 bytes");

void TranspositionTable::resize(size_t mb) {
    if (mb < 1) mb = 1;
    size_t bytes = mb * 1024 * 1024;
    size_t count = bytes / sizeof(TTEntry);
    // Two entries per bucket: find the largest power-of-two bucket count.
    size_t buckets = 1;
    while (buckets * 4 <= count) buckets *= 2;
    entries_.assign(buckets * 2, TTEntry{});
    mask_ = buckets - 1;
}

void TranspositionTable::clear() {
    std::fill(entries_.begin(), entries_.end(), TTEntry{});
}

void TranspositionTable::store(uint64_t key, int score, int depth,
                               BoundType bound, const Move& move) {
    std::unique_lock<std::mutex> lock;
    if (shared_) lock = std::unique_lock<std::mutex>(locks_[key & 1023]);
    TTEntry* bucket = &entries_[(key & mask_) * 2];

    // Refresh the slot already holding this position; otherwise take the
    // shallower of the two (or an empty one), so a deep entry for a different
    // position survives a shallow write that happens to land in this bucket.
    int idx = -1;
    for (int i = 0; i < 2; ++i) {
        if (bucket[i].bound != BOUND_NONE && bucket[i].key == key) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        const bool stale0 = bucket[0].gen != generation_;
        const bool stale1 = bucket[1].gen != generation_;
        if (bucket[0].bound == BOUND_NONE) idx = 0;
        else if (bucket[1].bound == BOUND_NONE) idx = 1;
        else if (stale0 != stale1) idx = stale0 ? 0 : 1;  // an old entry goes first
        else {
            idx = (bucket[0].depth <= bucket[1].depth) ? 0 : 1;
            // Both slots are from this search: do not evict an entry searched
            // much deeper than this one, or the table fills with the shallow
            // (often depth-0 quiescence) results of the current iteration and
            // loses the deep entries the next iteration needs to cut off on.
            if (depth + 3 < bucket[idx].depth) return;
        }
    }

    TTEntry& e = bucket[idx];
    const bool samePosition = (e.key == key) && (e.bound != BOUND_NONE);
    // Keep the deeper entry from the same position; otherwise overwrite.
    if (samePosition && depth < e.depth) return;

    // Prefer to retain a move even if we overwrite the score.
    Move keep = move.isNone() && samePosition ? e.move : move;
    e.key = key;
    e.score = score;
    e.depth = (int16_t)depth;
    e.bound = (uint8_t)bound;
    e.gen = generation_;
    e.move = keep;
}

const TTEntry* TranspositionTable::probe(uint64_t key) const {
    std::unique_lock<std::mutex> lock;
    if (shared_) lock = std::unique_lock<std::mutex>(locks_[key & 1023]);
    const TTEntry* bucket = &entries_[(key & mask_) * 2];
    for (int i = 0; i < 2; ++i)
        if (bucket[i].bound != BOUND_NONE && bucket[i].key == key) {
            // A snapshot remains valid after releasing the bucket lock.
            if (shared_) {
                thread_local TTEntry snapshot;
                snapshot = bucket[i];
                return &snapshot;
            }
            return &bucket[i];
        }
    return nullptr;
}

}  // namespace seger
