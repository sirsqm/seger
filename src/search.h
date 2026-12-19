#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ostream>
#include <vector>
#include <memory>

#include "position.h"
#include "tt.h"

namespace seger {

constexpr int MAX_PLY = 64;
constexpr int MATE = 30000;
constexpr int MATE_IN_MAX_PLY = MATE - MAX_PLY;
constexpr int INF = 32000;
constexpr int DRAW = 0;

// Scores at or beyond MATE_IN_MAX_PLY encode a forced mate.
inline bool isMateScore(int s) {
    int a = s < 0 ? -s : s;
    return a >= MATE_IN_MAX_PLY;
}

struct SearchLimits {
    int depth = MAX_PLY;       // fixed depth, if `useDepth`
    bool useDepth = false;
    int movetime = 0;          // milliseconds for this move
    int timeLeft = 0;          // remaining time on the clock
    int increment = 0;         // per-move increment
    int movestogo = 0;         // moves until the next time control (0 = sudden death)
    uint64_t nodes = 0;        // stop after this many nodes (0 = no node limit)
    bool infinite = false;

    bool hasTimeControl() const {
        return movetime > 0 || timeLeft > 0 || infinite || nodes > 0;
    }
};

class Search {
public:
    explicit Search(Position& pos, TranspositionTable* shared = nullptr)
        : pos_(pos), ownedTT_(shared ? nullptr : std::make_unique<TranspositionTable>()),
          table_(shared ? shared : ownedTT_.get()),
          contHist_((size_t)PIECE_NB * 64 * PIECE_NB * 64, 0),
          contHist2_((size_t)PIECE_NB * 64 * PIECE_NB * 64, 0) {}

    // Runs an iterative-deepening search and returns the best move found.
    Move think(const SearchLimits& limits, bool resetStop = true);

    // Called before starting a worker so an immediate stop cannot be lost.
    void prepareSearch() { stopRequested_.store(false); }

    // Reports search progress as UCI "info" lines to `out`.
    void setInfoCallback(std::ostream& out) { out_ = &out; }

    // Requests that an in-progress search stop as soon as possible.
    void stop() { stopRequested_.store(true); }

    TranspositionTable& tt() { return *table_; }
    void setThreads(int n) { threads_ = n < 1 ? 1 : n > 32 ? 32 : n; }
    void setSearchTuning(bool enabled) { searchTuning_ = enabled; }
    uint64_t lastNodes() const { return nodes_; }
    void setTTEnabled(bool on) { ttEnabled_ = on; }
    void clearTT() { tt().clear(); }

private:
    Position& pos_;
    std::ostream* out_ = nullptr;

    std::chrono::steady_clock::time_point start_;
    int64_t hardDeadlineMs_ = 0;
    int64_t softDeadlineMs_ = 0;
    uint64_t nodeLimit_ = 0;
    bool stopped_ = false;
    mutable std::atomic<bool> stopRequested_{false};

    uint64_t nodes_ = 0;

    std::unique_ptr<TranspositionTable> ownedTT_;
    TranspositionTable* table_;
    int threads_ = 1;
    bool searchTuning_ = false;
    int workerId_ = 0;
    bool ttEnabled_ = true;

    // Move-ordering heuristics.
    Move killers_[MAX_PLY][2];
    int history_[PIECE_NB][BOARD_SIZE];
    int butterfly_[2][64][64]{};
    static constexpr int CorrectionSize = 16384;
    int correction_[2][CorrectionSize]{};
    int correctionIndex() const;


    // Capture history: MVV-LVA ranks every capture of the same victim by the
    // value of the attacker and nothing else, so among equal-value captures it
    // cannot tell the one that refuted the opponent last time from the one that
    // merely lost material. This table learns that, keyed like the quiet
    // history by the capturing piece and its destination square (the victim is
    // already encoded in the MVV-LVA term). It is capped at CAPT_HISTORY_MAX so the
    // capture band stays above the killers and MVV-LVA keeps its say.
    int captHist_[PIECE_NB][BOARD_SIZE];

    // Static evaluation of the node at each ply of the current line. Comparing
    // this node's eval with the one two plies up (same side to move) tells the
    // search whether the position is improving or getting worse; pruning
    // margins are tightened only when it is improving, which is exactly when
    // the static score can be trusted not to hide a tactical resource. A node
    // in check stores -INF, so the comparison fails safe (treated as not
    // improving).
    int evalStack_[MAX_PLY];

    // Countermove table: for each (piece, destination) of the move that just
    // produced a cutoff, the quiet move that refuted it last time. A move that
    // answered a given opponent move once is a good guess at a node reached by
    // that same move again, so it is ordered just below the killers.
    Move counterMove_[PIECE_NB][BOARD_SIZE];

    // Continuation history: the flat history table keyed by the move being
    // ordered, plus the move that led to this node. A cutoff found after a
    // particular predecessor is evidence about that pair of moves, not about
    // the move on its own, so this generalises the ordering signal across
    // nodes that the flat table cannot relate. Indexed by piece and bit-square
    // (0..63), mirroring history_; kept on the heap because the table is 4 MB
    // and callers put `Search` on the stack.
    std::vector<int> contHist_;

    // Second-order continuation history, keyed by the move *two* plies back
    // rather than the immediate predecessor. The ordering signal from a cutoff
    // is evidence about a short sequence of moves, not just one pair, so this
    // adds the grandparent move's context to the quiet-move score. Same shape
    // and cap as contHist_; the two contributions stay well below the killer
    // band.
    std::vector<int> contHist2_;

    static size_t contIndex(int prevPiece, int prevTo, int piece, int to) {
        return ((size_t)prevPiece * 64 + (size_t)bitIndexOf(prevTo)) * (PIECE_NB * 64) +
               (size_t)piece * 64 + (size_t)bitIndexOf(to);
    }
    // The moving piece and destination of the move that led to the node being
    // searched, so rankMoves can look up its countermove. NO_PIECE at the root.
    // The moving piece is recorded by the parent before the move is applied,
    // because at the child's position the piece has already left its origin.
    Piece prevPiece_ = NO_PIECE;
    int prevTo_ = SQ_NONE;
    // The same, for the move two plies back, used by the second-order
    // continuation history.
    Piece prev2Piece_ = NO_PIECE;
    int prev2To_ = SQ_NONE;

    // Per-ply ranked (score, move) lists, reused across nodes. Each ply owns
    // one list so a node's ranking survives the recursive child calls that run
    // while it is being consumed (a single shared buffer would be clobbered).
    // The list is not sorted up front: the move loop picks the best remaining
    // entry on demand, so a node that cuts off on its first move never pays for
    // ordering the rest.
    std::vector<std::pair<int, Move>> rankedScratch_[MAX_PLY];
    std::vector<std::pair<int, Move>> stageScratch_[MAX_PLY];
    std::array<int, 4> stageEnd_[MAX_PLY]{};

    // Per-ply move list, reused across nodes. Each ply owns one buffer so a
    // node's list survives the recursive child calls that run while it is
    // being iterated (a single shared buffer would be clobbered). This removes
    // the `reserve()` heap allocation that `search` and `quiescence` used to
    // pay on every interior and every capture node.
    std::vector<Move> moveScratch_[MAX_PLY];

    Move thinkSingle(const SearchLimits& limits, bool resetStop);
    int search(int depth, int alpha, int beta, int ply, bool canNull, Move excluded = MOVE_NONE);
    int quiescence(int alpha, int beta, int ply);

    bool timeUp();
    void rankMoves(const std::vector<Move>& moves, const Move& ttMove, int ply);
};

}  // namespace seger