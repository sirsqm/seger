#include "eval.h"

#include <algorithm>
#include <array>
#include <cstdint>

#include "types.h"

namespace seger {

namespace {

// ---------------------------------------------------------------------------
// Piece values. Middlegame and endgame values differ slightly: rooks gain as
// the board empties, while knights and queens lose a little.
// ---------------------------------------------------------------------------
constexpr int MG_VALUE[PIECE_TYPE_NB] = {0, 82, 337, 365, 477, 1025, 0};
constexpr int EG_VALUE[PIECE_TYPE_NB] = {0, 94, 281, 297, 512,  936, 0};

// Game-phase weights. The opening scores 24 and material is removed from it as
// exchanges happen, so the evaluation slides smoothly from middlegame to end.
constexpr int PHASE_WEIGHT[PIECE_TYPE_NB] = {0, 0, 1, 1, 2, 4, 0};
constexpr int TOTAL_PHASE = 24;

// ---------------------------------------------------------------------------
// Piece-square tables, from White's point of view, index 0 = a8. Values are in
// centipawns and are applied on top of the piece value. The middlegame and
// endgame tables are tuned separately (PeSTO's tables, which pair with the
// PeSTO material values and phase weights above), so every piece type uses a
// different array per phase rather than sharing one shape.
// ---------------------------------------------------------------------------
constexpr int PAWN_MG_TABLE[64] = {
       0,    0,    0,    0,    0,    0,    0,    0,
      43,   84,   93,   81,   81,   93,   84,   43,
     -13,   16,   41,   48,   48,   41,   16,  -13,
     -19,   15,    9,   22,   22,    9,   15,  -19,
     -26,    4,    0,   14,   14,    0,    4,  -26,
     -19,   14,   -1,   -4,   -4,   -1,   14,  -19,
     -29,   18,    2,  -19,  -19,    2,   18,  -29,
       0,    0,    0,    0,    0,    0,    0,    0,
};
constexpr int PAWN_EG_TABLE[64] = {
       0,    0,    0,    0,    0,    0,    0,    0,
     182,  169,  145,  140,  140,  145,  169,  182,
      89,   91,   69,   61,   61,   69,   91,   89,
      24,   20,    8,    1,    1,    8,   20,   24,
       6,    6,   -6,   -7,   -7,   -6,    6,    6,
      -2,    3,   -6,    0,    0,   -6,    3,   -2,
       3,    5,    4,   11,   11,    4,    5,    3,
       0,    0,    0,    0,    0,    0,    0,    0,
};
constexpr int KNIGHT_MG_TABLE[64] = {
    -137,  -52,  -66,    6,    6,  -66,  -52, -137,
     -45,  -17,   67,   29,   29,   67,  -17,  -45,
      -2,   66,   83,   74,   74,   83,   66,   -2,
       6,   17,   44,   45,   45,   44,   17,    6,
     -11,   12,   17,   20,   20,   17,   12,  -11,
     -20,    8,   14,   14,   14,   14,    8,  -20,
     -24,  -34,    3,   -2,   -2,    3,  -34,  -24,
     -64,  -20,  -43,  -25,  -25,  -43,  -20,  -64,
};
constexpr int KNIGHT_EG_TABLE[64] = {
     -79,  -51,  -20,  -30,  -30,  -20,  -51,  -79,
     -39,  -16,  -25,   -6,   -6,  -25,  -16,  -39,
     -33,  -20,    0,    4,    4,    0,  -20,  -33,
     -18,    5,   16,   22,   22,   16,    5,  -18,
     -18,   -1,   16,   20,   20,   16,   -1,  -18,
     -23,  -12,   -2,   12,   12,   -2,  -12,  -23,
     -43,  -22,  -15,   -4,   -4,  -15,  -22,  -43,
     -47,  -51,  -21,  -19,  -19,  -21,  -51,  -47,
};
constexpr int BISHOP_MG_TABLE[64] = {
     -19,    5,  -62,  -31,  -31,  -62,    5,  -19,
     -37,   17,   20,    8,    8,   20,   17,  -37,
      -9,   37,   46,   37,   37,   46,   37,   -9,
      -3,    6,   28,   43,   43,   28,    6,   -3,
      -1,   11,   12,   30,   30,   12,   11,   -1,
       5,   16,   21,   14,   14,   21,   16,    5,
       2,   24,   18,    3,    3,   18,   24,    2,
     -27,  -21,  -13,  -17,  -17,  -13,  -21,  -27,
};
constexpr int BISHOP_EG_TABLE[64] = {
     -19,  -19,  -10,   -8,   -8,  -10,  -19,  -19,
     -11,   -4,   -3,   -8,   -8,   -3,   -4,  -11,
       3,   -4,    3,   -2,   -2,    3,   -4,    3,
      -1,    6,   11,   11,   11,   11,    6,   -1,
      -8,    0,   11,   13,   13,   11,    0,   -8,
     -14,   -5,    5,   11,   11,    5,   -5,  -14,
     -21,  -17,   -8,    1,    1,   -8,  -17,  -21,
     -20,   -7,  -20,   -7,   -7,  -20,   -7,  -20,
};
constexpr int ROOK_MG_TABLE[64] = {
      37,   36,   20,   57,   57,   20,   36,   37,
      35,   29,   62,   71,   71,   62,   29,   35,
       5,   40,   35,   26,   26,   35,   40,    5,
     -22,  -10,   21,   25,   25,   21,  -10,  -22,
     -30,  -10,  -10,    4,    4,  -10,  -10,  -30,
     -39,  -15,   -8,   -7,   -7,   -8,  -15,  -39,
     -58,  -11,   -5,   -5,   -5,   -5,  -11,  -58,
     -23,  -25,    4,   16,   16,    4,  -25,  -23,
};
constexpr int ROOK_EG_TABLE[64] = {
       9,    9,   15,   13,   13,   15,    9,    9,
       7,   10,    8,    4,    4,    8,   10,    7,
       2,    1,    2,    4,    4,    2,    1,    2,
       3,    1,    7,    1,    1,    7,    1,    3,
      -4,   -2,    1,   -1,   -1,    1,   -2,   -4,
     -10,   -4,   -9,   -4,   -4,   -9,   -4,  -10,
      -5,   -9,   -5,   -4,   -4,   -5,   -9,   -5,
     -15,    3,   -5,   -3,   -3,   -5,    3,  -15,
};
constexpr int QUEEN_MG_TABLE[64] = {
       8,   21,   36,   35,   35,   36,   21,    8,
      15,   -6,   26,   -8,   -8,   26,   -6,   15,
      22,   15,   31,   18,   18,   31,   15,   22,
     -13,  -15,    0,   -9,   -9,    0,  -15,  -13,
      -6,  -12,   -7,   -6,   -6,   -7,  -12,   -6,
      -5,    8,   -5,   -4,   -4,   -5,    8,   -5,
     -17,   -6,   13,    5,    5,   13,   -6,  -17,
     -26,  -25,  -17,   -3,   -3,  -17,  -25,  -26,
};
constexpr int QUEEN_EG_TABLE[64] = {
       5,   16,   20,   27,   27,   20,   16,    5,
      -9,   25,   28,   49,   49,   28,   25,   -9,
      -6,   12,   22,   48,   48,   22,   12,   -6,
      19,   39,   32,   51,   51,   32,   39,   19,
       2,   33,   26,   39,   39,   26,   33,    2,
      -6,   -9,   16,    7,    7,   16,   -9,   -6,
     -27,  -30,  -27,  -16,  -16,  -27,  -30,  -27,
     -37,  -24,  -27,  -24,  -24,  -27,  -24,  -37,
};
constexpr int KING_MG_TABLE[64] = {
     -26,   12,   -9,  -36,  -36,   -9,   12,  -26,
       0,  -20,  -12,   -8,   -8,  -12,  -20,    0,
     -16,   23,    4,  -18,  -18,    4,   23,  -16,
     -27,  -17,  -19,  -29,  -29,  -19,  -17,  -27,
     -50,  -17,  -36,  -43,  -43,  -36,  -17,  -50,
     -21,  -15,  -26,  -45,  -45,  -26,  -15,  -21,
       4,    8,  -12,  -54,  -54,  -12,    8,    4,
      -1,   30,   -8,  -23,  -23,   -8,   30,   -1,
};
constexpr int KING_EG_TABLE[64] = {
     -46,  -16,   -2,  -15,  -15,   -2,  -16,  -46,
      -1,   20,   26,   17,   17,   26,   20,   -1,
      11,   30,   34,   17,   17,   34,   30,   11,
      -3,   24,   28,   26,   26,   28,   24,   -3,
     -15,    2,   22,   25,   25,   22,    2,  -15,
     -14,    2,   13,   22,   22,   13,    2,  -14,
     -22,   -8,    4,   13,   13,    4,   -8,  -22,
     -48,  -29,  -18,  -20,  -20,  -18,  -29,  -48,
};

// Passed-pawn bonus by relative rank (1 = just advanced, 6 = about to promote).
constexpr int PASSED_MG[8] = {0, 5, 10, 20, 40, 70, 120, 0};
constexpr int PASSED_EG[8] = {0, 10, 20, 35, 60, 100, 160, 0};

// Pawn threats, indexed by the type of the attacked piece. A piece standing on
// a square covered by an enemy pawn is a real, cheap-to-see liability, and the
// classic "hanging piece" blunders the search otherwise only finds at greater
// depth show up here immediately. Knights and bishops hurt most (they are
// usually undefended after moving), queens least (a pawn attack on one mostly
// just forces it to move).
constexpr int THREAT_PAWN_MG[PIECE_TYPE_NB] = {0, 0, 25, 25, 12, 8, 0};
constexpr int THREAT_PAWN_EG[PIECE_TYPE_NB] = {0, 0, 22, 22, 11, 6, 0};

// Threats from a minor piece (knight or bishop) onto a more valuable enemy
// piece. The attack sets are already built for mobility, so this costs a few
// bitboard ANDs and popcounts per side and catches loose rooks and queens that
// the static score would otherwise leave for a deeper search to find.
constexpr int THREAT_MINOR_MG[PIECE_TYPE_NB] = {0, 0, 0, 0, 34, 22, 0};
constexpr int THREAT_MINOR_EG[PIECE_TYPE_NB] = {0, 0, 0, 0, 30, 18, 0};

// Knight outpost: a knight on a square one of our pawns defends and no enemy
// pawn attacks is a permanent strong point, because the pawn that guards it
// cannot be chased away by a pawn and the knight is hard to evict. Only worth
// a modest bonus in the middlegame, since a knight becomes a normal piece once
// the position opens up.
constexpr int OUTPOST_MG = 28;
constexpr int OUTPOST_EG = 12;

// Rook on the seventh rank. A rook there is a strong piece: it attacks the
// enemy pawns from behind and, when the enemy king is stuck on its back rank,
// it cuts it off. Scored only in those two cases so an ordinary advanced rook
// is not rewarded for the square alone.
constexpr int ROOK7_MG = 25;
constexpr int ROOK7_EG = 15;

// Rook behind a friendly passed pawn. From behind, the rook protects the
// pawn's advance and attacks the square it is heading for, which is the
// standard way to escort a passer home; it matters most once the board is
// empty, so the endgame value is the larger of the two.
constexpr int ROOK_BEHIND_PASSER_MG = 18;
constexpr int ROOK_BEHIND_PASSER_EG = 32;

// Connected passed pawns. Two passers on adjacent files that are close enough
// in rank to defend each other are far stronger than the same two pawns on
// unrelated files: each covers the other's push and together they stretch the
// enemy king and pieces across two files at once. Scored per pawn (a connected
// pair earns the bonus twice) and mostly in the endgame, where the passers are
// the decisive asset.
constexpr int CONNECTED_PASSER_MG = 12;
constexpr int CONNECTED_PASSER_EG = 24;

// Mobility, in centipawns per reachable square, by piece type. Knights and
// bishops have few moves and every one matters; a queen has many, so counting
// each of them at the same rate as a knight's would swamp the score.
constexpr int MOB_MG[PIECE_TYPE_NB] = {0, 0, 4, 3, 2, 1, 0};
constexpr int MOB_EG[PIECE_TYPE_NB] = {0, 0, 4, 3, 4, 2, 0};

// King shelter: a file beside the king with no friendly pawn on it is the
// highway an enemy rook or queen uses. Fully open (no pawn of either colour)
// is worse than semi-open (only the enemy pawn is gone).
constexpr int KING_OPEN_FILE_MG = 25;
constexpr int KING_SEMI_OPEN_FILE_MG = 13;

constexpr uint64_t FILE_A_BB = 0x0101010101010101ULL;
constexpr uint64_t FILE_H_BB = 0x8080808080808080ULL;

// Precomputed file/span masks. Built once at static-initialisation time.
struct Masks {
    static bool onBoard(int sq) {
        return sq >= 0 && sq < BOARD_SIZE && isOnBoard(sq);
    }
    uint64_t fileMask[8];        // all squares on a file
    uint64_t adjacent[8];        // fileMask[f-1] | fileMask[f] | fileMask[f+1]
    uint64_t passed[COLOR_NB][BOARD_SIZE];  // enemy stop-squares for a pawn here

    // Attack sets by dense bit index (a1 = 0), so mobility can be counted with
    // one popcount instead of a per-square shift loop. `kingAtt` is the eight
    // neighbouring squares (a king's move set), used to build a king's "zone".
    uint64_t knightAtt[64];
    uint64_t kingAtt[64];
    // Sliding rays from each square, one per direction, ending at the board
    // edge. Direction order: 0:+1 1:+8 2:+9 3:+7 4:-1 5:-8 6:-9 7:-7 (bit-index
    // steps). Directions 0..3 increase the bit index, 4..7 decrease it.
    uint64_t ray[64][8];

    Masks() {
        for (int f = 0; f < 8; ++f) fileMask[f] = 0x0101010101010101ULL << f;
        for (int f = 0; f < 8; ++f) {
            adjacent[f] = fileMask[f];
            if (f > 0) adjacent[f] |= fileMask[f - 1];
            if (f < 7) adjacent[f] |= fileMask[f + 1];
        }
        for (int c = 0; c < COLOR_NB; ++c) {
            for (int sq = 0; sq < BOARD_SIZE; ++sq) {
                if (!isOnBoard(sq)) { passed[c][sq] = 0; continue; }
                int f = fileOf(sq), r = rankOf(sq);
                uint64_t span = 0;
                for (int rr = r + 1; rr <= 7; ++rr) {
                    uint64_t rankMask = 0xFFULL << (8 * rr);
                    span |= rankMask & adjacent[f];
                }
                // For Black, a pawn moves down the board, so mirror the span.
                passed[c][sq] = (c == WHITE) ? span : 0;
                if (c == BLACK) {
                    span = 0;
                    for (int rr = 0; rr < r; ++rr) {
                        uint64_t rankMask = 0xFFULL << (8 * rr);
                        span |= rankMask & adjacent[f];
                    }
                    passed[c][sq] = span;
                }
            }
        }
        // Knight attack sets and sliding rays, keyed by dense bit index.
        static const int kOff[8] = {-18, -33, -31, -14, 14, 31, 33, 18};
        static const int rOff[8]  = {1, 16, 17, 15, -1, -16, -17, -15};
        for (int bi = 0; bi < 64; ++bi) {
            int sq = squareOfBitIndex(bi);
            uint64_t k = 0;
            for (int i = 0; i < 8; ++i) {
                int a = sq + kOff[i];
                if (onBoard(a)) k |= bitOf(a);
            }
            knightAtt[bi] = k;
            uint64_t g = 0;
            for (int i = 0; i < 8; ++i) {
                int a = sq + rOff[i];  // king steps are the rook offsets
                if (onBoard(a)) g |= bitOf(a);
            }
            kingAtt[bi] = g;
            for (int d = 0; d < 8; ++d) {
                uint64_t m = 0;
                for (int to = sq + rOff[d]; onBoard(to); to += rOff[d]) m |= bitOf(to);
                ray[bi][d] = m;
            }
        }
    }
};
const Masks M;

inline int tableIndexWhite(int sq) { return (7 - rankOf(sq)) * 8 + fileOf(sq); }
inline int tableIndexBlack(int sq) { return rankOf(sq) * 8 + fileOf(sq); }
inline int tableIndexFor(Color c, int sq) {
    return c == WHITE ? tableIndexWhite(sq) : tableIndexBlack(sq);
}
inline int relativeRank(Color c, int sq) {
    return c == WHITE ? rankOf(sq) : 7 - rankOf(sq);
}

// Chebyshev (king-move) distance between two 0x88 squares.
inline int chebyshev(int a, int b) {
    const int df = fileOf(a) - fileOf(b);
    const int dr = rankOf(a) - rankOf(b);
    return std::max(df < 0 ? -df : df, dr < 0 ? -dr : dr);
}

inline int taper(int mg, int eg, int phase) {
    return (mg * phase + eg * (TOTAL_PHASE - phase)) / TOTAL_PHASE;
}

inline int popcount(uint64_t b) { return __builtin_popcountll(b); }

// Squares a sliding piece on `sq` attacks, built with one ray mask per
// direction. The result keeps the blocker square (an enemy there is a capture)
// and drops only the squares beyond it. Mobility counts the result minus the
// piece's own colour; king safety intersects it with a king's zone.
inline uint64_t slidingAttacks(const Position& pos, int sq, PieceType pt) {
    const uint64_t occ = pos.occupiedBB();
    const int bi = bitIndexOf(sq);
    uint64_t attacks = 0;
    const uint64_t* rays = M.ray[bi];
    auto rayAttack = [&](int d) {
        const uint64_t r = rays[d];
        const uint64_t blockers = r & occ;
        if (!blockers) return r;
        const int b = (d < 4) ? __builtin_ctzll(blockers) : 63 - __builtin_clzll(blockers);
        // Keep the blocker square itself (an enemy there is a capture); drop
        // only the squares strictly beyond it. The ray's bits are ordered along
        // the direction, so this is a bit-index range: `<= b` increasing, `>= b`
        // decreasing. Masking avoids the second, randomly-indexed ray[] load
        // the previous `r & ~M.ray[b][d]` performed per direction.
        return (d < 4) ? (r & (uint64_t)(~0ULL >> (63 - b)))
                       : (r & (uint64_t)(~0ULL << b));
    };
    if (pt == BISHOP) {
        attacks = rayAttack(2) | rayAttack(3) | rayAttack(6) | rayAttack(7);
    } else if (pt == ROOK) {
        attacks = rayAttack(0) | rayAttack(1) | rayAttack(4) | rayAttack(5);
    } else {  // QUEEN
        for (int d = 0; d < 8; ++d) attacks |= rayAttack(d);
    }
    return attacks;
}

}  // namespace

static int evaluateRaw(const Position& pos) {
    if (halfkp::enabled()) return halfkp::evaluate(pos);
    if (nnue::enabled()) return nnue::evaluate(pos.nnueAccumulator(), pos.sideToMove());
    const Color us = pos.sideToMove();
    const Color them = ~us;

    const uint64_t ourPawns = pos.pieceBB(PAWN) & pos.colorBB(us);
    const uint64_t theirPawns = pos.pieceBB(PAWN) & pos.colorBB(them);

    // Pawn-cover maps, built once and reused by the threat term below. A pawn
    // attack on a piece is worth something even when the piece is defended: a
    // pawn is the cheapest attacker, so the exchange wins material, and the
    // attacked piece must move or be traded away.
    const uint64_t whitePawns = (us == WHITE) ? ourPawns : theirPawns;
    const uint64_t blackPawns = (us == WHITE) ? theirPawns : ourPawns;
    uint64_t pawnAtt[COLOR_NB];
    pawnAtt[WHITE] = ((whitePawns & ~FILE_A_BB) << 7) | ((whitePawns & ~FILE_H_BB) << 9);
    pawnAtt[BLACK] = ((blackPawns & ~FILE_H_BB) >> 7) | ((blackPawns & ~FILE_A_BB) >> 9);

    int mg = 0, eg = 0;
    int phase = 0;
    uint64_t passed[COLOR_NB] = {0, 0};  // passed pawns, per colour

    // --- Material + piece-square + mobility --------------------------------
    // Walk each piece type's bitboard directly instead of every occupied
    // square, so the scan does not revisit the board for a piece type and does
    // not pay a per-square switch. The arithmetic is identical to the old
    // per-square accumulation.
    //
    // Each piece's attacks are built once and kept: mobility counts them, and
    // the king-safety term below reuses them to ask how many enemy pieces bear
    // down on a king's zone, so nothing is generated twice.
    uint64_t attacks[COLOR_NB][PIECE_TYPE_NB];
    uint64_t minorAtt[COLOR_NB] = {0, 0};  // knight+bishop attack sets, per colour

    // Mobility area: the squares a piece of colour `c` can usefully move to.
    // Own pieces are excluded (a piece gains nothing by being blocked by its
    // own army), and so are squares an enemy pawn controls: a piece whose only
    // "moves" are onto pawn-covered squares is not really mobile, and counting
    // those squares overstated the mobility of pieces being pushed back by the
    // enemy pawn chain. pawnAtt was built above, so this is one AND per colour.
    uint64_t mobArea[COLOR_NB];
    for (Color c : {us, them}) mobArea[c] = ~(pos.colorBB(c) | pawnAtt[~c]);

    // Space: the central squares on the second to fourth ranks from each side.
    // A square no enemy pawn controls is one our pieces can use freely, so a
    // side that owns more of them has more room to manoeuvre. Built once.
    uint64_t spaceArea[COLOR_NB] = {0, 0};
    for (Color c : {us, them}) {
        const int lo = (c == WHITE) ? 1 : 4;
        const int hi = (c == WHITE) ? 3 : 6;
        for (int r = lo; r <= hi; ++r)
            for (int f = 2; f <= 5; ++f) spaceArea[c] |= bitOf(makeSquare(f, r));
    }
    for (Color c : {us, them}) {
        const int sign = (c == us) ? 1 : -1;
        const uint64_t enemyPawns = (c == us) ? theirPawns : ourPawns;
        for (int pt = PAWN; pt <= QUEEN; ++pt) attacks[c][pt] = 0;

        const int ksq = pos.kingSquare(c);
        if (ksq != SQ_NONE) {
            const int idx = tableIndexFor(c, ksq);
            mg += sign * KING_MG_TABLE[idx];
            eg += sign * KING_EG_TABLE[idx];
            attacks[c][KING] = M.kingAtt[bitIndexOf(ksq)];
        }

        // The pawn attack set is just the precomputed pawnAtt map: every square
        // a pawn attacks is a diagonal neighbour, hence already inside that
        // pawn's king-move neighbourhood, so the old per-pawn
        // `pawnAtt[c] & kingAtt[sq]` intersected the map with a superset and the
        // union over the pawns came back to pawnAtt[c]. Assigning it once drops
        // a table load and an AND per pawn from the hottest loop in evaluate().
        attacks[c][PAWN] = pawnAtt[c];

        for (uint64_t bb = pos.colorBB(c) & pos.pieceBB(PAWN); bb; bb &= bb - 1) {
            const int sq = squareOfBitIndex(__builtin_ctzll(bb));
            const int idx = tableIndexFor(c, sq);
            mg += sign * (MG_VALUE[PAWN] + PAWN_MG_TABLE[idx]);
            eg += sign * (EG_VALUE[PAWN] + PAWN_EG_TABLE[idx]);
            if (!(enemyPawns & M.passed[c][sq])) {
                const int r = relativeRank(c, sq);
                int pmg = PASSED_MG[r], peg = PASSED_EG[r];
                // A passer with a piece (either colour) sitting on its stop
                // square cannot advance at all; it still cramps the enemy, but
                // it is worth far less than one with a clear path. This also
                // catches the rear pawn of a doubled pair, which the passed
                // test cannot see (its own pawn blocks it, not an enemy one).
                const int stop = (c == WHITE) ? sq + 16 : sq - 16;
                if (pos.pieceOn(stop) != NO_PIECE) { pmg /= 2; peg /= 2; }
                mg += sign * pmg;
                eg += sign * peg;
                passed[c] |= bitOf(sq);
            }
        }

        for (uint64_t bb = pos.colorBB(c) & pos.pieceBB(KNIGHT); bb; bb &= bb - 1) {
            const int sq = squareOfBitIndex(__builtin_ctzll(bb));
            const int idx = tableIndexFor(c, sq);
            phase += PHASE_WEIGHT[KNIGHT];
            mg += sign * (MG_VALUE[KNIGHT] + KNIGHT_MG_TABLE[idx]);
            eg += sign * (EG_VALUE[KNIGHT] + KNIGHT_EG_TABLE[idx]);
            const uint64_t a = M.knightAtt[bitIndexOf(sq)];
            attacks[c][KNIGHT] |= a;
            minorAtt[c] |= a;
            const int m = popcount(a & mobArea[c]);
            mg += sign * m * MOB_MG[KNIGHT];
            eg += sign * m * MOB_EG[KNIGHT];
        }

        for (uint64_t bb = pos.colorBB(c) & pos.pieceBB(BISHOP); bb; bb &= bb - 1) {
            const int sq = squareOfBitIndex(__builtin_ctzll(bb));
            const int idx = tableIndexFor(c, sq);
            phase += PHASE_WEIGHT[BISHOP];
            mg += sign * (MG_VALUE[BISHOP] + BISHOP_MG_TABLE[idx]);
            eg += sign * (EG_VALUE[BISHOP] + BISHOP_EG_TABLE[idx]);
            const uint64_t a = slidingAttacks(pos, sq, BISHOP);
            attacks[c][BISHOP] |= a;
            minorAtt[c] |= a;
            const int m = popcount(a & mobArea[c]);
            mg += sign * m * MOB_MG[BISHOP];
            eg += sign * m * MOB_EG[BISHOP];
        }

        for (uint64_t bb = pos.colorBB(c) & pos.pieceBB(ROOK); bb; bb &= bb - 1) {
            const int sq = squareOfBitIndex(__builtin_ctzll(bb));
            const int idx = tableIndexFor(c, sq);
            phase += PHASE_WEIGHT[ROOK];
            mg += sign * (MG_VALUE[ROOK] + ROOK_MG_TABLE[idx]);
            eg += sign * (EG_VALUE[ROOK] + ROOK_EG_TABLE[idx]);
            const uint64_t a = slidingAttacks(pos, sq, ROOK);
            attacks[c][ROOK] |= a;
            const int m = popcount(a & mobArea[c]);
            mg += sign * m * MOB_MG[ROOK];
            eg += sign * m * MOB_EG[ROOK];
        }

        for (uint64_t bb = pos.colorBB(c) & pos.pieceBB(QUEEN); bb; bb &= bb - 1) {
            const int sq = squareOfBitIndex(__builtin_ctzll(bb));
            const int idx = tableIndexFor(c, sq);
            phase += PHASE_WEIGHT[QUEEN];
            mg += sign * (MG_VALUE[QUEEN] + QUEEN_MG_TABLE[idx]);
            eg += sign * (EG_VALUE[QUEEN] + QUEEN_EG_TABLE[idx]);
            const uint64_t a = slidingAttacks(pos, sq, QUEEN);
            attacks[c][QUEEN] |= a;
            const int m = popcount(a & mobArea[c]);
            mg += sign * m * MOB_MG[QUEEN];
            eg += sign * m * MOB_EG[QUEEN];
        }
    }

    // --- Threats: pieces attacked by an enemy pawn ---------------------------
    // The per-colour pawn attack sets were already built above as `pawnAtt`,
    // so reuse them instead of shifting the pawn bitboards a second time.
    {
        for (Color c : {us, them}) {
            const int sign = (c == us) ? -1 : 1;
            const uint64_t att = pawnAtt[~c];
            for (PieceType pt : {KNIGHT, BISHOP, ROOK, QUEEN}) {
                const int n = popcount(pos.pieceBB(pt) & pos.colorBB(c) & att);
                if (!n) continue;
                mg += sign * n * THREAT_PAWN_MG[pt];
                eg += sign * n * THREAT_PAWN_EG[pt];
            }
        }
    }

    // --- Threats: rooks and queens attacked by an enemy minor -----------------
    // A knight or bishop hitting a rook or queen is a real liability that the
    // static score should see: the attack sets were already built for mobility,
    // so each test is one bitboard AND. Minor-on-minor is skipped (roughly
    // even trades) and so are pawns (covered by the term above).
    {
        for (Color c : {us, them}) {
            const int sign = (c == us) ? -1 : 1;
            const uint64_t att = minorAtt[~c];
            for (PieceType pt : {ROOK, QUEEN}) {
                const int n = popcount(pos.pieceBB(pt) & pos.colorBB(c) & att);
                if (!n) continue;
                mg += sign * n * THREAT_MINOR_MG[pt];
                eg += sign * n * THREAT_MINOR_EG[pt];
            }
        }
    }

    // --- Knight outposts ----------------------------------------------------
    // A knight is on an outpost when one of our pawns defends its square and no
    // enemy pawn can attack it, so it cannot be evicted by a pawn. Both pawn
    // attack maps were built above, so each test is two bitboard ANDs; the
    // relative-rank range keeps the bonus off a knight still on its own back
    // ranks, where "no enemy pawn attacks it" is trivially true.
    {
        for (Color c : {us, them}) {
            const int sign = (c == us) ? 1 : -1;
            uint64_t knights = pos.pieceBB(KNIGHT) & pos.colorBB(c);
            if (!knights) continue;
            const uint64_t defended = pawnAtt[c];
            const uint64_t attacked = pawnAtt[~c];
            const uint64_t good = defended & ~attacked;
            if (!good) continue;
            for (uint64_t bb = knights & good; bb; bb &= bb - 1) {
                const int sq = squareOfBitIndex(__builtin_ctzll(bb));
                const int r = relativeRank(c, sq);
                if (r < 2 || r > 5) continue;
                mg += sign * OUTPOST_MG;
                eg += sign * OUTPOST_EG;
            }
        }
    }

    // --- Space --------------------------------------------------------------
    // mobArea already removes our own pieces and every square an enemy pawn
    // controls, so the intersection counts the central squares we can actually
    // use. Worth more in the middlegame, where the extra room lets pieces
    // switch wings; nearly nothing once the board is empty.
    for (Color c : {us, them}) {
        const int sign = (c == us) ? 1 : -1;
        const int n = popcount(mobArea[c] & spaceArea[c]);
        mg += sign * n * 4;
        eg += sign * n * 2;
    }

    // --- Bishop pair --------------------------------------------------------
    {
        int usBishops = popcount(pos.pieceBB(BISHOP) & pos.colorBB(us));
        int themBishops = popcount(pos.pieceBB(BISHOP) & pos.colorBB(them));
        if (usBishops >= 2) { mg += 30; eg += 50; }
        if (themBishops >= 2) { mg -= 30; eg -= 50; }
    }

    // --- Pawn structure: doubled and isolated pawns -------------------------
    for (Color c : {us, them}) {
        const int sign = (c == us) ? 1 : -1;
        uint64_t bb = pos.colorBB(c) & pos.pieceBB(PAWN);
        for (int f = 0; f < 8; ++f) {
            int count = popcount(bb & M.fileMask[f]);
            if (count > 1) { mg += sign * -12 * (count - 1); eg += sign * -22 * (count - 1); }
            if (count > 0 && !(bb & (M.adjacent[f] & ~M.fileMask[f]))) {
                mg += sign * -14; eg += sign * -18;
            }
        }
    }

    // --- Pawn structure: connected (defended) pawns -------------------------
    // A pawn defended by a friendly pawn cannot be won by a single enemy piece
    // and can safely advance, so it is worth more than a loose one. The doubled
    // and isolated penalties above only punish weakness; this is the matching
    // positive term, and it uses the pawn attack maps already built for the
    // threat and outpost terms.
    for (Color c : {us, them}) {
        const int sign = (c == us) ? 1 : -1;
        const uint64_t bb = pos.colorBB(c) & pos.pieceBB(PAWN);
        int n = popcount(bb & pawnAtt[c]);
        if (n) { mg += sign * 9 * n; eg += sign * 6 * n; }
    }

    // --- Rooks on open and semi-open files ----------------------------------
    for (Color c : {us, them}) {
        const int sign = (c == us) ? 1 : -1;
        uint64_t rooks = pos.pieceBB(ROOK) & pos.colorBB(c);
        for (; rooks; rooks &= rooks - 1) {
            int sq = squareOfBitIndex(__builtin_ctzll(rooks));
            uint64_t onFile = M.fileMask[fileOf(sq)] & pos.pieceBB(PAWN);
            if (!onFile) { mg += sign * 26; eg += sign * 12; }
            else if (!(onFile & pos.colorBB(c))) { mg += sign * 12; eg += sign * 6; }
            // Rook on the 7th rank (the enemy's second rank). It is worth extra
            // when the enemy king is cut off on its back rank or enemy pawns are
            // still there to be won, which is the position the term is about; a
            // rook that has merely advanced is not rewarded.
            if (relativeRank(c, sq) == 6) {
                const int ek = pos.kingSquare(~c);
                const uint64_t enemyPawns = (c == WHITE) ? blackPawns : whitePawns;
                const uint64_t rank7 = (c == WHITE) ? (0xFFULL << 48) : (0xFFULL << 8);
                if ((ek != SQ_NONE && relativeRank(~c, ek) == 7) || (enemyPawns & rank7)) {
                    mg += sign * ROOK7_MG;
                    eg += sign * ROOK7_EG;
                }
            }
            // Rook behind one of our own passed pawns, on the same file: the
            // classic escort, worth the bonus once, however many passers the
            // file holds (a doubled pair shares one rook).
            for (uint64_t pb = passed[c] & M.fileMask[fileOf(sq)]; pb; pb &= pb - 1) {
                const int psq = squareOfBitIndex(__builtin_ctzll(pb));
                if (relativeRank(c, sq) < relativeRank(c, psq)) {
                    mg += sign * ROOK_BEHIND_PASSER_MG;
                    eg += sign * ROOK_BEHIND_PASSER_EG;
                    break;
                }
            }
        }
    }

    // --- King pawn shield (middlegame only) ---------------------------------
    if (phase > 8) {
        for (Color c : {us, them}) {
            const int sign = (c == us) ? 1 : -1;
            int ksq = pos.kingSquare(c);
            if (ksq == SQ_NONE) continue;
            int rank = rankOf(ksq);
            int shieldRank = (c == WHITE) ? rank + 1 : rank - 1;
            if (shieldRank < 0 || shieldRank > 7) continue;
            uint64_t pawns = pos.colorBB(c) & pos.pieceBB(PAWN);
            int shield = 0;
            for (int df = -1; df <= 1; ++df) {
                int f = fileOf(ksq) + df;
                if (f < 0 || f > 7) continue;
                if (pawns & bitOf(makeSquare(f, shieldRank))) ++shield;
            }
            mg += sign * (shield - 2) * 12;
        }
    }

    // --- King shelter: open and semi-open files beside the king -------------
    // The shield term only looks at the rank directly in front of the king, so
    // it does not notice a file in the king's zone that has been cleared for
    // good (the pawn is gone, not merely advanced) or one whose pawn has
    // already been traded off. An open file beside the king is where an enemy
    // rook or queen breaks in, so penalise it, and a semi-open one (only the
    // enemy pawn is gone) less. Only for a king still sitting behind its own
    // pawns: an active king is not sheltering behind anything. Middlegame only,
    // since with the heavy pieces traded there is nothing to invade with.
    if (phase > 8) {
        for (Color c : {us, them}) {
            const int sign = (c == us) ? 1 : -1;
            const int ksq = pos.kingSquare(c);
            if (ksq == SQ_NONE) continue;
            if (relativeRank(c, ksq) > 1) continue;
            const uint64_t ownPawns = pos.colorBB(c) & pos.pieceBB(PAWN);
            const uint64_t theirPawnsOnFiles = pos.colorBB(~c) & pos.pieceBB(PAWN);
            const int kf = fileOf(ksq);
            for (int df = -1; df <= 1; ++df) {
                const int f = kf + df;
                if (f < 0 || f > 7) continue;
                if (ownPawns & M.fileMask[f]) continue;
                mg += sign * ((theirPawnsOnFiles & M.fileMask[f]) ? -KING_SEMI_OPEN_FILE_MG
                                                                 : -KING_OPEN_FILE_MG);
            }
        }
    }

    // --- King safety: enemy pieces bearing down on the king's zone -----------
    // The shield term above only sees the pawns in front of the king. This one
    // counts the enemy pieces whose attack set reaches the king's eight
    // neighbouring squares, weighting the more dangerous pieces higher, and
    // squares the total: a lone attacker is harmless, but two or three pieces
    // converging on the king is a real threat. Middlegame only (scaled by
    // phase), because with the heavy pieces traded there is nothing to attack
    // with and the king is a fighting piece instead.
    if (phase > 8) {
        for (Color c : {us, them}) {
            const int ksq = pos.kingSquare(c);
            if (ksq == SQ_NONE) continue;
            const uint64_t zone = M.kingAtt[bitIndexOf(ksq)];
            const uint64_t* atk = attacks[~c];
            int w = 0;
            if (atk[PAWN] & zone)   w += 1;
            if (atk[KNIGHT] & zone) w += 2;
            if (atk[BISHOP] & zone) w += 2;
            if (atk[ROOK] & zone)   w += 3;
            if (atk[QUEEN] & zone)  w += 5;
            if (w) {
                const int sign = (c == us) ? -1 : 1;
                int safety = w * w * 2;
                if (safety > 128) safety = 128;
                mg += sign * safety;
            }
        }
    }

    // --- Mobility -----------------------------------------------------------
    // --- Passed pawns and king proximity (endgame) --------------------------
    // The passer's own king wants to escort it; the enemy king wants to catch
    // it. Only meaningful once the board is mostly empty, and scaled so the
    // term stays small relative to the passed-pawn value itself.
    if (phase <= 12) {
        for (Color c : {us, them}) {
            if (!passed[c]) continue;
            const int sign = (c == us) ? 1 : -1;
            const int ownK = pos.kingSquare(c);
            const int oppK = pos.kingSquare(~c);
            for (uint64_t bb = passed[c]; bb; bb &= bb - 1) {
                const int sq = squareOfBitIndex(__builtin_ctzll(bb));
                const int r = relativeRank(c, sq);
                const int pushSq = (c == WHITE) ? sq + 16 : sq - 16;
                const int escort = 4 * r * (7 - chebyshev(ownK, pushSq));  // own king close is good
                const int block = 2 * r * (7 - chebyshev(oppK, pushSq));   // enemy king close is bad
                eg += sign * (escort - block) / 8;
            }
        }
    }

    // --- Connected passed pawns ---------------------------------------------
    // `passed[c]` was built above, so each test is a couple of bitboard ANDs
    // and a short rank scan. Two passers are "connected" when they sit on
    // adjacent files and within one relative rank of each other, i.e. close
    // enough that each can defend the other's advance.
    for (Color c : {us, them}) {
        if (!passed[c]) continue;
        const int sign = (c == us) ? 1 : -1;
        for (uint64_t bb = passed[c]; bb; bb &= bb - 1) {
            const int sq = squareOfBitIndex(__builtin_ctzll(bb));
            const int f = fileOf(sq);
            const int r = relativeRank(c, sq);
            const uint64_t neighbours = passed[c] & M.adjacent[f] & ~M.fileMask[f];
            bool connected = false;
            for (uint64_t nb = neighbours; nb; nb &= nb - 1) {
                const int dr = relativeRank(c, squareOfBitIndex(__builtin_ctzll(nb))) - r;
                if (dr >= -1 && dr <= 1) { connected = true; break; }
            }
            if (connected) {
                mg += sign * CONNECTED_PASSER_MG;
                eg += sign * CONNECTED_PASSER_EG;
            }
        }
    }

    // Tempo: a small edge for the side that has the move.
    mg += 10;

    // `mg`/`eg` are already accumulated from the side to move's point of view
    // (each term is signed by `c == us`), so no extra colour flip is needed.
    return taper(mg, eg, phase);
}

int evaluate(const Position& pos) {
    // The static score is a pure function of the position, and the same
    // position is reached again and again through transpositions -- most often
    // in quiescence, where the same captures arrive in a different order. A
    // direct-mapped memo of the score skips the NNUE forward pass on those
    // repeats. The key is the full Zobrist hash, so a hit is the same position
    // and the cached score is exact.
    struct Entry {
        uint64_t key = 0;  // 0 marks an empty slot; a real key is tagged off 0
        int32_t score = 0;
    };
    // Four ways per set. The hit rate was limited by capacity rather than
    // associativity: a search visits far more distinct positions than the old
    // 8192-entry (128 KiB) table held, so most lookups missed. At 4 MiB the
    // memo skips the NNUE forward pass often enough to be worth the memory
    // (see AGENTS.md), while still being a small fraction of the hash table.
    static constexpr size_t SETS = 1 << 16;
    static constexpr int WAYS = 4;
    struct Cache {
        std::array<Entry, SETS * WAYS> slots{};
        std::array<uint8_t, SETS> victim{};
    };
    static thread_local Cache cache;
    const uint64_t k = pos.key();
    const uint64_t tagged = k ? k : 1;
    const size_t set = (k ^ (k >> 32)) & (SETS - 1);
    Entry* ways = &cache.slots[set * WAYS];
    for (int i = 0; i < WAYS; ++i)
        if (ways[i].key == tagged) return ways[i].score;
    const int score = evaluateRaw(pos);
    uint8_t& v = cache.victim[set];
    Entry& e = ways[v & (WAYS - 1)];
    ++v;  // round-robin replacement within the set
    e.key = tagged;
    e.score = score;
    return score;
}

}  // namespace seger
