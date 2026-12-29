#include "search.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <thread>

#include "eval.h"

namespace seger {

namespace {

// MVV-LVA: most valuable victim first, least valuable attacker as tie-break.
// Returns 0 for a quiet move; callers rely on that. The common quiet case is
// handled first so the function is cheap: it is called twice per move by the
// move-ordering comparator below.
int captureScore(const Position& pos, const Move& m) {
    if (m.hasFlag(MF_ENPASSANT)) {
        int score = 100 * 16 - pieceValue(PAWN);
        if (m.promotion != NO_PIECE_TYPE) score += pieceValue(m.promotion);
        return score;
    }
    if (m.promotion == NO_PIECE_TYPE) {
        Piece victim = pos.pieceOn(m.to);
        if (victim == NO_PIECE) return 0;
        return pieceValue(typeOf(victim)) * 16 -
               pieceValue(typeOf(pos.pieceOn(m.from)));
    }
    // Promotion: the destination may still hold a captured piece before the
    // pawn is replaced, so score the victim from the board, not from pieceOn(to).
    int score = pieceValue(m.promotion);
    Piece victim = pos.pieceOn(m.to);
    if (victim != NO_PIECE) {
        score += pieceValue(typeOf(victim)) * 16 -
                 pieceValue(typeOf(pos.pieceOn(m.from)));
    }
    return score;
}

// Transposition-table scores store mate distances relative to the current
// node, so they must be shifted by the ply when written and read back.
int scoreToTT(int s, int ply) {
    if (s >= MATE_IN_MAX_PLY) return s + ply;
    if (s <= -MATE_IN_MAX_PLY) return s - ply;
    return s;
}
int scoreFromTT(int s, int ply) {
    if (s >= MATE_IN_MAX_PLY) return s - ply;
    if (s <= -MATE_IN_MAX_PLY) return s + ply;
    return s;
}

// Quiescence entries are stored at depth 0 so the main search, which only
// accepts entries with `depth >= depth` (and always searches at depth >= 1),
// never takes a capture-only score for a real node. Quiescence itself accepts
// any entry, so it benefits from both its own and the main search's results.
constexpr int QS_TT_DEPTH = 0;

// Cap on a single history entry. Without it a long search can let one entry
// grow far past the range of the others, so the table stops discriminating
// between moves; the cap also keeps the arithmetic inside `int`.
constexpr int HISTORY_MAX = 1 << 14;
// Capture history is added straight onto the MVV-LVA score, which separates
// victims by at least 16 * (320 - 100) = 3520 (pawn vs knight). Capping it well
// under that gap keeps the history to breaking ties between captures of the same
// victim instead of reordering a queen win below a pawn grab.
constexpr int CAPT_HISTORY_MAX = 2000;

// History gravity: `h += bonus - h * |bonus| / max`. A plain clamped `h +=
// bonus` saturates: once the few moves that cut off early in a search have hit
// the cap, every later cutoff adds nothing, so the table stops distinguishing
// the move that keeps refuting lines now from the one that refuted one line
// long ago. The pull-back term makes each bonus decay the entry in proportion
// to its size, so recent evidence always dominates and the entry can never
// leave [-max, max] (|h'| <= |h|(1 - b/max) + b <= max for b <= max), which
// also means the explicit clamps are no longer needed.
inline int historyGravity(int h, int bonus, int max) {
    return h + bonus - h * (bonus < 0 ? -bonus : bonus) / max;
}

}  // namespace

bool Search::timeUp() {
    if (stopped_) return true;
    if (stopRequested_.load()) {
        stopped_ = true;
        return true;
    }
    if (nodeLimit_ > 0 && nodes_ >= nodeLimit_) {
        stopped_ = true;
        return true;
    }
    if (hardDeadlineMs_ <= 0) return false;
    auto now = std::chrono::steady_clock::now();
    int64_t elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_).count();
    if (elapsed >= hardDeadlineMs_) {
        stopped_ = true;
        return true;
    }
    return false;
}

int Search::correctionIndex() const {
    // Separate pawn structures by colour and mix their high and low bits.
    const uint64_t pawns = pos_.pieceBB(PAWN);
    uint64_t x = (pawns & pos_.colorBB(WHITE)) * 0x9e3779b97f4a7c15ULL;
    x ^= (pawns & pos_.colorBB(BLACK)) * 0xbf58476d1ce4e5b9ULL;
    return int((x ^ (x >> 32)) & (CorrectionSize - 1));
}

// Move-ordering bands: table move, captures, killers/counter, quiet moves.
// Only the band matters here, so a score maps to its stage with a few compares.
static inline int stageOf(int score) {
    return score >= 1'000'000 ? 0 : score >= 500'000 ? 1 :
           score >= 250'000 ? 2 : 3;
}

void Search::rankMoves(const std::vector<Move>& moves, const Move& ttMove, int ply) {
    // Both killers must outrank every history score (capped at HISTORY_MAX =
    // 16384), otherwise the second killer is ordered behind ordinary quiet
    // moves and the cut it produced last time is not retried early. Keep killer
    // 1 above killer 2, and both below the capture band (500'000+).
    const int k2 = 300'000;
    // Rank every move once. The comparator used to call captureScore on both
    // operands for every comparison, i.e. O(n log n) board probes per node;
    // precomputing pays each move a single time. The list is left unsorted and
    // the move loops below pull the best remaining entry on demand, which
    // reproduces the old stable-descending order exactly but skips the work
    // for entries a node never reaches because it cut off first.
    std::vector<std::pair<int, Move>>& ranked = rankedScratch_[ply];
    const size_t n = moves.size();
    // The reply to the move that led here, if one has been learned. It is a
    // quiet move, so it sits below the capture band and just above history.
    const Move counter = (prevPiece_ == NO_PIECE)
                             ? MOVE_NONE
                             : counterMove_[prevPiece_][prevTo_];
    ranked.resize(n);
    int counts[4] = {};
    const Color stm = pos_.sideToMove();
    const bool hasPrev = prevPiece_ != NO_PIECE;
    const bool hasPrev2 = prev2Piece_ != NO_PIECE;
    for (size_t i = 0; i < n; ++i) {
        const Move& m = moves[i];
        int r;
        if (m == ttMove) {
            r = 1'000'000;
        } else {
            const int cs = captureScore(pos_, m);
            if (cs != 0) r = 500'000 + cs + captHist_[pos_.pieceOn(m.from)][m.to];
            else if (m == killers_[ply][0]) r = 400'000;
            else if (m == killers_[ply][1]) r = k2;
            else if (m == counter) r = 250'000;
            else {
                const Piece pc = pos_.pieceOn(m.from);
                r = history_[pc][m.to];
                if (searchTuning_)
                    r += butterfly_[stm][bitIndexOf(m.from)][bitIndexOf(m.to)] / 2;
                // Add the pair's own evidence when this node has a predecessor.
                // Both tables are capped at HISTORY_MAX, so the sum stays well
                // below the killer band above.
                if (hasPrev)
                    r += contHist_[contIndex(prevPiece_, prevTo_, pc, m.to)];
                // And the evidence from the move two plies back, when there is
                // one. Three capped terms still stay below the killer band.
                if (hasPrev2)
                    r += contHist2_[contIndex(prev2Piece_, prev2To_, pc, m.to)];
            }
        }
        ranked[i] = {r, m};
        // Count the stage while the score is in hand: a separate counting pass
        // over the list would re-read every entry just to bucket it.
        ++counts[stageOf(r)];
    }
    // Group the already-scored moves into TT, captures, replies and quiets.
    // Selection within a stage remains lazy, so a cutoff never sorts later stages.
    auto& ends = stageEnd_[ply];
    int offsets[4] = {};
    for (int k = 0, total = 0; k < 4; ++k) {
        offsets[k] = total;
        ends[k] = total += counts[k];
    }
    auto& grouped = stageScratch_[ply];
    grouped.resize(n);
    for (const auto& item : ranked) grouped[offsets[stageOf(item.first)]++] = item;
    ranked.swap(grouped);
}

int Search::quiescence(int alpha, int beta, int ply) {
    ++nodes_;
    if (((nodeLimit_ > 0 && nodeLimit_ <= 4096) || (nodes_ & 2047) == 0) && timeUp()) return alpha;

    // A capture can leave bare kings or a lone minor; then the line is dead.
    if (pos_.hasInsufficientMaterial()) return DRAW;

    // Bound the recursion: `moveScratch_` is indexed by ply, so a capture chain
    // that runs past the array must stop here rather than write out of bounds.
    if (ply >= MAX_PLY - 1) return evaluate(pos_);

    const bool inCheck = pos_.isInCheck(pos_.sideToMove());
    int standPat = -INF;
    if (!inCheck) {
        standPat = evaluate(pos_);
        if (standPat >= beta) return beta;
        if (standPat > alpha) alpha = standPat;
    }

    const int alphaOrig = alpha;

    // --- Transposition table probe ------------------------------------------
    // Any entry qualifies here: a depth-0 capture score is still a valid bound
    // for this capture-only node, and a deeper one from the main search is too.
    Move ttMove = MOVE_NONE;
    if (ttEnabled_) {
        if (const TTEntry* e = tt().probe(pos_.key())) {
            if (!e->move.isNone()) ttMove = e->move;
            int s = scoreFromTT(e->score, ply);
            if (e->bound == BOUND_EXACT ||
                (e->bound == BOUND_LOWER && s >= beta) ||
                (e->bound == BOUND_UPPER && s <= alpha)) {
                return s;
            }
        }
    }

    std::vector<Move>& moves = moveScratch_[ply];
    moves.clear();
    // In check, search every evasion; otherwise only captures and promotions.
    pos_.generateMoves(moves, /*onlyCaptures=*/!inCheck);
    rankMoves(moves, ttMove, ply);
    std::vector<std::pair<int, Move>>& ranked = rankedScratch_[ply];
    const size_t n = ranked.size();
    int bestScore = -INF;
    Move bestMove = MOVE_NONE;

    for (size_t idx = 0; idx < n; ++idx) {
        // Pull the best remaining entry to the front by shifting the ones above
        // it down, not by swapping: a swap would move the displaced entry past
        // later entries with the same score and change the order of ties, while
        // the shift keeps the list stably sorted. Skipping the rest of the list
        // after an early cutoff is the point: a node that fails high on its
        // first move never pays for ordering the moves it never searches.
        size_t best = idx;
        size_t stageEnd = n;
        for (int end : stageEnd_[ply]) if ((size_t)end > idx) { stageEnd = end; break; }
        for (size_t j = idx + 1; j < stageEnd; ++j)
            if (ranked[j].first > ranked[best].first) best = j;
        if (best != idx) {
            const std::pair<int, Move> chosen = ranked[best];
            for (size_t j = best; j > idx; --j) ranked[j] = ranked[j - 1];
            ranked[idx] = chosen;
        }
        const Move& m = ranked[idx].second;
        // Delta pruning: skip captures that cannot raise alpha even if they win
        // the victim outright.
        if (!inCheck && !isMateScore(alpha)) {
            int gain = m.hasFlag(MF_ENPASSANT) ? pieceValue(PAWN) : 0;
            if (!gain) {
                Piece victim = pos_.pieceOn(m.to);
                if (victim != NO_PIECE) gain = pieceValue(typeOf(victim));
            }
            if (m.promotion != NO_PIECE_TYPE) gain += pieceValue(m.promotion);
            if (standPat + gain + 200 <= alpha) continue;
        }
        // Static exchange evaluation: a capture that still loses material after
        // the exchange is played out cannot beat the stand-pat score, so it is
        // not searched. En-passant and promotions always pass (see() returns a
        // positive value for them) and every move is searched while in check.
        //
        // The play-out is only worth its cost when the capture could actually
        // lose material: if the victim is worth at least the attacker, the
        // exchange starts by winning the victim and ends, at worst, by giving
        // the attacker back, so the score can never be negative. Captures like
        // that (PxP, NxN, RxR, PxQ) are the common case in quiescence, and each
        // skipped call avoids walking the attacker rays around the target.
        if (!inCheck && m.promotion == NO_PIECE_TYPE && !m.hasFlag(MF_ENPASSANT)) {
            const Piece victim = pos_.pieceOn(m.to);
            if (victim != NO_PIECE &&
                pieceValue(typeOf(pos_.pieceOn(m.from))) > pieceValue(typeOf(victim)) &&
                pos_.see(m) < 0)
                continue;
        }
        if (!pos_.doMoveIfLegal(m)) continue;
        int score = -quiescence(-beta, -alpha, ply + 1);
        pos_.undoMove(m);
        if (stopped_) return alpha;
        if (score > bestScore) {
            bestScore = score;
            bestMove = m;
        }
        if (score >= beta) {
            // Fail soft: report the score the capture actually reached instead
            // of a bare beta, and store it as a lower bound. The old fail-hard
            // return threw that information away and, because it returned
            // before the store at the bottom of the function, never wrote a
            // BOUND_LOWER entry at all -- so revisiting the same capture-only
            // node later re-searched its whole capture list.
            if (ttEnabled_ && !stopped_)
                tt().store(pos_.key(), scoreToTT(score, ply), QS_TT_DEPTH, BOUND_LOWER, m);
            return score;
        }
        if (score > alpha) alpha = score;
    }

    // In check with no legal evasion is checkmate. Scoring it as -INF would
    // also store the sentinel in the table as a bound, so it is returned
    // before the store below.
    if (inCheck && bestScore == -INF) return -MATE + ply;

    // Store the capture-search result. Depth 0 keeps the main search from
    // treating a capture-only score as a full-width result (see QS_TT_DEPTH).
    // The best capture is kept as the entry's move so a later probe of this
    // position orders it first instead of regenerating the capture list cold.
    // The stored score is `alpha`: with no fail-high above, alpha is the exact
    // capture-search score (the larger of the stand-pat and the best capture).
    if (ttEnabled_ && !stopped_ && bestScore > -INF) {
        const BoundType bound = (alpha <= alphaOrig) ? BOUND_UPPER : BOUND_EXACT;
        tt().store(pos_.key(), scoreToTT(alpha, ply), QS_TT_DEPTH, bound, bestMove);
    }
    return alpha;
}

int Search::search(int depth, int alpha, int beta, int ply, bool canNull, Move excluded) {
    // Draw by repetition, the fifty-move rule, or insufficient material.
    if (ply > 0) {
        if (pos_.fiftyMove() >= 100) return DRAW;
        if (pos_.isRepetition()) return DRAW;
        if (pos_.hasInsufficientMaterial()) return DRAW;
    }

    const bool inCheck = pos_.isInCheck(pos_.sideToMove());
    if (inCheck && ply < MAX_PLY) ++depth;  // check extension

    if (depth <= 0) return quiescence(alpha, beta, ply);
    if (ply >= MAX_PLY - 1) return evaluate(pos_);

    ++nodes_;
    if (((nodeLimit_ > 0 && nodeLimit_ <= 4096) || (nodes_ & 2047) == 0) && timeUp()) return alpha;

    const int alphaOrig = alpha;

    // --- Transposition table probe ------------------------------------------
    Move ttMove = MOVE_NONE;
    if (ttEnabled_) {
        if (const TTEntry* e = tt().probe(pos_.key())) {
            if (!e->move.isNone()) ttMove = e->move;
            if (excluded.isNone() && e->depth >= depth) {
                int s = scoreFromTT(e->score, ply);
                if (e->bound == BOUND_EXACT ||
                    (e->bound == BOUND_LOWER && s >= beta) ||
                    (e->bound == BOUND_UPPER && s <= alpha)) {
                    return s;
                }
            }
        }
    }

    const int rawEval = inCheck ? -INF : evaluate(pos_);
    const int ci = searchTuning_ ? correctionIndex() : 0;
    const Color side = pos_.sideToMove();
    const int staticEval = inCheck ? -INF :
        std::clamp(rawEval + (searchTuning_ ? correction_[side][ci] / 256 : 0),
                   -MATE_IN_MAX_PLY + 1, MATE_IN_MAX_PLY - 1);
    evalStack_[ply] = staticEval;
    // "Improving": this node's static eval is higher than the one two plies
    // back (same side to move), so our position is getting better and the
    // static score is more trustworthy. The margins below are then tightened;
    // otherwise they keep the looser values the engine was tuned with.
    const bool improving = !inCheck && ply >= 2 && evalStack_[ply - 2] != -INF &&
                           staticEval > evalStack_[ply - 2];

    // --- Reverse-futility pruning (static null move) -------------------------
    // If we are ahead of beta by more than the material that could plausibly be
    // lost in `depth` plies, assume the cutoff. The margin is deliberately tight
    // so only genuinely hopeless nodes are pruned.
    if (excluded.isNone() && !inCheck && depth <= 5 && !isMateScore(alpha) && !isMateScore(beta) &&
        pos_.hasNonPawnMaterial(pos_.sideToMove())) {
        const int margin = improving ? 70 : 90;
        if (staticEval - margin * depth >= beta) return staticEval;
    }

    // --- Null-move pruning ---------------------------------------------------
    // Skip when in check, in a pawn-only ending (zugzwang), or when disallowed
    // by a preceding null move.
    if (excluded.isNone() && canNull && !inCheck && depth >= 3 && pos_.hasNonPawnMaterial(pos_.sideToMove())) {
        int eval = staticEval;
        if (eval >= beta) {
            // A null move is a more reliable cutoff when the node is not
            // improving (our eval is falling, so giving the opponent a free
            // move is even more likely to still fail high), so reduce deeper.
            // The base is 3 rather than 2: the reduced search must still fail
            // high against a capture-only verification for the cutoff to stand,
            // and a free move is worth more than a single ply, so a deeper
            // reduction cuts more nodes without losing soundness in practice.
            // The reduction also grows with how far above beta the static eval
            // already is: the bigger that margin, the less the reduced subtree
            // can tell us that the static score did not already say, so it can
            // be searched shallower still.
            int R = 3 + depth / 4 + (improving ? 0 : 1);
            const int margin = eval - beta;
            R += std::min(4, margin / 100);
            pos_.makeNullMove();
            // A null move has no predecessor; the node below must not read the
            // countermove of the move that led to this node.
            const Piece savedPrevPiece = prevPiece_;
            const int savedPrevTo = prevTo_;
            const Piece savedPrev2Piece = prev2Piece_;
            const int savedPrev2To = prev2To_;
            prevPiece_ = NO_PIECE;
            prevTo_ = SQ_NONE;
            prev2Piece_ = NO_PIECE;
            prev2To_ = SQ_NONE;
            int score = -search(depth - 1 - R, -beta, -beta + 1, ply + 1, false);
            prevPiece_ = savedPrevPiece;
            prevTo_ = savedPrevTo;
            prev2Piece_ = savedPrev2Piece;
            prev2To_ = savedPrev2To;
            pos_.undoNullMove();
            if (stopped_) return alpha;
            if (score >= beta) return beta;
        }
    }

    // --- Internal iterative deepening ---------------------------------------
    // Past the cheap cutoffs, if there is still no table move to order by, run
    // a shallower search to find one and leave it in the table, so the real
    // search does not start from board order.
    if (excluded.isNone() && ttMove.isNone() && depth >= 4) {
        search(depth - 2, alpha, beta, ply, canNull);
        if (stopped_) return alpha;
        if (ttEnabled_) {
            if (const TTEntry* e = tt().probe(pos_.key()))
                if (!e->move.isNone()) ttMove = e->move;
        }
    }

    // Verify a strong table move against all alternatives before extending it.
    // Excluded searches never use ordinary TT cutoffs or store their result.
    int singularExtension = 0;
    if (searchTuning_ && excluded.isNone() && ply > 0 && !inCheck && depth >= 7 &&
        !ttMove.isNone() && ttEnabled_) {
        const TTEntry* e = tt().probe(pos_.key());
        if (e && e->depth >= depth - 3 &&
            (e->bound == BOUND_LOWER || e->bound == BOUND_EXACT)) {
            const int ttScore = scoreFromTT(e->score, ply);
            if (!isMateScore(ttScore)) {
                const int singularBeta = ttScore - 2 * depth;
                const int alternatives = search((depth - 1) / 2, singularBeta - 1,
                                                singularBeta, ply, false, ttMove);
                if (stopped_) return alpha;
                if (alternatives < singularBeta) singularExtension = 1;
                evalStack_[ply] = staticEval;
            }
        }
    }

    std::vector<Move>& moves = moveScratch_[ply];
    moves.clear();
    pos_.generateMoves(moves, false);
    rankMoves(moves, ttMove, ply);
    std::vector<std::pair<int, Move>>& ranked = rankedScratch_[ply];
    const size_t n = ranked.size();

    Move bestMove = MOVE_NONE;
    int bestScore = -INF;
    int moveCount = 0;
    bool anyLegal = false;

    for (size_t idx = 0; idx < n; ++idx) {
        // Best remaining entry to the front; see quiescence for why this shifts
        // rather than swaps, and why it is lazy rather than an up-front sort.
        size_t best = idx;
        size_t stageEnd = n;
        for (int end : stageEnd_[ply]) if ((size_t)end > idx) { stageEnd = end; break; }
        for (size_t j = idx + 1; j < stageEnd; ++j)
            if (ranked[j].first > ranked[best].first) best = j;
        if (best != idx) {
            const std::pair<int, Move> chosen = ranked[best];
            for (size_t j = best; j > idx; --j) ranked[j] = ranked[j - 1];
            ranked[idx] = chosen;
        }
        const Move m = ranked[idx].second;
        if (!excluded.isNone() && m == excluded) continue;
        // Classify the move *before* it is applied: after doMove the destination
        // holds the mover, so testing then would call every move a capture and
        // silently disable the killer/history updates below.
        const bool isCapture = pos_.pieceOn(m.to) != NO_PIECE || m.hasFlag(MF_ENPASSANT) ||
                               m.promotion != NO_PIECE_TYPE;

        // Bad-capture pruning: a capture that loses material in a static
        // exchange cannot win anything -- the opponent simply recaptures -- so
        // at a shallow node it is not worth the full-width search. Quiescence
        // already refuses these; this keeps the main search from spending depth
        // on them as well. Skipped in check, on the first move, and while a mate
        // score is on the table.
        if (!inCheck && isCapture && depth <= 4 && moveCount > 0 &&
            !isMateScore(alpha) && !isMateScore(beta)) {
            // Only a capture whose attacker is worth more than its victim can
            // lose material in the exchange: if the victim is at least as
            // valuable, the capture starts by winning it and ends, at worst, by
            // giving the attacker back. Skip the SEE walk in that case (the
            // quiescence code makes the same observation). Promotions and
            // en-passant captures are never pruned anyway.
            const Piece victim = pos_.pieceOn(m.to);
            if (m.promotion == NO_PIECE_TYPE && !m.hasFlag(MF_ENPASSANT) &&
                victim != NO_PIECE &&
                pieceValue(typeOf(pos_.pieceOn(m.from))) > pieceValue(typeOf(victim)) &&
                pos_.see(m) < 0)
                continue;
        }

        // Late move pruning: at a shallow node the quiet moves this far down
        // the list have already failed to raise alpha, so the chance that one
        // of them is best is small. The threshold is deliberately loose (it
        // only fires well past the point where futility has had its say) so it
        // trims the tail of a bushy node without cutting real tactics. Never
        // prune in check or while a mate score is on the table.
        if (!inCheck && !isCapture && depth <= 3 &&
            moveCount > (improving ? 6 : 8) + 4 * depth && staticEval != -INF &&
            !isMateScore(alpha) && !isMateScore(beta))
            continue;

        // Futility: at a shallow node a quiet move that cannot lift alpha even
        // with a free tempo is skipped. Never skip the first move, a check, or
        // any move while a mate is on the table. Tested before making the move
        // so a skipped move costs no make/unmake.
        if (!inCheck && !isCapture && depth <= 3 && moveCount > 0 &&
            staticEval != -INF && !isMateScore(alpha) &&
            staticEval + (improving ? 90 : 120) * depth + 80 <= alpha)
            continue;

        if (!pos_.doMoveIfLegal(m)) continue;
        anyLegal = true;
        // Record the move (as piece + destination) that leads to the child, so
        // its countermove is ordered early there; restore afterwards.
        const Piece savedPrevPiece = prevPiece_;
        const int savedPrevTo = prevTo_;
        const Piece savedPrev2Piece = prev2Piece_;
        const int savedPrev2To = prev2To_;
        prev2Piece_ = prevPiece_;
        prev2To_ = prevTo_;
        prevPiece_ = pos_.pieceOn(m.to);
        prevTo_ = m.to;

        const int extension = m == ttMove ? singularExtension : 0;
        int score;
        if (moveCount == 0) {
            score = -search(depth - 1 + extension, -beta, -alpha, ply + 1, true);
        } else {
            // Late move reduction: with TT/killer/history ordering now working,
            // quiet moves late in the list are unlikely to be best, so scout
            // them one or two plies shallower and re-search if they surprise us.
            int R = 0;
            if (depth >= 3 && moveCount >= 4 && isCapture && !inCheck && m != ttMove &&
                moveCount >= 6) {
                // A capture that is this far down the list is not the obvious
                // tactic the move ordering expected, so scout it a ply shallower
                // and let the re-search below catch the one that surprises us.
                R = 1;
            } else if (depth >= 3 && moveCount >= 4 && !isCapture && !inCheck && m != ttMove &&
                m != killers_[ply][0] && m != killers_[ply][1]) {
                // Standard logarithmic reduction schedule: R grows with both the
                // remaining depth and how late the move is in the list, so a
                // shallow node barely reduces while a deep one can drop a late
                // quiet move several plies. Clamped so the reduced search still
                // runs at least one ply and never negative.
                R = (int)(0.77 + std::log((double)depth) * std::log((double)moveCount) / 2.36);
                // A node whose static eval has dropped since two plies ago is
                // not improving, so a late quiet move there is even less likely
                // to be the one that matters; reduce it one ply deeper. The
                // re-search below still catches the rare move that surprises us.
                if (!improving) ++R;
                // Strong history moves earn a shallower reduction.
                if (ranked[idx].first > 6000) --R;
                else if (ranked[idx].first < -6000) ++R;
                if (R > depth - 2) R = depth - 2;
                if (R < 0) R = 0;
            }
            score = -search(depth - 1 + extension - R, -alpha - 1, -alpha, ply + 1, true);
            if (score > alpha && R > 0)
                score = -search(depth - 1 + extension, -alpha - 1, -alpha, ply + 1, true);
            if (score > alpha && score < beta)
                score = -search(depth - 1 + extension, -beta, -alpha, ply + 1, true);
        }
        pos_.undoMove(m);
        prevPiece_ = savedPrevPiece;
        prevTo_ = savedPrevTo;
        prev2Piece_ = savedPrev2Piece;
        prev2To_ = savedPrev2To;
        ++moveCount;

        if (stopped_) return alpha;
        if (score > bestScore) {
            bestScore = score;
            bestMove = m;
        }
        if (score >= beta) {
            if (!isCapture) {
                if (killers_[ply][0] != m) {
                    killers_[ply][1] = killers_[ply][0];
                    killers_[ply][0] = m;
                }
                // Record this quiet move as the counter to the move that led
                // here, so the next node reached by the same move tries it
                // first. Skip the root, where there is no predecessor.
                if (prevPiece_ != NO_PIECE)
                    counterMove_[prevPiece_][prevTo_] = m;
                const Piece pc = pos_.pieceOn(m.from);
                const int bonus = depth * depth;
                history_[pc][m.to] = historyGravity(history_[pc][m.to], bonus, HISTORY_MAX);
                int& bh = butterfly_[side][bitIndexOf(m.from)][bitIndexOf(m.to)];
                if (searchTuning_) bh = historyGravity(bh, bonus, HISTORY_MAX);
                if (prevPiece_ != NO_PIECE) {
                    int& ch = contHist_[contIndex(prevPiece_, prevTo_, pc, m.to)];
                    ch = historyGravity(ch, bonus, HISTORY_MAX);
                }
                if (prev2Piece_ != NO_PIECE) {
                    int& ch2 = contHist2_[contIndex(prev2Piece_, prev2To_, pc, m.to)];
                    ch2 = historyGravity(ch2, bonus, HISTORY_MAX);
                }
            } else {
                int& ch = captHist_[pos_.pieceOn(m.from)][m.to];
                ch = historyGravity(ch, depth * depth, CAPT_HISTORY_MAX);
            }
            break;
        }
        // History malus: a quiet move that was searched but did not raise alpha
        // is evidence against the move, not just missing evidence for it. Only
        // bumping the cutoff move leaves every other quiet move's score where it
        // was, so the ordering never learns from failures.
        if (!isCapture) {
            const Piece pc = pos_.pieceOn(m.from);
            const int malus = -depth * depth;
            history_[pc][m.to] = historyGravity(history_[pc][m.to], malus, HISTORY_MAX);
            int& bh = butterfly_[side][bitIndexOf(m.from)][bitIndexOf(m.to)];
            if (searchTuning_) bh = historyGravity(bh, malus, HISTORY_MAX);
            if (prevPiece_ != NO_PIECE) {
                int& ch = contHist_[contIndex(prevPiece_, prevTo_, pc, m.to)];
                ch = historyGravity(ch, malus, HISTORY_MAX);
            }
            if (prev2Piece_ != NO_PIECE) {
                int& ch2 = contHist2_[contIndex(prev2Piece_, prev2To_, pc, m.to)];
                ch2 = historyGravity(ch2, malus, HISTORY_MAX);
            }
        } else {
            int& ch = captHist_[pos_.pieceOn(m.from)][m.to];
            ch = historyGravity(ch, -depth * depth, CAPT_HISTORY_MAX);
        }
        if (score > alpha) alpha = score;
    }

    if (!anyLegal) {
        if (!excluded.isNone()) return alphaOrig;
        if (inCheck) return -MATE + ply;  // checkmate
        return DRAW;                      // stalemate
    }

    // Learn the residual only from reliable bounds and quiet best moves.
    if (searchTuning_ && !inCheck && excluded.isNone() && !isMateScore(bestScore) &&
        (bestMove.isNone() || (pos_.pieceOn(bestMove.to) == NO_PIECE &&
         !bestMove.hasFlag(MF_ENPASSANT) && bestMove.promotion == NO_PIECE_TYPE)) &&
        ((bestScore > rawEval && bestScore < beta) ||
         (bestScore >= beta && bestScore > rawEval) ||
         (bestScore <= alphaOrig && bestScore < rawEval))) {
        int& corr = correction_[side][ci];
        const int bonus = std::clamp((bestScore - rawEval) * depth, -256, 256);
        corr = historyGravity(corr, bonus, 16384);
    }

    // --- Transposition table store ------------------------------------------
    if (ttEnabled_ && !stopped_ && excluded.isNone()) {
        BoundType bound = BOUND_EXACT;
        if (bestScore <= alphaOrig) bound = BOUND_UPPER;
        else if (bestScore >= beta) bound = BOUND_LOWER;
        tt().store(pos_.key(), scoreToTT(bestScore, ply), depth, bound, bestMove);
    }

    return bestScore;
}

Move Search::think(const SearchLimits& limits, bool resetStop) {
    if (resetStop) prepareSearch();
    if (ttEnabled_) tt().newSearch();
    // Fixed node limits remain exact and reproducible with a single worker.
    if (threads_ == 1 || limits.nodes || !ttEnabled_)
        return thinkSingle(limits, false);

    tt().setShared(true);
    std::vector<std::unique_ptr<Position>> positions;
    std::vector<std::unique_ptr<Search>> helpers;
    std::vector<std::thread> workers;
    try {
        for (int i = 1; i < threads_; ++i) {
            positions.push_back(std::make_unique<Position>(pos_));
            helpers.push_back(std::make_unique<Search>(*positions.back(), &tt()));
            Search* helper = helpers.back().get();
            helper->workerId_ = i;
            helper->searchTuning_ = searchTuning_;
            workers.emplace_back([helper, limits]() { helper->thinkSingle(limits, false); });
        }
    } catch (const std::exception&) {
        // Continue with the workers that were successfully started.
    }
    Move result = thinkSingle(limits, false);
    for (auto& helper : helpers) helper->stop();
    for (auto& worker : workers) if (worker.joinable()) worker.join();
    tt().setShared(false);
    return result;
}

Move Search::thinkSingle(const SearchLimits& limits, bool resetStop) {
    start_ = std::chrono::steady_clock::now();
    stopped_ = false;
    if (resetStop) prepareSearch();
    nodes_ = 0;
    nodeLimit_ = limits.nodes;

    for (auto& mv : moveScratch_) mv.reserve(64);
    for (auto& rk : rankedScratch_) rk.reserve(64);
    std::fill(&killers_[0][0], &killers_[0][0] + MAX_PLY * 2, MOVE_NONE);
    std::fill(evalStack_, evalStack_ + MAX_PLY, -INF);
    for (auto& row : history_) for (int& v : row) v = 0;
    for (auto& row : captHist_) for (int& v : row) v = 0;
    for (auto& side : butterfly_) for (auto& row : side) for (int& v : row) v = 0;
    for (auto& row : correction_) for (int& v : row) v = 0;
    std::fill(contHist_.begin(), contHist_.end(), 0);
    std::fill(contHist2_.begin(), contHist2_.end(), 0);
    for (auto& row : counterMove_) for (Move& mv : row) mv = MOVE_NONE;
    prevPiece_ = NO_PIECE;
    prevTo_ = SQ_NONE;
    prev2Piece_ = NO_PIECE;
    prev2To_ = SQ_NONE;

    // Time management: budget a slice of the remaining clock.
    hardDeadlineMs_ = 0;
    softDeadlineMs_ = 0;
    if (limits.movetime > 0) {
        // A fixed move time is treated as both the soft and hard ceiling; there
        // is no extension, but iteration should run until the budget is used.
        hardDeadlineMs_ = limits.movetime;
        softDeadlineMs_ = limits.movetime;
    } else if (limits.timeLeft > 0) {
        // Scale the slice with the amount of time left: spend more of it when
        // there is plenty, and less when the clock is short, so a lost position
        // or a low clock does not run out mid-search. A sudden-death game keeps
        // a safety margin; a fixed move count divides evenly.
        int estMoves = (limits.movestogo > 0) ? limits.movestogo : 24;
        double scale = 1.0;
        const int tl = limits.timeLeft;
        if (tl < 2000)        scale = 0.40;
        else if (tl < 5000)   scale = 0.55;
        else if (tl < 15000)  scale = 0.75;
        else                  scale = 1.00;
        if (limits.movestogo > 0) scale = 1.0;  // respect the explicit control

        int budget = (int)((double)tl / estMoves * scale) + limits.increment / 2;
        int cap = (limits.movestogo > 0) ? tl : tl / 4;  // never reserve too much
        if (budget > cap) budget = cap;
        if (budget < 1) budget = 1;
        softDeadlineMs_ = budget;
        hardDeadlineMs_ = budget * 3;
        if (hardDeadlineMs_ > tl - 30 && limits.movestogo == 0) hardDeadlineMs_ = std::max((int64_t)1, (int64_t)tl - 30);
        if (hardDeadlineMs_ < 1) hardDeadlineMs_ = 1;
    } else if (limits.infinite) {
        hardDeadlineMs_ = 0;  // rely on "stop"
    }

    std::vector<Move> rootMoves;
    rootMoves.reserve(64);
    pos_.generateLegalMoves(rootMoves);
    if (workerId_ && !rootMoves.empty())
        std::rotate(rootMoves.begin(), rootMoves.begin() + workerId_ % rootMoves.size(), rootMoves.end());
    if (rootMoves.empty()) return MOVE_NONE;

    Move best = rootMoves.front();
    Move prevBest = MOVE_NONE;   // best at depth-1 (for stability detection)
    Move prevBest2 = MOVE_NONE;  // best at depth-2
    int maxDepth = limits.useDepth ? limits.depth : MAX_PLY;
    int prevScore = DRAW;
    // Per-root-move scores from the last completed iteration. The root loop
    // searches late moves with a reduced scout and then re-searches them, so
    // starting from the order the previous iteration established means the move
    // that can still change the best is reached at full depth first.
    std::vector<std::pair<Move, int>> prevScores;
    prevScores.reserve(rootMoves.size());

    for (int depth = 1; depth <= maxDepth; ++depth) {
        const auto iterStart = std::chrono::steady_clock::now();
        // Aspiration window around the previous score (widened on a fail).
        int delta = 25;
        int winAlpha = -INF, winBeta = INF;  // window actually searched this pass

        Move iterBest = MOVE_NONE;
        int bestScore = -INF;
        const Move ttRootMove = [&]() -> Move {
            uint64_t k = pos_.key();
            const TTEntry* e = ttEnabled_ ? tt().probe(k) : nullptr;
            return (e && !e->move.isNone()) ? e->move : MOVE_NONE;
        }();
        // The root is visited once per iteration, not once per node, so an
        // eager full sort here is cheap and keeps the root move order stable.
        rankMoves(rootMoves, ttRootMove, 0);
        {
            std::vector<std::pair<int, Move>>& rr = rankedScratch_[0];
            std::stable_sort(rr.begin(), rr.end(),
                             [](const std::pair<int, Move>& a, const std::pair<int, Move>& b) {
                                 return a.first > b.first;
                             });
            for (size_t i = 0; i < rootMoves.size(); ++i) rootMoves[i] = rr[i].second;
        }
        // Then re-order by the previous iteration's scores, keeping the table
        // move in front. A move that scored below the best last time is
        // unlikely to be the new best, so it should not hold up the ones that
        // did. Nothing is pruned here, so a re-ordering can only change how
        // much of the root loop runs at full depth, never the result.
        if (!prevScores.empty()) {
            const auto prevScoreOf = [&prevScores](Move m) {
                for (const auto& e : prevScores)
                    if (e.first == m) return e.second;
                return -INF;
            };
            std::stable_sort(rootMoves.begin(), rootMoves.end(),
                             [&](Move a, Move b) {
                                 if (a == ttRootMove) return b != ttRootMove;
                                 if (b == ttRootMove) return false;
                                 return prevScoreOf(a) > prevScoreOf(b);
                             });
        }

        std::vector<std::pair<Move, int>> iterScores;
        iterScores.reserve(rootMoves.size());
        auto searchRoot = [&]() {
            iterScores.clear();
            winAlpha = (depth >= 5 && !isMateScore(prevScore)) ? std::max(-INF, prevScore - delta) : -INF;
            winBeta = (depth >= 5 && !isMateScore(prevScore)) ? std::min(INF, prevScore + delta) : INF;
            int alpha = winAlpha, beta = winBeta;
            iterBest = MOVE_NONE;
            bestScore = -INF;
            int mc = 0;
            for (const Move& m : rootMoves) {
                pos_.doMove(m);
                int score;
                if (mc == 0) {
                    score = -search(depth - 1, -beta, -alpha, 1, true);
                } else {
                    // Root late-move reduction: the search has already failed
                    // high on this node for the first few root moves, so the
                    // ones this far down the ordering rarely raise alpha. Scout
                    // them a ply shallower and re-search at full depth when one
                    // of them surprises us, so the node budget goes to the moves
                    // that can still change the best move. Only entered while
                    // alpha came from a real score (not from an aspiration
                    // fail-low) and no mate is on the table, so a shallow scout
                    // score can never be recorded as the iteration's best.
                    int R = 0;
                    if (depth >= 5 && mc >= 5 && bestScore >= alpha && !isMateScore(bestScore)) {
                        R = 1 + (mc >= 12 ? 1 : 0);
                        if (R > depth - 2) R = depth - 2;
                    }
                    score = -search(depth - 1 - R, -alpha - 1, -alpha, 1, true);
                    if (score > alpha && R > 0)
                        score = -search(depth - 1, -alpha - 1, -alpha, 1, true);
                    if (score > alpha && score < beta)
                        score = -search(depth - 1, -beta, -alpha, 1, true);
                }
                pos_.undoMove(m);
                ++mc;
                if (stopped_) return;
                iterScores.emplace_back(m, score);
                if (score > bestScore) {
                    bestScore = score;
                    iterBest = m;
                }
                if (score > alpha) alpha = score;
            }
        };

        // Re-search with progressively wider aspiration windows on failure. The
        // window this pass searched must be captured before searchRoot() mutates
        // alpha/beta, otherwise the fail-low test below is true on every pass.
        for (int guard = 0; guard < 4; ++guard) {
            searchRoot();
            if (stopped_) break;
            if (iterBest.isNone()) break;
            if (bestScore <= winAlpha && winAlpha > -INF) { delta *= 4; continue; }
            if (bestScore >= winBeta && winBeta < INF) { delta *= 4; continue; }
            break;
        }

        if (stopped_ || iterBest.isNone()) break;
        best = iterBest;
        prevScore = bestScore;
        prevScores = iterScores;

        if (ttEnabled_) tt().store(pos_.key(), scoreToTT(bestScore, 0), depth, BOUND_EXACT, best);

        if (out_) {
            int64_t elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - start_).count();
            int64_t nps = elapsed > 0 ? (nodes_ * 1000 / elapsed) : 0;

            // Build the principal variation by walking the transposition table.
            std::string pv = moveToString(best);
            std::vector<Move> undoStack;
            pos_.doMove(best);
            undoStack.push_back(best);
            uint64_t seen[64];
            int seenN = 0;
            for (int i = 1; i < depth && i < MAX_PLY; ++i) {
                const TTEntry* e = ttEnabled_ ? tt().probe(pos_.key()) : nullptr;
                if (!e || e->move.isNone()) break;
                Move pm = e->move;
                bool dup = false;
                for (int j = 0; j < seenN; ++j) if (seen[j] == pos_.key()) dup = true;
                if (dup) break;
                if (seenN < 64) seen[seenN++] = pos_.key();
                if (!pos_.isLegalMove(pm)) break;
                pos_.doMove(pm);
                undoStack.push_back(pm);
                pv += ' ';
                pv += moveToString(pm);
            }
            for (auto it = undoStack.rbegin(); it != undoStack.rend(); ++it) pos_.undoMove(*it);

            int shown = bestScore;
            if (isMateScore(shown))
                shown = (shown > 0 ? (MATE - shown + 1) / 2 : -(MATE + shown + 1) / 2);
            *out_ << "info depth " << depth << " score "
                  << (isMateScore(bestScore) ? "mate " : "cp ") << shown
                  << " nodes " << nodes_ << " nps " << nps
                  << " time " << elapsed << " pv " << pv << "\n";
            out_->flush();
        }

        if (isMateScore(bestScore)) break;
        if (limits.useDepth && depth >= limits.depth) break;
        if (nodeLimit_ > 0 && nodes_ >= nodeLimit_) break;
        if (hardDeadlineMs_ > 0) {
            int64_t elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - start_).count();
            int64_t iterMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - iterStart).count();
            // Estimate the next iteration at ~1.7x the one just finished, then
            // only continue if it fits inside the soft budget, or (when the
            // best move has been stable for several depths) the hard budget.
            bool stable = (depth >= 6 && best == prevBest && best == prevBest2);
            int64_t limit = stable ? hardDeadlineMs_ : softDeadlineMs_;
            int64_t projected = elapsed + iterMs * 7 / 4;
            if (projected >= limit) break;
        }
        prevBest2 = prevBest;
        prevBest = best;
        if (stopped_) break;
    }

    return best;
}

}  // namespace seger
