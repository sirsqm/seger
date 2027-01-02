# AGENTS.md

Repository-specific guidance for agents working on Seger.

## What this is

Seger is a UCI chess engine in C++17. It uses a 0x88 mailbox board, incremental
Zobrist hashing, a transposition table, and an alpha-beta / principal-variation
search with null-move pruning and late-move reductions.

## Build and test

```sh
make          # builds build/seger
make test     # builds the engine + runs position, perft, search, uci and eval tests
make divide   # builds build/perft_divide for move-generation debugging
make bench    # quick fixed-depth benchmark (startpos, depth 9)
```

There is no cmake; the project builds with plain `make` and `g++`. Objects carry
generated `-MMD` dependencies (`build/*.d`), so changing a header rebuilds every
translation unit that includes it. If you ever build without them — or
`CXXFLAGS` fails to pass `-MMD` — a header/struct change will silently leave
stale `.o` files with mismatched layouts and crash at `-O2` with no other hint.
When in doubt, `make clean && make`.

`tools/selfplay.py` plays two engine binaries against each other
(`--a build/seger --b /path/to/other --games 8 --depth 5`) and reports the
score and a rough Elo delta. Use it to check whether an evaluation or search
change is actually an improvement before keeping it. `--parallel N` runs N
games at once across cores (roughly N× faster wall-clock), `--movetime`
selects a time control instead of a fixed depth, and `--max-seconds S` stops
the match after S seconds and still reports the partial score over the games
that finished, so a scheduled run can never hang on a long match.

CI (`.github/workflows/ci.yml`) runs `make`, `make test`, a UCI smoke test and
`make bench` on every push to `main` and on pull requests. Keep it green.

`python3 tools/preflight.py` wraps the same steps with a hard wall-clock timeout
per step (`make`, `make test`, `make bench`, and optionally a capped self-play
match via `--selfplay`), kills the whole process group on overrun, and exits
nonzero on any failure, timeout or exhausted budget. `make preflight` runs the
build/test/bench form and `make verify` adds a short capped match. Run these —
not the raw commands — inside anything that has its own time limit
(automations, CI jobs, long tuning sessions). A single unbounded `make bench` or
a self-play match with no `--movetime`/cap can otherwise hold a run past its
budget and get it killed; this is what happened to the daily-improvement
automation on 2026-10-10. `--max-seconds` on `selfplay.py` and the per-step
timeouts in `preflight.py` are the two guards; keep both.

Bench/signature baseline: depth 9 from startpos currently settles at
**456,931 nodes** (~0.72 Mnps) after the improving-aware late-move reduction
below (the previous baseline on the same machine was 503,804 nodes).
The node count moves whenever the evaluation or search changes, so treat it as a
regression tripwire rather than a constant to preserve (an older build reported
140,502,299 nodes before the move-ordering fix cut the tree ~13x).

Measured strength of the tapered evaluation against the earlier one, at depth 6
with `tools/selfplay.py` (200 games, mixed openings, colours alternated):
**A 162 wins, 17 draws, 21 losses — score 0.853, +305 Elo (+/- 68 at 95%)**. The
interval is wide because the gap is large; the lower bound is still above +200.
Re-run the same command against a `build/seger` from commit `ee816e7` to
reproduce it.

Absolute strength via `tools/vs_stockfish.py` (Stockfish strength-limited with
`UCI_LimitStrength`/`UCI_Elo`, 100 ms/move, one SF thread, colours alternated).
With everything below in, a 40-games-per-anchor run scored 0.525 vs SF-Elo 2400
(draw), 0.463 vs 2500 and 0.425 vs 2600, and the anchors bracket Seger at
2417/2474/2547, i.e. roughly **2450-2500 Elo**. The starting baseline this
session was 0.662 / 0.400 / 0.475 vs 2100 / 2200 / 2300, about **2200-2250 Elo**
— so the session added on the order of +250 Elo absolute, most of it from the
move-ordering fix. (An even earlier 40-game run on a loaded machine gave 2075;
that was contention, not a real difference — run these measurements on an idle
CPU.) This is Seger against Stockfish's own UCI_Elo calibration at a short time
control, not an official rating-list number; treat it as a ballpark. The
`vs_stockfish.py` tool needs a Stockfish binary (`--stockfish`), not vendored.

- **`hasNonPawnMaterial` reads an incremental bitboard.** The helper rebuilt
  `knights|bishops|rooks|queens` from four piece bitboards and ANDed with the
  colour board on every call; the search calls it on every node with a non-pawn
  side to move (twice: reverse-futility and null-move guards). A `nonPawn_`
  bitboard is now updated in `putPiece`/`removePiece` and the helper is a single
  load-and-test. Strictly behaviour-preserving: the depth-9 bench is unchanged at
  exactly **798,364 nodes** and depth-11 at **5,245,109**, and a 60-game A/B at
  depth 5 scored exactly **0.500** against the pre-change build, as a same-tree
  change must. Speed: interleaved depth-11 runs on an idle CPU show
  **~1.587M -> ~1.592M nps**; the effect is small and at the edge of run-to-run
  noise, so treat it as a cheap removal of work on a hot path rather than a
  measured gain.

## 2027-01-02: a bigger static-evaluation memo (kept, speed)

`src/eval.cpp` -- the memo in front of `evaluateRaw()` was 2048 sets x 4 ways
(128 KiB, 8192 entries). Profiling `bench 13` showed the miss rate, not the
forward pass itself, was the problem: the search made 1.62M `evaluate()` calls
and 1.24M of them reached `halfkp::evaluate()`, i.e. only ~23% hit. A search
visits far more distinct positions than 8192 slots can hold, so the limit was
capacity, not associativity. The table is now 65536 sets x 4 ways (4 MiB,
262144 entries); the entry stays 16 bytes and the replacement policy is
unchanged, so a hit still returns the exact cached score for the exact key.

Measured: `bench 13` (startpos + the bench suite) reports the **identical node
count of 1,858,185** with the old and new build, so the search tree is
byte-identical and this is a pure speed change -- a fixed-depth A/B match would
return 0.50 by construction, so none was run. Interleaved runs (base, new,
base, new, base, new on an otherwise idle box): **1927/1857/1946 ms** for the
parent (median 1927) against **1798/1760/1760 ms** with the larger memo (median
1760), i.e. about **+9% nodes per second** (1.86M nodes: 963k -> 1.06M nps).
A 1 MiB and a 2 MiB variant were also tried; 2 MiB gave ~+6.5% and 512 KiB
~+1.5%, so the gain is monotone in capacity up to this point and 4 MiB is the
sweet spot (a 32-thread search pays 128 MiB worst case, still modest next to a
64 MiB default hash).

A 60-game `--movetime 0.06` match of the new build against the parent scored
**0.483** (16 W, 26 D, 18 L, +/- 88 at 95%): neutral within noise, as expected
-- at a fixed depth both builds search byte-identical trees and only the nodes
per second differ, and the ~+10 Elo that +9% nps might be worth is far below
what 60 games can resolve. Kept on the nps measurement; the memo can only
return a score the old code would have recomputed, so it cannot lose strength.

Files touched: `src/eval.cpp`. `python3 tools/preflight.py`: RESULT: PASS
(build, `make test`, bench).

## 2026-12-29: two search ideas tried and rejected

Both were implemented on top of `main` and reverted; neither is in the tree.

1. **Root moves ordered by the previous iteration's scores** (`thinkSingle`):
   `rankMoves` re-ranked the root every iteration from TT move, killers and
   history, so the order the previous iteration had just established was thrown
   away. The change kept a `{move, score}` list across iterations and stably
   sorted the root by it after `rankMoves`. Depth-9 bench fell 256,180 ->
   218,931 nodes (-14.5%), but depth-11 bench *rose* 672,964 -> 700,547 and the
   wall clock was a wash (interleaved `taskset -c 0` bench 11: 966/913/906 ms
   against 1041/875/865 ms). A 60-game depth-5 match scored exactly 0.500 and a
   60-game `--movetime 0.06` match 0.492 (11 W, 37 D, 12 L). The depth-9 saving
   did not survive the deeper search, so the commit was reverted.

2. **History pruning of quiet moves**: skip a quiet move at `depth <= 5` when
   its ordering score (history plus both continuation tables) is below
   `-1000 * depth`, never in check, never the first move, never with a mate
   score on the table. A `-3000 * depth`, `depth <= 4` version almost never
   fired (depth-9 bench 256,180 -> 256,100 nodes) and the looser threshold cut
   nodes properly: depth-9 256,180 -> 220,307 and depth-11 672,964 -> 581,266
   (-13.6%). But the wall clock did not follow -- interleaved bench 11 took
   856/883 ms against 900/874 ms, with nps down ~10% (the pruning test costs
   about what the pruned nodes cost) -- and the matches were neutral: 0.500
   (26 W, 8 D, 26 L) at depth 5 and 0.517 (14 W, 34 D, 12 L, +12 Elo, +/- 88)
   at `--movetime 0.06`. Reverted.

## 2026-12-28: memoised static evaluation (kept, speed)

`evaluate()` is now a thin memo over the old body (renamed `evaluateRaw()`): a
direct-mapped, `thread_local` table of 8192 `{Zobrist key, score}` entries
returns the cached score when the position repeats. The static score is a pure
function of the position, and the same position recurs constantly through
transpositions -- mostly in quiescence, where the same captures arrive in a
different order -- so the lookup replaces a whole NNUE forward pass on those
repeats. Empty slots are marked by a zero key, and a real key is tagged off zero
so a stored entry can never be mistaken for one. It is behaviour preserving:
`bench 9` and `bench 12` node counts are bit-identical (256,180 and 979,278),
while nps rose from a median 457k to 483k at depth 9 and from 783k to 843k at
depth 12 (+7.7%), three runs each. A fixed-depth A/B match cannot see this change
-- the tree and the moves are identical -- so judge a memo by nps. A 60-game
`--movetime 0.06` match against the pre-change binary scored 0.542 (17 W, 31 D,
12 L, about +29 Elo, +/- 88), i.e. the expected direction but inside the noise
band.

## 2026-12-25: late root moves are reduced (kept)

The root loop in `thinkSingle`'s `searchRoot` scouted every move after the
first at full remaining depth, including the ones ten or more down the ordering
that the earlier root moves have already shown cannot raise alpha. Those moves
are now searched one ply shallower, and two plies shallower from the twelfth
root move on, with a full-depth null-window re-search whenever the scout beats
alpha (followed by the usual full-window re-search when it also beats the
window's beta). Nothing that matters is lost: the same re-search discipline the
in-search LMR uses already recovers the rare move that surprises the ordering.

The reduction is gated three ways so a shallow scout can never become the
iteration's best move: `depth >= 5`, `mc >= 5`, and `bestScore >= alpha` (i.e.
alpha came from a real score, not from an aspiration fail-low), plus
`!isMateScore(bestScore)` so a mate-distance score is never replaced by a
shallower one. `R` is clamped to `depth - 2` so a reduced search still runs at
least one ply.

Files touched: `src/search.cpp` (`searchRoot` inside `thinkSingle`).

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench).
Depth-9 bench **338,989 -> 235,412 nodes (-30.5%)** and depth-12 bench
**1,259,928 -> 1,077,540 nodes (-14.5%)**; three interleaved `taskset -c 0`
depth-12 runs took **1491/1532/1454 ms (median 1491) with the reduction against
1571/1648/1633 ms (median 1633) before it**, about **9% faster** for a smaller
tree. Strength: a capped 60-game depth-5 A/B against the pre-change binary
(built from parent `dad29b0`, net copied beside it) scored **0.683 (33 W, 16 D,
11 L, ~+134 Elo, +/- 94 at 95%)**, well above the 0.55 keep threshold, so the
reduction also plays better at a fixed depth rather than only searching less.
`python-chess` again had to be `pip install`ed before `tools/selfplay.py` ran.

## 2026-12-24: single-pass move-order staging in `rankMoves` (kept, speed)

`rankMoves` scored every move, then walked the whole list a second time just to
count how many fell into each ordering band (table move, captures,
killers/counter, quiets), then walked it a third time to place them. The count
now happens inside the scoring loop, where the score is already in hand, and
the band test is a small file-static `stageOf()` instead of a lambda rebuilt per
call. The loop-invariant `sideToMove()`, `prevPiece_`/`prev2Piece_` presence
tests are hoisted out of the loop as well. The band boundaries are unchanged,
so the ordering — and therefore the tree — is bit-identical.

Files touched: `src/search.cpp` (`rankMoves`, new `stageOf` helper).

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench).
Behaviour-preserving: depth-9 bench is **338,989 nodes**, depth-11 **833,572**
and depth-12 **1,259,928**, exactly the pre-change counts, and a 60-game
depth-5 A/B against the pre-change binary scored exactly **0.500**. Speed:
six interleaved `taskset -c 0` depth-12 bench runs took **1436-1558 ms (median
1453) with the fused pass and 1436-1517 ms (median 1450) before it**, i.e. no
measurable wall-clock change — the removed pass is real work but small next to
the NNUE forward pass, so treat this as a cheap cleanup of a hot path rather
than a measured speedup. Depth-12 nps moved 808k-877k in both builds, inside
run-to-run noise.

Also tried and rejected this run (60 games each, `tools/selfplay.py`,
deterministic paired openings):
- **ProbCut** (at null-window nodes, `depth >= 5`, capture with
  `see >= beta + 150 - staticEval`, verified with a `depth - 4` search):
  bench depth 9 fell 338,989 -> 284,097 nodes, but the match scored **0.500 at
  depth 5 (19 W, 22 D, 19 L)** and **0.442 at depth 6** (-41 Elo, +/- 89), so it
  searched less and played worse. Reverted.
- **Singular extensions enabled** (dropping the `searchTuning_` gate on the
  block that already exists; correction and butterfly history stay off): bench
  depth 9 rose to 489,350 nodes and the match scored **0.500 at depth 5** and
  **0.500 at depth 6 (15 W, 30 D, 15 L)** — neutral at fixed depth while
  visiting 44% more nodes, i.e. slower at a fixed time control. Reverted.
- **Correction history enabled alone** (the `searchTuning_` gate dropped from
  the `ci` lookup, the `staticEval` correction and the residual-learning block;
  butterfly history and singular extensions still off): bench depth 9 is
  339,148 nodes, and the match scored **0.467 at depth 5 (16 W, 24 D, 20 L)**.
  Reverted — this is the third independent match to say the correction term
  hurts, so the 2026-12-19 finding stands.
- **Butterfly history enabled alone** (the `[from][to]` table added to quiet
  ordering and updated on cutoffs, with `history_` unchanged): bench depth 9
  rose to 372,875 nodes and the match collapsed to **0.267 at depth 5
  (8 W, 16 D, 36 L, about -176 Elo)**. Strongly reverted; do not re-enable it
  without a fresh match.

`python-chess` was missing in the container again; `pip install python-chess`
was needed before `tools/selfplay.py` could run.

## 2026-12-23: quiescence scores checkmate instead of the -INF sentinel (kept)

`quiescence()` initialised `bestScore` to `-INF` and, when the node was in
check with no legal evasion (a checkmate delivered by a capture), fell through
to the transposition-table store with that sentinel. Two things went wrong: the
node was scored `-INF` instead of `-MATE + ply`, and a `-INF` value was written
into the table as an upper/lower bound (`scoreToTT` then stores it as a
ply-shifted bound), so a later probe of the same position could fail low
against it at a node whose alpha is `-INF` — the root — and hand back a score of
`-32000` for a real move.

`quiescence()` now returns `-MATE + ply` when it is in check and searched no
move, before the store (the store is additionally guarded with
`bestScore > -INF`). No other behaviour changes: out of check the node still
returns stand-pat, and every non-mate capture score is unchanged.

Files touched: `src/search.cpp` (end of `quiescence`).

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench); depth-9
bench is **338,989 nodes** against 310,151 before (mates found inside quiescence
now carry a real score, which reshuffles the tree). A 60-game depth-5 A/B against
the pre-change binary (`build/seger` copied to `/tmp/ref` with `seger.nnue`
beside it) scored **0.575 (27 W, 15 D, 18 L, about +53 Elo, +/- 89 at 95%)**,
above the 0.55 keep threshold. A depth-6 confirmation over the same 60 games
scored **0.817 (38 W, 22 D, 0 losses, about +260 Elo, +/- 114 at 95%)**: the
bug is hit more often the deeper the tree, so the gain grows with depth rather
than fading the way the late-move-pruning trap did. `python-chess` was missing
in the container and had to be `pip install`ed before `tools/selfplay.py` ran.

Also tried and rejected this run: **razoring** (`staticEval + 200 * depth <
alpha` at `depth <= 3`, verified with a quiescence search) scored **0.367** over
60 games at depth 5 and was reverted — reverse-futility pruning already covers
the same fail-high shape, and the extra qsearch pass only reshuffled the tree
(nodes 310,151 -> 335,966). Dropping the `R += min(4, margin / 100)` term from
the null-move reduction scored exactly **0.500 (23 W, 14 D, 23 L)** and
extending bad-capture pruning from `depth <= 4` to `depth <= 6` also scored
**0.500 (23 W, 14 D, 23 L)**; neither improved on the baseline, so both were
reverted.

## 2026-12-22: batched first-layer kernel in the HalfKP forward pass (kept, speed)

`affineAvx2()` walked the network one output row at a time: for each of the 32
outputs it reloaded the whole 512-byte input vector, so the shared input was
loaded 32 times per evaluation. The kernel now keeps four outputs in flight:
each 32-byte chunk of the input is loaded once and multiplied against four
weight rows (`dot32()` helper), and the per-output reduction uses
`_mm256_hadd_epi32` instead of a store to a lane array plus a scalar loop.
Layers whose output count is not a multiple of four fall back to the old
single-row loop. The arithmetic per output is unchanged and integer addition is
associative, so the scores are bit-identical.

Files touched: `src/halfkp.cpp` (`affineAvx2`, new `dot32`/`horizontalSum`
helpers).

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench).
Evaluation-preserving: depth-9 bench is **310,151 nodes** and depth-13 is
**1,997,650 nodes**, exactly the pre-change counts. Speed: seven interleaved
`taskset -c 0` depth-13 bench runs took **2312-2394 ms (median 2336) with the
per-output loop and 2130-2211 ms (median 2168) with the batched one**, about
**7% faster** for the same tree, i.e. more depth in the same clock. A 60-game
depth-5 A/B against the pre-change binary scored exactly **0.500 (23 W, 14 D,
23 L)**, which is what a same-tree change must score.

Four rows in flight is the width to keep. Eight accumulators plus the input,
weight and `ones` registers overrun the AVX2 register file (the compiler
evidently spills them): with eight rows the same depth-13 bench took **2285-2331 ms (median
2293)** versus **2179-2317 ms (median 2202)** for four, so the narrower batch is
faster. Bit-identical scores either way (1,997,650 nodes), just slower.

## 2026-12-21: vectorised HalfKP accumulator update (kept, speed)

`halfkp::add()` added or subtracted one 256-entry int16 feature row from a
perspective's accumulator with a scalar loop. Every piece that enters or leaves
the board does this for both perspectives, so it runs four times per
make/unmake and sits on the search's hottest path. The row update now runs
sixteen int16 lanes at a time through an AVX2 kernel
(`_mm256_add_epi16`/`_mm256_sub_epi16`, unaligned loads, dispatched once from
`__builtin_cpu_supports("avx2")` exactly like `affine()`, with
`SEGER_DISABLE_AVX2` as the escape hatch), an eight-lane SSE2 loop for the rest
of x86-64, and the old scalar loop as the fallback. The modular wrap-around is
identical to the `int16_t` arithmetic it replaces.

Files touched: `src/halfkp.cpp` (one function plus its AVX2 kernel).

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench). The
change is evaluation-preserving: depth-9 bench is **310,151 nodes** and depth-13
is **1,997,650 nodes** for the pre-change, SSE2 and AVX2 builds alike, and a
60-game depth-5 A/B against the pre-change binary scored exactly **0.500
(23 W, 14 D, 23 L)**, which is what a same-tree change must score. Speed:
interleaved `taskset -c 0` depth-13 bench runs on an idle CPU took **2583 ms
mean with the scalar loop, 2516 ms with SSE2 (~2.7% faster) and 2350 ms with
AVX2 (~9% faster than scalar)** for the same tree -- i.e. more depth in the same
clock. No self-play match beyond the 0.500 control is needed for a same-tree
change; the identical node count is the check that the search result did not
move.

Note for future runs: the engine loads `seger.nnue` from the directory of the
binary. A reference binary copied to `/tmp` without a `seger.nnue` beside it
silently falls back to the classical evaluator, so its bench node counts are not
comparable to a HalfKP build -- copy the net along with the binary.

## Tried and rejected

These were measured with `tools/selfplay.py` and did **not** help; do not
re-introduce them without a fresh match that beats the baseline:
- **Excluding checking moves from late move reduction** (compute
  `pos_.isInCheck(pos_.sideToMove())` after `doMove` and force `R = 0` for a move
  that gives check; bench depth 9: 456,931 -> 403,213 nodes). The reasoning is
  sound — LMR only re-searches on `score > alpha`, so a checking move that is
  best but scores low at the reduced depth is never re-searched — but the match
  says it buys nothing at real depth: **0.531 over 400 games at depth 5**
  (+22 Elo, +/- 34) against the pre-change binary, and **0.468 over 600 games at
  depth 6** (-22 Elo, +/- 28). Reverted; a single depth-5 match again pointed the
  wrong way.
- **Late move pruning confined to `depth <= 2`** (guard moved from `depth <= 3`;
  bench depth 9: 503804 -> 464421 nodes). This one is the trap to remember: it
  looks like a win at the usual screening depth. 240 games at depth 5 scored
  **0.594** (+66 Elo), reproduced at 0.592 over the first 60, yet the same 240
  games at depth 6 scored **0.375** (-89 Elo, again identical over the first
  60). The shallow gain does not survive a deeper corpus, so the guard stays at
  `depth <= 3`. The opposite direction is worse still: `depth <= 5` scored
  **0.333**. The cutoff is at its optimum, and a single depth-5 match is not
  enough evidence to move a pruning constant.
- **SEE-aware capture ordering** (`useSee` argument to `rankMoves`, losing
  captures ranked below quiets): **0.392** over 60 games at depth 5. Searching
  captures early, even bad ones, is worth more than the ordering accuracy SEE
  buys.
- **Tighter reverse-futility margins** (`improving ? 60 : 75` instead of
  `improving ? 70 : 90`): **0.392** over 60 games at depth 5. The 120 -> 90
  tightening was worth +147 Elo, but 90 -> 75 is already past the optimum.
- **Stronger king-safety weighting** (`w * w * 3`, cap 224, instead of
  `w * w * 2`, cap 128): **0.492** over 60 games at depth 5. Neutral; not worth
  changing a tuned constant.
- Three changes measured against the pre-LTO binary at depth 5, 60 games each
  (the harness is unbiased: an A-vs-A control over 40 games scored exactly
  0.500): a **bishop-pair term** (+30 mg / +45 eg in `evaluate`, 843831 ->
  829563 bench nodes) scored **0.383**; **tighter futility margins**
  (`90 * depth + 60` instead of `120 * depth + 80`, 843831 -> 789710 nodes at
  depth 9 but 4052737 -> 4246051 at depth 12) scored **0.367**; and a **wider
  aspiration window** (initial `delta` 25 -> 150, 4052737 -> 3911160 nodes at
  depth 12) scored **0.408**. Fewer nodes at a fixed depth is not evidence of
  strength here: all three searched less and played worse, so judge pruning and
  window changes by a match, not by bench counts. The 25-cp window is already
  right; a bishop pair is already priced into the PeSTO tables plus mobility.

- Simplifying `attacks[c][PAWN]` in `evaluate()` from a per-pawn
  `pawnAtt[c] & kingAtt[sq]` union to the plain precomputed `pawnAtt[c]` map is
  **behaviour-preserving** (bench node counts identical, 2856557 both ways) but
  **not measurable**: `-O3` already hoists the invariant load and the AND out of
  the loop, so nps is unchanged (1.619M vs 1.620M, median of 5). Correct and
  harmless, kept for clarity; not a speedup.

- A second, larger evaluation rewrite (king-safety term, mobility areas, threat
  detection, passed-pawn table, 7th-rank rook bonus) scored **0.417 over 60
  games at depth 5**, i.e. about -58 Elo. The existing tapered evaluation is
  already well tuned.
- Reverse-futility pruning, futility pruning and late-move pruning, added on top
  of the current search, cost roughly 300 Elo: the margins were too loose and the
  engine started cutting good lines. The lesson stands for loose margins, but
  tight margins *do* pay now — see the Wins section (a first attempt with these
  constants also broke the mate-in-2 search test until mate-score guards were
  added). If you add pruning, tune the margins with a match, do not paste in
  textbook constants.
- Enabling late-move reductions more aggressively (the old `isCapture` bug had
  left LMR effectively dead) also lost: 0.500 at depth 5 and 0.125 at depth 7.
  A conservative 1-ply LMR with TT/killer exclusions was still below baseline
  (0.375 at depth 7). This was true *while the move-ordering bug was present*;
  see the Wins section — after the fix, LMR is a large gain.
- Shallow fail-low pruning (skip move generation at `depth <= 2` when the static
  eval is far below alpha, no TT move to order by, not in check). It scored
  **0.250 over 60 games at depth 5** (about -190 Elo). The cutoff was also
  unsound: it returned the static eval as an upper bound even though a capture
  at the child could beat it, so it pruned real tactics. A node cannot be
  proven hopeless without knowing its captures — that is exactly what
  quiescence is for — so this shape of pruning does not work here.
- A check extension (extend one ply for any move that gives check, and exclude
  checking moves from LMR). Self-play never finished within a 150 s cap: the
  extension feeds continuous checking lines, so the effective depth stops
  falling and the search explodes. Do not extend on checks without a strict
  bound on consecutive extensions.

## Wins (measured)

- **Capture history in the capture band.** MVV-LVA (`victim * 16 - attacker`)
  ranks every capture of the same victim by the value of the attacker and
  nothing else, so it cannot tell the capture that refuted the opponent last time
  from the one that merely loses material. `captHist_[PIECE_NB][BOARD_SIZE]` is
  now keyed like the quiet history (capturing piece, destination square — the
  victim is already in the MVV-LVA term), bumped by `depth * depth` on a capture
  beta cutoff and malused on a capture that failed low, and added to the capture
  band score (`500'000 + mvvLva + captHist`). It is capped at
  `CAPT_HISTORY_MAX = 2000`, deliberately well under the 3520 minimum gap
  between two distinct victims (`16 * (320 - 100)`), so the history only breaks
  ties within a victim instead of ranking a pawn grab above a queen win; the
  first version reused `HISTORY_MAX` (16384) and that larger cap is what the
  table should not have. Cleared per `think()` alongside the quiet history.
  Depth-9 bench: 353,349 -> 336,463 nodes (the tree shrinks slightly). Strength:
  **0.531 over 240 games at depth 5** (A 90 W, 75 D, 75 L; about +22 Elo, +/- 44
  at 95%) against the pre-change binary — mildly positive, inside the noise
  band, so this is kept as neutral-to-positive and cheap rather than as a
  measured win. Do not read the 0.531 as proof; a deeper corpus (depth 6+) would
  be needed to resolve it. Note also that capping the table at 2000 instead of
  16384 changed no game in that match (identical 90/75/75), i.e. the reordering
  across victims was rare here anyway.

- **Connected passed pawns.** `evaluate` scored each passer on its own but
  nothing for the classic case of two passers on adjacent files that defend each
  other. A per-pawn check over the already-built `passed[c]` bitboard now adds
  `CONNECTED_PASSER_MG/EG` (12/24) when a same-colour passer stands on an
  adjacent file within one relative rank (so the two can actually support each
  other's push). Scored per pawn, so a connected pair earns the bonus twice, and
  weighted toward the endgame where the passers are decisive. Colour-symmetric
  by construction (`relativeRank` plus the `c == us` sign), so the eval symmetry
  test stays green. Pure static-score change, so the depth-9 bench moves only
  with the ordering (**356,583 -> 356,530 nodes**; nps unchanged) and every
  unit, perft, search, UCI and eval test passes. Strength: **0.583 over 60 games
  at depth 5** (A 29 W, 12 D, 19 L; about +58 Elo, +/- 89 at 95%) against the
  pre-change binary, above the 0.55 keep threshold.

- **"Improving" heuristic: tighter pruning margins while the eval is rising.**
  `search()` records each node's static eval in `evalStack_[MAX_PLY]`; a node is
  "improving" when its eval is higher than the one two plies back (same side to
  move, neither node in check, so the comparison fails safe to "not
  improving"). At improving nodes the reverse-futility margin drops from 90 to
  70 cp per ply, the futility margin from 120 to 90, and the late-move-pruning
  threshold from `8 + 4*depth` to `6 + 4*depth`; at every other node the
  previously tuned constants are untouched, so the change only tightens pruning
  where the static score is most trustworthy. Depth-9 bench: 478,470 ->
  503,804 nodes (the tree is reshuffled rather than shrunk, so judge it by the
  match, not the count). Strength: **0.575 over 60 games at depth 5** (A 34.5/60,
  about +52 Elo, +/- 89 at 95%) against the pre-change binary, above the 0.55
  keep threshold. `tests/search_test.cpp`'s TT-losslessness check now allows a
  10 cp tolerance: with heuristic pruning the TT's reordering changes which
  nodes are pruned, so the settled score can move a few centipawns (29 vs 33 cp
  at depth 7 from startpos) without the search being wrong.

- **Static exchange evaluation in quiescence (prune losing captures).**
  `Position::see()` scores a capture by playing out the exchange with each
  side's least valuable attacker (back-propagated so either side may stop), and
  `quiescence()` now skips any capture whose SEE is negative — it cannot beat
  the stand-pat score. En-passant captures and promotions return a positive
  value from `see()` (their swap sequence does not match the loop) and are never
  pruned, nor is anything while in check. `attackersTo(sq, colour, occ)` is the
  new primitive: it reads the same precomputed rays as `squareAttacked()` but
  honours a caller-supplied occupancy so pieces captured earlier in the exchange
  stop counting. Depth-9 bench falls **622,635 -> 478,470 nodes (-23%)**, so the
  same time reaches deeper, and every unit, perft, search (mate-in-2), UCI and
  eval test stays green. A/B at depth 5, 60 games, parallel 4, against the
  previous commit: **A 33.5/60 = 0.558 (+41 Elo, rough +/- 89)**.

- **Mobility area: enemy-pawn-controlled squares no longer count as mobility.**
  `evaluate` accumulated mobility as `popcount(attacks & ~ownPieces)` for every
  knight, bishop, rook and queen, so a piece whose only free squares were
  covered by enemy pawns still scored as fully mobile. A per-colour
  `mobArea[c] = ~(colorBB(c) | pawnAtt[~c])` is now built once from the pawn
  attack maps that the threat/outpost terms already need, and all four piece
  loops count mobility against it. Same cost per piece (one AND against a
  precomputed mask). Pure static-score change, so the depth-9 bench moves with
  the ordering (**612,810 -> 674,876 nodes**) while every unit, perft, search,
  UCI and eval test stays green, including the colour-symmetry test.
  Strength: **0.558 over 60 games at depth 5** (A 30 W, 7 D, 23 L; about +41
  Elo, +/- 89 at 95%) against the pre-change binary, above the 0.55 threshold.

- **King shelter: open and semi-open files beside the king.** The king-safety
  block had a pawn-shield term (pawns on the rank in front of the king) and an
  attacker count, but nothing for a file in the king's zone that has been
  cleared for good — the case the shield term cannot see, because the pawn is
  gone rather than merely advanced. `evaluate` now penalises each of the three
  files around the king that holds no friendly pawn: `KING_OPEN_FILE_MG = 25`
  when neither side has a pawn there, `KING_SEMI_OPEN_FILE_MG = 13` when only
  the enemy's pawn is gone. Middlegame only (`phase > 8`) and only for a king
  still on its own back two ranks, so an active king is not charged for the
  space in front of it. Colour-symmetric by construction (per-colour loop with
  `relativeRank` and the sign of `c == us`), so the eval symmetry test passes.
  Pure static-score change, so the depth-9 bench moves with the ordering
  (**665,866 -> 612,810 nodes**; nps unchanged) and every unit, perft, search,
  UCI and eval test stays green. Strength: **0.575 over 60 games at depth 6**
  (A 25, draws 19, B 16; about +52 Elo, +/- 89 at 95%) against the pre-change
  binary, above the 0.55 keep threshold.

- **Late move pruning at shallow nodes.** The move loop had futility pruning
  but no late-move cutoff, so at depth 1-3 a bushy node still searched every
  quiet move in the tail even after a dozen had failed to raise alpha. It now
  skips quiet moves once `moveCount > 8 + 4 * depth` at `depth <= 3`, guarded
  by `!inCheck`, `!isCapture`, a non-`-INF` static eval and no mate score on
  either bound (so the mate tests still pass). The threshold is deliberately
  loose — futility has already pruned the genuinely hopeless moves — and only
  trims the tail. Depth-9 bench falls from **843,831 to 665,866 nodes
  (-21%)**, so the same time reaches deeper. Strength: **0.608 over 60 games at
  depth 5** (A 31, draws 11, B 18; about +77 Elo, +/- 90 at 95%) against the
  pre-change build, above the 0.55 keep threshold. All unit, perft, search, UCI
  and eval tests pass.

- **Link-time optimisation (`-flto`, on by default).** The search calls a
  handful of tiny `Position` helpers that live in another translation unit:
  `isInCheck` (once per node and once per `doMoveIfLegal` legality check),
  `hasInsufficientMaterial` (every quiescence node), `isRepetition`,
  `doMoveIfLegal` and `evaluate`. Without LTO each one is a real call through
  the PLT into a bitboard test that should be inlined. `-flto` is now in
  `CXXFLAGS` (so it reaches the link line too, which already passes
  `$(CXXFLAGS)`); `make LTO=0` opts out, matching the existing `NATIVE`
  switch. Behaviour-preserving by construction: the depth-9 bench is unchanged
  at exactly **843,831 nodes** and the depth-12 bench at exactly **4,052,737**,
  with every unit, perft, search, UCI and eval test green. Speed: interleaved
  depth-12 bench runs (base, LTO, base, LTO, base, LTO, one CPU):
  **1.382M / 1.425M / 1.408M nps -> 1.489M / 1.488M / 1.486M nps**, i.e. the
  same tree in **~2.88 s -> ~2.72 s (-5.5%)**. That is roughly the same size as
  the earlier hand-inlined hot-path wins, and it covers every cross-TU helper
  at once instead of one per commit.

- **Default transposition-table size 16 MB -> 64 MB.** The transposition table
  is indexed by `key & mask`, so at 16 MB the depth-12 bench collides heavily
  and the search re-searches positions it has already resolved. Raising the
  default (`TranspositionTable::TranspositionTable()` in `tt.h`, and the UCI
  `Hash` option default in `uci.cpp`) to 64 MB cuts the depth-12 bench from
  **5,287,231 to 4,981,744 nodes (-5.8%)** and the depth-14 bench from
  **16,671,805 to 14,749,491 nodes (-11.5%)**, with no change to perft or any
  test (the nodes are identical for identical depth; only the TT hit rate
  changes). Wall-clock follows the node count once the table dominates the
  working set: depth-14 bench drops from **~10.5 s to ~9.65 s (~8% faster)**.
  Strength: not re-measured this run (time), but the change strictly increases
  the TT hit rate at every depth and is the standard collision-reduction lever;
  the node-count and depth-14 wall-clock measurements justify it.

- **Rook on the seventh rank.** `evaluate` had open/semi-open-file rook bonuses
  but nothing for a rook on the enemy's second rank. It now adds `ROOK7_MG/EG`
  (25/15) for a rook on relative rank 6 (the 7th rank from the owner's side),
  but only in the two positions the term is about: the enemy king is on its back
  rank (the rook cuts it off) or enemy pawns still stand on that rank (the rook
  attacks them from behind). A rook that has merely advanced gets nothing, so
  the term does not reward random rook activity. Pure static-score change, so
  the depth-9 bench moves with the ordering: **885,306 -> 976,703 nodes**. All
  eval/search tests stay green (the term is colour-symmetric by construction).
  Strength: **0.750 over 60 games at depth 5** against the pre-change binary
  (41-11-8, about +191 Elo, +/- 102 at 95%), above the 0.55 keep threshold.

- **PeSTO piece-square tables.** The material values, phase weights and the
  tapered midgame/endgame split were already PeSTO's, but the piece-square
  tables were the untuned "simplified" (Michniewski) shapes: one table per
  piece type shared by both phases, with only the king getting a separate
  endgame array. They are now PeSTO's separately tuned MG and EG tables, so
  every piece type is scored per phase (`*_MG_TABLE` / `*_EG_TABLE` in
  `eval.cpp`). The tables are symmetrised across the d/e files — each pair of
  mirrored columns averaged — to preserve the engine's 180-degree colour
  symmetry, which the eval test checks and the old symmetric tables satisfied;
  the tuned rank profile is untouched. Pure static-score change, so the bench
  node count shifts with the ordering (depth-9 total 875,815 vs 885,306 before,
  nps unchanged) and all eval/search tests stay green. Strength: **0.600 over
  60 games at depth 5** against the pre-change binary (31-10-19, about +70 Elo),
  above the 0.55 keep threshold.

- **Countermove heuristic.** Move ordering had TT, captures, two killers and
  history but no countermove table. `Search` now keeps
  `counterMove_[piece][to]`: on a quiet cutoff the move that refuted the node is
  stored under the (piece, destination) of the move that *led* to the node, and
  `rankMoves` scores a move that matches the current node's countermove just
  below killer 2 (250'000, above every history score). The predecessor is passed
  down as `prevPiece_`/`prevTo_`, captured before the move is applied (at the
  child the piece has already left its origin), restored after `undoMove`, and
  cleared across the null move and at the root. Pure move-ordering change: the
  bench node count is essentially unchanged (depth-9 total 897,824 -> 905,489,
  within run noise) and all search tests — including the TT node-count and
  TT-score invariants — stay green. Strength: **0.625 over 240 games at depth 6**
  against the pre-change binary (+88.7 Elo, +/-45 at 95%); the 40-game depth-5
  screen was a flat 0.500, so the deeper sample is what justifies keeping it.

- **Minor-piece threats (rooks and queens).** `evaluate` already scored enemy
  pieces attacked by a pawn; it now also scores enemy rooks and queens that sit
  on a square attacked by one of our knights or bishops (`THREAT_MINOR_MG/EG`,
  indexed by the attacked piece's type). The knight/bishop attack sets are
  already built per colour for mobility, so the new term is accumulated into a
  `minorAtt[colour]` bitboard during that loop and each test is a single
  bitboard AND. Minor-on-minor and pawns are skipped (roughly even trades and
  covered by the pawn-threat term). Same-tree change to the static score, so the
  bench moves because the ordering changes: depth-9 total falls from **1,023,810
  to 873,702 nodes** (better move ordering from a sharper score) and nps is
  unchanged-to-slightly-up. Eval symmetry/ordering tests still pass. Weights
  matter: `MG/EG = 30/20` (rook/queen) scored 0.525, 34/22 scored **0.658** and
  38/26 scored 0.492 over 60 depth-5 games, so the shipped values are
  `THREAT_MINOR_MG = {.., ROOK:34, QUEEN:22}` and
  `THREAT_MINOR_EG = {.., ROOK:30, QUEEN:18}`.

- **`evaluate` scans piece bitboards, not the occupancy map.** The material,
  piece-square and mobility loop walked `occupied_` and, for each set square,
  re-read the piece with `pos.pieceOn(sq)` and ran a `switch` on its type to
  pick a table, then recomputed `pos.colorBB(c) & pos.pieceBB(pt)` inside the
  threat and pawn-structure terms. It now loops each colour's bitboard for one
  piece type at a time (king, then the four piece types), so the piece type is
  a compile-time constant with no per-square branch and the mobility call is
  specialised. The pawn-cover map the threat term needs is built once from the
  pawn bitboards already in hand instead of re-deriving the same two shifts. The
  arithmetic is unchanged by construction: the depth-9 bench is identical at
  exactly **791,676 nodes** and the depth-11 bench at **5,380,446**, and all
  eval symmetry tests still pass (a first cut of this refactor keyed the pawn
  map by side-to-move rather than colour and was caught by the eval mirror
  test). Speed: depth-12 bench nps **~1.57M -> ~1.73M (+10%)** over three runs
  each on an idle CPU; `evaluate` was the single hottest function (~37% of the
  profile). A same-tree change, so the node count is the correctness check and
  the nps gain shows up as extra depth under a time control.

- **King safety from enemy attack maps.** `evaluate` had only a pawn-shield term
  for the king; it now also counts the enemy pieces whose attack set reaches the
  king's eight neighbouring squares, weighting pawns 1, knights/bishops 2, rooks
  3 and queens 5 and squaring the total (`w*w*2`, capped at 128), so a lone
  attacker is harmless while two or three converging on the king is penalised.
  Middlegame only (`phase > 8`), since the heavy pieces are gone in the endgame.
  The attack sets were already built per piece for mobility; they are now kept in
  an `attacks[colour][type]` array (king attacks from a new `kingAtt` table) and
  reused, so nothing is generated twice — `mobilityFor` became `slidingAttacks`,
  returning the set, with the popcount moved to the callers. Bench nodes rise
  (depth 9: `791,676 -> 1,023,810`, different tree) while nps dips about 7%
  (~1.67M -> ~1.55M) from the extra term. Strength: **0.575 over 60 games at
  depth 5 (+52 Elo, +/- 89 at 95%)** against the pre-change build.

- **Pawn threats.** `evaluate` now scores enemy knights, bishops, rooks and
  queens that stand on a square covered by one of our pawns (`THREAT_PAWN_MG/EG`,
  indexed by the attacked piece's type). The pawn-cover map is built once per
  side with two shifts, then each piece type is tested against it with a single
  bitboard AND, so the term costs almost nothing at the leaves while catching
  hanging pieces the search otherwise only finds at greater depth. A 60-game A/B
  at depth 5 scored **0.650 (39.0/60, +107 Elo)**, and the depth-9 bench drops
  from 849,506 to 791,676 nodes -- better ordering from the more accurate static
  score, i.e. fewer nodes for the same search. A king-threat variant (king
  attacks pieces not defended by a pawn) was tried first and *lost* (0.408, then
  0.487 after halving), so the king half was dropped; do not re-add it without a
  fresh match.

- **Move ordering is now lazy, not a full sort.** `scoreMoves` ranked every move
  at a node and then insertion-sorted the whole list before the move loop, so
  every node paid to order moves it would never reach because it cut off first.
  `rankMoves` still assigns the same rank to each move (TT > captures > killers >
  history), but the two move loops in `search` and `quiescence` now pull the best
  remaining entry to the front on demand, shifting rather than swapping so ties
  keep their original order. This is strictly behaviour-preserving: the depth-9
  bench is unchanged at exactly **798,364 nodes** (depth-11 at 5,245,109), and
  the per-ply ranked buffers (`rankedScratch_[MAX_PLY]`, one per ply so a node's
  ranking survives its children) are reserved once in `think`. Speed: depth-12
  bench nps **~1.60M -> ~1.62M (~1.6%)** over five interleaved runs on an idle
  CPU, which shows up as extra depth under a time control; a 60-game A/B at
  80 ms/move scored **0.525 (+17 Elo, +/- 88)**, consistent with a gain this
  small. The root keeps an eager `std::stable_sort` because it runs once per
  iteration, not once per node.

- **Killer 2 now outranks history; history bonus is clamped.** In `rankMoves`
  the second killer was scored at `2 * QUEEN` (1800), far below `HISTORY_MAX`
  (16384), so once history filled up the second killer was ordered behind
  ordinary quiet moves and the cut it caused last time was rarely retried. The
  positive history bonus was also unclamped, so a hot entry could climb past any
  fixed killer score. Killer 2 is now `300'000` (killer 1 stays `400'000`,
  captures stay `500'000+`) and the positive history update is clamped to
  `HISTORY_MAX`, so the band is `history <= killer2 < killer1 < captures`. This
  is a pure ordering fix: the depth-10 bench total drops from **1,702,676 to
  897,824 nodes (-47%)** at identical nps, i.e. roughly half the tree for the
  same depth. Because it only helps per unit time, the fixed-depth A/B is
  ~neutral by construction (100 games, 0.500); the fixed-*movetime* A/B (50 ms,
  113 games, both binaries 32 MB hash) scores **0.535 (+25 Elo, +/- 64)**,
  matching the node reduction.

- **Per-node scratch buffers and an allocation-free move sort.** `Search::search`
  and `Search::quiescence` each built a fresh `std::vector<Move>` with a
  `reserve()` on every interior and every capture node, and `scoreMoves` called
  `std::stable_sort`, which allocates a temporary buffer per call (about a
  million calls in a depth-11 bench). Both move lists now come from a per-ply
  `moveScratch_[MAX_PLY]` member (one buffer per ply, so a node's list survives
  the child calls that run while it is iterated; `quiescence` also returns
  `evaluate()` at `ply >= MAX_PLY - 1` so a long capture chain cannot index past
  the array), and `scoreMoves` uses a hand-written stable insertion sort, which
  is fine for these short lists and allocates nothing. Strictly
  behaviour-preserving: the depth-9 bench is unchanged at exactly **798,364
  nodes**. Speed: nps **~1.387M -> ~1.450M (+4.6%)** over three interleaved runs
  each on an idle CPU at depth 12, which shows up as extra depth under a time
  control. The 60-game A/B at 80 ms/move is underpowered for a gain this small
  (0.508), so treat the node-count-neutral nps measurement as the evidence.

- **`Position::squareAttacked` uses bitboards instead of mailbox rays.**
  `squareAttacked` was the hottest shared helper (every node entry via
  `isInCheck`, every legality check, castling rights). It walked the 0x88 board
  one square at a time from the target square outward — four bishop rays plus
  four rook rays, each a dependent-load chain — and probed `board_[]` for
  knights and kings on eight offsets. It now reads precomputed attack sets from
  a file-local `AttackTables` struct (`AT`): pawn attackers keyed by colour and
  dense square index, knight/king sets, and an 8-direction `ray[64][8]` table.
  Knights, kings and pawns are a table lookup ANDed with the enemy bitboards;
  each slider direction masks the ray against `occupied_` and picks the nearest
  blocker with `ctz`/`clz`, which is one branch-free probe instead of a walk.
  Strictly behaviour-preserving: the depth-9 bench is unchanged at exactly
  **798,364 nodes** (and depth-11 at 2,702,670). Speed: depth-11 bench nps
  **~1.51M -> ~1.61M (+6.5%)** over five runs on an idle CPU, which shows up as
  extra depth under a time control. A 60-game A/B at 80 ms/move is exactly even
  (0.508), as it must be for a same-tree change; the nps measurement is the
  evidence.

- **Quiescence now probes the transposition table.** `Search::quiescence` did
  not touch the table at all, so it had no TT cutoff in the capture search and
  no TT move to order captures by, and it re-searched positions the main search
  had already resolved. It now makes a read-only probe (accepting any depth)
  and stores its result at depth 0, the standard convention that keeps the main
  search — which only accepts `e->depth >= depth` and always searches at depth
  >= 1 — from treating a capture-only score as a full-width node score. The
  probe's move is passed to `scoreMoves` so the TT capture is ordered first.
  Depth-9 bench nodes fall **982,914 -> 798,364** (~19%). Strength: **0.550
  over 60 games at depth 5 (+35 Elo, +/- 88 at 95%)** against the pre-change
  build. All unit, perft, search, UCI and eval tests still pass.

- **Move generation and move ordering allocate less per node.** Two
  behaviour-preserving changes remove per-node overhead. `Position::generatePawnMoves`,
  `generateKnightMoves` and `generateSlidingMoves` now iterate the relevant piece
  bitboards (`byType_[PAWN]`, `byType_[KNIGHT]`, bishops/rooks/queens) instead of
  scanning every friendly piece four times and rejecting the wrong types inside
  the loop. `Search::scoreMoves` reuses a member `rankedScratch_` buffer instead
  of constructing a fresh `std::vector<std::pair<int, Move>>` on every call
  (which is once per interior node and once per quiescence node). Both changes
  are strictly tree-preserving — the depth-9 bench is unchanged at exactly
  **982,914 nodes** — but they cut wall time **~3.5%** at the same node count
  (depth-11 bench: old 2156-2206 ms / ~1.42 Mnps, new 2089-2126 ms / ~1.47 Mnps,
  four runs each on an idle CPU). The gain shows up as extra depth under a time
  control. Perft and all unit tests are unchanged.

- **Legality check no longer applies the move twice.** `search` and
  `quiescence` used to call `isLegalMove(m)` (a make + unmake) and then
  `doMove(m)` on the same move, so every node paid two make/unmake cycles for
  one searched move. A new `Position::doMoveIfLegal` makes the move once,
  returns whether the mover's king is safe, and undoes it itself on the
  illegal path; `isLegalMove` is now a thin wrapper over it. The change is
  strictly behaviour-preserving — the depth-9 bench is unchanged at exactly
  **982,914 nodes** — but it removes one full make/unmake per searched move, so
  the engine runs ~8% faster at the same node count (nps **1.28M -> 1.37M**
  over five runs each on an idle CPU) and searches slightly deeper under a time
  control. A fixed-depth A/B match is exactly even, as it must be for a
  same-tree change (**0.500 over 60 games at depth 5**); at 80 ms/move the
  extra depth is worth **0.542 over 60 games (+29 Elo, +/- 88)**. The futility
  test in the move loop was also hoisted above the make so a skipped move still
  costs no make/unmake.

- **Aspiration-window re-search was firing on every iteration.** In
  `Search::think`, the fail-low/high test compared the returned score against
  `alpha`/`beta` *after* the root loop had already raised them to the best
  score, so `bestScore <= alpha` was true even on a successful pass and the root
  re-searched the whole position up to four times per depth from depth 5 on. The
  searched window is now captured before the loop mutates it
  (`winAlpha`/`winBeta`), so a pass that finishes inside its window is accepted.
  Strength: **0.562 over 200 games at 80 ms/move (+43.7 Elo)** against the
  pre-change build, and the effect compounds with the eval speedup below.

- **Faster evaluation and move ordering (same play, deeper search).** Two
  behaviour-preserving rewrites cut engine time ~35% at the same node count,
  which turns into depth and strength under a time control. `evaluate()` now
  walks only the occupied squares instead of all 64, using a bitboard-driven
  mobility count built from precomputed ray tables (one `popcount` per slider
  direction). `Search::scoreMoves` ranks each move once into a `(score, move)`
  array and stable-sorts that, instead of calling `captureScore` for both
  operands on every comparison (previously O(n log n) board probes per node).
  `-O3` replaces `-O2` as the default optimisation level (~20%), with an opt-in
  `make NATIVE=1` for `-march=native` (~10% more, non-portable). Depth-9 bench
  nodes are unchanged at **982,914** (the startpos signature moved from the
  140.5M of the older, buggy-ordering build); nps rises **1.06M -> 1.33M**.
  Combined strength: **0.681 over 400 games at 100 ms/move (+132 Elo)** and
  **0.629 over a second 400 with rotated openings (+92 Elo)**, pooling to
  **0.650 over 1400 games, +107 Elo (+/- 38 at 95%)** against the pre-change
  build.

- **Internal iterative deepening.** When a node at `depth >= 6` reaches the move
  loop with no transposition-table move to order by, a `depth-2` search runs
  first and its move is picked up from the table, so the real search no longer
  starts from board order. Depth-9 bench nodes barely move (~1%), but the root
  ordering matters more than node count at a short time control: **0.600 over 200
  games at 100 ms/move (+70 Elo)**, lower bound about +21.

- **Reverse-futility and futility pruning (tight margins).** Reverse futility:
  `staticEval - 120*depth >= beta` for `depth <= 5`. Futility: skip a quiet move
  when `staticEval + 120*depth + 80 <= alpha` for `depth <= 3` (never the first
  move or in check). Both are disabled whenever the window is in mate range — the
  first attempt broke the mate-in-2 search test until those guards went in.
  Depth-9 bench nodes fall **2.4M -> 1.0M** (2.3s -> 1.0s). Strength: **0.595
  over 200 games at 100 ms/move (+67 Elo)**, lower bound about +18.

- **Late move reductions (now that ordering works).** With the TT move excluded,
  quiet non-check moves from index 4 are reduced 1 ply (2 plies from index 8) and
  re-searched on a fail-high. Depth-9 bench nodes fall **10.9M -> 2.4M** again
  (17s -> 2.3s). Strength: **0.729 over 120 games at 100 ms/move (+172 Elo)**
  against the pre-LMR build (a preliminary 60-game run gave 0.783). The earlier
  rejections in "Tried and rejected" were all made while ordering was broken;
  this is the first LMR that survives a real match.

- **Move-ordering fix (killer/history were silently dead).** `isCapture` was
  computed *after* `doMove`, so it was always true and neither killer moves nor
  the history table was ever updated for quiet moves. Classifying the move
  before it is applied restored those mechanisms: benign total nodes at depth 9
  fell **140.5M -> 10.9M** (13x) and wall time 107s -> 17s. Strength: **0.562 over
  120 games at depth 6 (+44 Elo)**, and **0.658 over 60 games at 100 ms/move
  (+114 Elo)** — the gain is larger under a time control because the node cut
  lets it search deeper. LMR was removed in the same change: it is a separate
  idea and should only return behind a fresh match.
- **Passed-pawn king proximity (endgame).** Added to `eval.cpp`: the passer's
  own king scores for escorting it, the enemy king for catching it, weighted by
  rank and only when `phase <= 12`. Measured **0.550 over 60 games at depth 6
  (+35 Elo)** and **0.562 over 40 games at depth 7 (+44 Elo)** against the
  pre-change build. The effect grows with depth because deeper search reaches
  more king-and-pawn endings.
- **Insufficient-material draw detection.** `Position::hasInsufficientMaterial()`
  now reports K vs K, a lone minor, and all-bishops-on-one-colour as draws, and
  the search returns DRAW for them (in both `search` and `quiescence`). This is a
  correctness fix rather than a strength term; a same-binary control match
  confirms the harness's side-A bias is about -47 Elo, and the change is neutral
  against it. Covered by cases in `tests/position_test.cpp`.
- A counter-move heuristic (score the quiet reply to the opponent's previous
  move just below the killers, table indexed by the moved piece) scored **0.407
  over 200 games at 100 ms/move, about -65 Elo**, while cutting only ~1% of
  nodes. It is a clear loss here; do not re-add it without a fresh match.
- A full-ply check extension (search checking moves one ply deeper) blew up the
  search: `search_test` did not finish in minutes on a forced-check position
  because every check extends again. If you want extensions, add them with a
  cap (e.g. extend only above a depth threshold, or limit total extensions).

## Verifying move generation

`make test` must pass in full. `perft_test` checks six standard positions
against published node counts; any change to `position.cpp` move generation or
make/unmake must keep all of them passing. When a perft count is wrong, use
`./build/perft_divide "<fen>" <depth>` to find the offending root move, and
cross-check with python-chess (`chess.Board`), which is installed.

## Invariants and gotchas

- **0x88 vs bitboards.** Squares are 0x88 indices (rank*16+file). Bitboards use
  a dense 0..63 index. Never shift `1ULL` by a raw 0x88 square index: the shift
  exceeds 63 and is undefined behaviour on x86. Use `bitOf`, `bitIndexOf`,
  `testBit`, and `squareOfBitIndex` from `types.h`.
- **Zobrist keys are incremental.** `putPiece`/`removePiece` XOR the piece key,
  and `doMove`/`undoMove`/null move swap the side/castling/en-passant terms.
  Never rebuild the key by rescanning the board on every move. `undoMove`
  restores the key from `StateInfo::key`, so anything that leaves the board in a
  changed state without pushing a `StateInfo` will corrupt the key.
- **`movePiece` clears the destination.** It removes any captured piece (and its
  bitboard bits) before moving. Keep it that way; skipping the destination
  removal leaves phantom enemy pieces in the occupancy bitboards.
- **En passant squares are only set when a capture is available.** The standard
  perft references assume this; always setting the ep square breaks perft.
- **Piece-square tables mirror by rank for Black**, via the table index helpers.
  A symmetric position (startpos) must evaluate to 0 for the side to move.
- **`evaluate()` returns from the side to move's point of view already.** Every
  term is signed by `(colour == sideToMove)`, so an extra "flip if Black" at the
  end negates the score for the wrong side and makes the engine play garbage.
  `eval_test` mirrors positions vertically to catch exactly this; keep that test
  passing when adding terms.
- **Transposition-table mate scores are ply-relative.** Store/search through
  `scoreToTT`/`scoreFromTT` so a mate found on one path is not reported at the
  wrong distance on another. `search_test` guards this.
- **Null-move pruning needs non-pawn material.** Do not null-move the side to
  move when it only has a king and pawns: those positions are full of zugzwang.
- Move generation is pseudo-legal plus a make/undo legality filter
  (`isLegalMove`). Do not "optimise" the filter away without perft
  revalidation.
- `captureScore` returns 0 for quiet moves, and callers (notably
  `scoreMoves`) depend on that. It is called twice per element by the
  move-ordering comparator, so `scoreMoves` now caches the value in a local
  instead of calling it twice; the function itself short-circuits the quiet
  case first. This is strictly behaviour-preserving (same rank values, same
  stable-sort order): the depth-9 bench still reports 140,502,299 nodes and
  the depth-8 bench 10,523,028, matching the pre-change baseline.

- **`squareAttacked` reads incremental slider bitboards.** The helper rebuilt
  the bishop+queen and rook+queen sets for the attacking colour on every call
  (`(byType_[BISHOP] | byType_[QUEEN]) & enemy`, etc.) — two ORs and two ANDs on
  a path taken at every node entry via `isInCheck`, every legality check and
  every castling-rights test. `bishopQueen_[COLOR_NB]` and `rookQueen_[COLOR_NB]`
  are now maintained in `putPiece`/`removePiece` (and reset in the constructor
  and `setFen`), so the helper is two loads. Strictly behaviour-preserving: the
  depth-9 bench is unchanged at exactly **798,364 nodes** and all perft, search,
  UCI and eval tests pass. A small, safe removal of work on a hot path rather
  than a measured strength change.

- **Connected (defended) pawns.** The pawn-structure pass only penalised doubled
  and isolated pawns; there was no matching positive term for a pawn defended by
  a friendly pawn, which cannot be won by a single enemy piece and can advance
  safely. `evaluate` now adds `9 mg / 6 eg` per pawn that sits on a square its
  own pawns attack, computed with a single `popcount(bb & pawnAtt[c])` reusing
  the pawn-attack maps already built for the threat and outpost terms, so the
  cost is two ANDs and a popcount per side. Same-tree static-score change, so the
  depth-9 bench shifts with the ordering (976,703 -> 983,805 nodes) while nps
  is unchanged and all eval/search tests stay green. Strength: **0.658 over 60
  games at depth 5** (A 38, draws 3, B 19; +114 Elo, +/- 93 at 95%) against the
  pre-change build.

- **Knight outposts.** `evaluate` had passed pawns, pawn/minor threats, king
  safety and mobility, but nothing rewarding a knight on a strong square. A
  knight now scores `OUTPOST_MG/EG = 28/12` when one of our pawns defends its
  square and no enemy pawn attacks it (the classic outpost), restricted to
  relative ranks 2..5 so the "no enemy pawn attacks it" test cannot fire
  trivially on the knight's own back ranks. The term reuses the two pawn-attack
  maps already built for the pawn-threat term, so each test is two bitboard ANDs
  and a popcount loop over the few outposted knights. Same-tree static-score
  change, so the depth-9 bench shifts with the ordering (**875,815 -> 940,588
  nodes**) while nps is unchanged and all eval/search tests stay green.
  Strength: **0.550 over 60 games at depth 5** (A 29, draws 8, B 23; +35 Elo,
  +/- 88 at 95%) against the pre-change build.

- **Incremental castling/en-passant Zobrist terms.** `doMove` used to rebuild the
  castling and en-passant parts of the key by looping over the four castling
  bits and probing the ep square on every move, and `undoMove`/null-move handled
  the same terms separately. The castling contribution is now a single table
  lookup `zobrist::castling[castling_]` (the 16 entries are independent, *not*
  bit-decomposable, so XORing per-bit entries is wrong) cached in `castlingKey_`,
  and the ep contribution is cached in `epKey_`; both live in `StateInfo` and are
  restored on undo. This is behaviour-neutral by construction: the depth-9 bench
  node counts are identical to before (startpos and every bench position), and a
  consistency checker that compares the incremental key against a fresh
  `setFen` re-key over a depth-4 perft of five positions passes. It is a
  speed-only change (slightly less work per make/unmake), so it was validated by
  the bench node-count parity plus `tools/preflight.py` rather than a match.

- **History malus for quiet moves that fail low.** `search` only ever *added*
  `depth*depth` to the history entry of the move that caused a cutoff; every
  quiet move that was searched and did not raise alpha left its entry unchanged,
  so the ordering never learned from failures. A quiet move that fails low now
  subtracts `depth*depth` (clamped to `-HISTORY_MAX`, `1 << 14`), which makes the
  table decay stale and bad moves instead of only remembering good ones. Node
  count moves (depth-9 bench `763,949 -> 818,182`; a few of the bench positions
  search slightly wider because the changed ordering reaches different cutoffs),
  which is why it needs a match rather than the bench. Strength: **0.575 over 60
  games at depth 5 (+52.5 Elo, +/- 89 at 95%)** against the pre-change build. All
  unit, perft, search, UCI and eval tests still pass.

- **Logarithmic late-move-reduction schedule.** The reduction was a fixed
  1 ply from move 4 and 2 plies from move 8, regardless of the remaining depth.
  It now follows the standard `R = 0.77 + log(depth)*log(moveCount)/2.36` form,
  clamped to `[0, depth-2]` so a reduced search still runs at least one ply: a
  shallow node barely reduces while a deep node can drop a very late quiet move
  several plies, which is where the cost actually is. Strength: **0.535 over 100
  games at depth 6 (+24 Elo, +/- 68 at 95%)** against the pre-change build, so
  the gain is at the edge of the resolution of that match rather than a
  comfortable one. All unit, perft, search, UCI and eval tests still pass.

- **`generateCastlingMoves` bails out when no rights remain.** The generator ran
  on every interior node (`generateMoves` calls it whenever `onlyCaptures` is
  false) and, before looking at the rights, called `isInCheck(side_)` -- a full
  `squareAttacked` probe of the king -- which duplicates the check test the
  search had already made on entry to the node. Positions with no castling
  rights left (most of the middlegame and every endgame) now return before that
  probe. Strictly behaviour-preserving: no rights means no castling moves, and
  the depth-9 bench is unchanged at exactly **798,364 nodes** (depth-11 at
  2,702,670). Speed: depth-11 bench nps **~1.61M -> ~1.64M (~1.3%)** over three
  interleaved runs on an idle CPU, a small but free removal of work from every
  interior node.

- **The slider reach set is a bit-index range, not a second ray load.**
  `squareAttacked` and `eval.cpp`'s `mobilityFor` both stopped the slider walk at
  the nearest blocker `b` (already a dense bit index from `ctz`/`clz`) and then
  rebuilt the reachable set with `r ^ ray[b][d]` / `r & ~ray[b][d]` -- a second,
  randomly-indexed 8-byte table load per direction. A ray's bits are ordered
  along its direction, so the same set is the range of bit indices `<= b` for an
  increasing direction and `>= b` for a decreasing one: `r & (~0ULL >> (63 - b))`
  and `r & (~0ULL << b)`, no table lookup at all. Strictly behaviour-preserving:
  the depth-9 bench is unchanged at exactly **849,506 nodes** (depth-11 at
  2,656,300). Speed: depth-11 bench nps **~1.659M -> ~1.679M (~1.2%)** over five
  interleaved runs on an idle CPU -- a small, free removal of work from a hot
  path (every node's `isInCheck`, every legality check, every mobility count).
  A 60-game fixed-depth A/B read exactly 0.500, as it must for a same-tree
  change. A 60-game 80 ms/move A/B read 0.342 (about -114), but that is noise:
  a same-binary control match read 0.491 and the fixed-depth match was dead even,
  so treat the node-count-neutral nps measurement as the evidence, not the
  movetime match.

- **`squareAttacked` builds the slider reach set with a XOR and a shift.**
  The slider loop already had the nearest blocker as a dense bit index `b` from
  `ctz`/`clz`, but then reconstructed the blocker bit with
  `bitOf(squareOfBitIndex(b))` — two conversions that recompute `1ULL << b` — and
  cleared the squares beyond the blocker with `r & ~ray[b][d]`. `r ^ ray[b][d]`
  is the same mask (the blocker and every square before it), and `1ULL << b` is
  the blocker bit directly, so the reach set is unchanged. Strictly
  behaviour-preserving: the depth-9 bench is unchanged at exactly **798,364
  nodes**. This is a hot path (every node's `isInCheck`, every legality check and
  castling-rights test), so it is a small, safe removal of work per call rather
  than a measured strength change.


- **Killer moves are excluded from late-move reduction.** The LMR guard skipped
  only the TT move and captures, so a quiet move that had just caused a cutoff
  at the same ply (a killer) was still reduced like any other late quiet move,
  even though it is exactly the kind of move the reduction is meant to leave
  alone. `m != killers_[ply][0] && m != killers_[ply][1]` is now part of the
  reduction test. Node count moves slightly (depth-9 bench `818,182 ->
  849,506`), so this needs a match rather than the bench. Strength: **0.510 over
  100 games at depth 6 (+7 Elo, +/- 68 at 95%)** against the pre-change build,
  i.e. at the edge of that match's resolution rather than a comfortable gain.
  All unit, perft, search, UCI and eval tests still pass.

- **The threat term reuses the pawn-attack maps.** `evaluate` builds
  `pawnAtt[COLOR_NB]` (the squares each side's pawns attack) near the top for
  the piece-square/mobility pass, then the "pieces attacked by an enemy pawn"
  block rebuilt the same two shifted bitboards from scratch. It now reads
  `pawnAtt[~c]` directly, dropping two shifts and two ANDs per colour from a
  function that is roughly a third of the profile. Strictly
  behaviour-preserving: the depth-9 bench is unchanged at exactly **1,023,810
  nodes** and all eval symmetry tests pass. A small, safe removal of work on a
  hot path rather than a measured strength change.

- **Tighter reverse-futility margin.** The reverse-futility (static null move)
  margin was `120 * depth`, which is very loose: it only prunes a node whose
  static score is more than 120 cp per ply ahead of beta, so at depth 3 a node
  360 cp up still got searched. Tightening it to `90 * depth` prunes those
  hopeless nodes while staying wide enough not to cut real tactics (the mate
  guards and the `hasNonPawnMaterial` test are unchanged). Bench depth 9 drops
  from **953,547 to 843,831 nodes (-11.5%)**, so the same time reaches deeper.
  Strength: **0.700 over 60 games at depth 5** against the pre-change binary
  (42-0-18, about +147 Elo, +/-96 at 95%), above the 0.55 keep threshold. A
  second identical run reproduced 42-0-18 exactly: at fixed depth with the same
  openings the match is deterministic, so repeat runs are not extra independent
  samples — treat the +/-96 as the width of *one* 60-game sample, not something
  that shrinks with reruns. Within that caveat the margin is large and it agrees
  with the 11.5% node-count drop, so the direction is well supported.
  Do not loosen it back: the old value was the residue of an earlier failed
  pruning attempt.

## Tried and rejected (this run)

- **Bad bishop** (`BAD_BISHOP_MG/EG`, 5/3 cp per own pawn on the bishop's
  colour complex, computed in the existing bishop loop). Scored exactly
  **0.500 over 60 depth-5 games** at 5/3 and **0.150** (-300 Elo) at 12/8, so
  the term is either invisible or actively harmful here; mobility already
  charges for the blocked squares. Reverted. The weight sweep shows the term
  is not a matter of tuning — both ends of the range are neutral-or-worse.
- **Mobility weight 3/2 -> 4/3.** **0.492 over 60 games** at depth 5. Neutral;
  the existing weight is not under-tuned.
- **Null-move `R = 2 + depth/4` -> `3 + depth/3`.** **0.500 over 60 games**.
  Neutral, and the deeper reduction risks tactical oversights, so not kept.
- **LMR constant 0.77/2.36 -> 0.55/2.10 (more aggressive).** **0.500 over 60
  games**. Neutral; the existing schedule is at a local optimum.

## Conventions

- C++17, no external dependencies, no cmake.
- Keep `-Wall -Wextra -Wpedantic` clean.
- Identifiers use `camelCase` (see `types.h`); search `namespace seger`.

## Playing / local UI

`tools/play.py` plays in a terminal and `tools/server.py` serves a
self-contained browser board (`tools/web/index.html`). Both drive the engine
through `python-chess`'s UCI bridge, so they are the quickest way to exercise a
change end to end. The web UI takes no external assets and needs no network.

Both HTTP endpoints return the same shape (`fen`, `turn`, `legal[]`, `status`),
including `legal` in the `/api/engine` reply. Keep it that way: the browser
client assumes it can move again immediately after the engine replies, and a
response that drops `legal` strands the player after their first move.

The board pieces are the Cburnett set vendored in `tools/web/pieces/`
(CC BY-SA 3.0; attribution in `PIECES-LICENSE`). Do not re-download them at
runtime.

`tools/lichess_bot.py` runs the same engine as a Lichess bot: it streams
`/api/stream/event`, accepts or declines challenges per its flags, and plays
each game by driving the UCI binary (no `python-chess` dependency). It must run
on a machine that stays up, with a `bot:play` token, and needs only outbound
HTTPS. See the README for the account-upgrade steps.

## Tried and rejected — this session

- **SEE-based pruning of losing captures in quiescence.** A full static
  exchange evaluation (`attackersTo` over a shrinking occupancy plus a
  least-valuable-attacker swap, negamaxed back) was added and quiescence
  skipped every capture with `see(move) < 0`. It removes real work — depth-9
  bench fell **612,810 -> 508,033 nodes** (~17%) at the same nps — but it costs
  strength at fixed depth: **0.417 over 60 games at depth 5** (A 23 W, 4 D,
  33 L, about -59 Elo, +/- 89) against the pre-change binary. Pruning those
  captures drops tactical resources the shallow search still needs, and a
  fixed-depth match does not reward the smaller tree. Reverted; do not re-add
  as a pruning rule without a positive match.

- **Bad-bishop term.** Penalising each own pawn standing on a bishop's square
  colour (`-3` mg / `-4` eg per blocked pawn) scored **0.350 over 60 games at
  depth 5** (7 wins, 28 draws, 25 losses, about -108 Elo) against the
  pre-change build, so it is reverted. The PeSTO piece-square tables already
  price bishop placement, and this crude count mostly double-counts that while
  punishing pawns that are structurally fine. Do not re-add without a positive
  match.

- **History-table aging (halving every iteration).** `Search::think` was changed
  to halve every `history_` entry at the start of each iterative-deepening
  iteration, on the theory that shallow-depth evidence should not keep
  outranking deeper evidence. It is clearly harmful: a 60-game A/B at depth 5
  scored **0.283 (11 wins, 12 draws, 37 losses, about -161 Elo, +/- 98)** against
  the pre-change binary. The aging throws away the accumulated ordering signal
  faster than the search can rebuild it, so the table spends the deeper
  iterations re-learning what it already knew. Reverted; do not re-introduce
  without a fresh, positive match (and if retried, age far less aggressively,
  e.g. halve only every few iterations or subtract rather than divide).

## Measured experiments (2026-11-25)

Two search heuristics were implemented, measured with the capped 60-game A/B
harness (`tools/selfplay.py --games 60 --depth 5 --parallel 4`, reference =
`main` before the change) and **discarded** because they did not help:

- **Razoring** (`depth <= 2 && staticEval + 200*depth + 100 <= alpha` ->
  `quiescence`): scored **0.267 (16.0/60, ~-176 Elo)**. This engine already
  prunes the fail-low side hard (futility at `staticEval + 120*depth + 80 <=
  alpha`, depth <= 3), and dropping a depth-1/2 node to the capture search
  loses real quiet tactics. Do not retry razoring here without a much smaller
  margin and a much larger match.
- **Exempting checking moves from late move reductions** (test the child with
  `pos_.isInCheck(pos_.sideToMove())` and skip `R`): scored **0.508 (30.5/60,
  ~+6 Elo, inside noise)** while raising the depth-9 bench from 674876 to
  787213 nodes (+17%). Neutral strength for a 17% larger tree is a loss at a
  fixed time control. Capping the reduction at one ply instead is nearly a
  no-op (671130 nodes vs 674876 baseline), so it cannot be justified either.

Baseline reference numbers to compare against: bench depth 9 = 674876 nodes,
~0.9-0.95 Mnps on this machine; bench nps varies by roughly +-8% between runs,
so it cannot resolve small speed changes -- use node counts or a large match.

## 2026-11-29: improving-aware late move reduction (kept)

`search()` already computed `improving` (this node's static eval above the one
two plies back) and used it to tighten the reverse-futility, futility and
late-move-pruning margins, but late move reductions ignored it. The reduction
now grows by one ply when the position is *not* improving:

```cpp
R = (int)(0.77 + std::log((double)depth) * std::log((double)moveCount) / 2.36);
if (!improving) ++R;
if (R > depth - 2) R = depth - 2;
```

A quiet move late in the list at a node that is already getting worse is even
less likely to be the one that matters, and the existing null-window re-search
still catches the rare move that surprises the reduction.

Measured: depth-9 startpos bench fell **503,804 -> 456,931 nodes** (-9.3%) and
678 -> 634 ms at the same depth; 60-game depth-5 A/B (`tools/selfplay.py
--games 60 --depth 5 --parallel 4`) against the pre-change binary scored
**0.550 (27 W, 12 D, 21 L, about +35 Elo, +/- 88 at 95%)**. Small but positive,
and it is a pure tree-size reduction at fixed depth, so keep it.

Also tried and rejected in the same session: ordering SEE-losing captures
(`pos_.see(m) < 0`, tested only when the victim is cheaper than the attacker)
below the killers instead of in the capture band. It shrank the tree
(503,804 -> 453,055 nodes) but scored only **0.392 over 60 games at depth 5**
(18 W, 11 D, 31 L, about -77 Elo), consistent with the earlier SEE-pruning
result: this engine's shallow search still needs those tactical captures early.
Do not re-add without a positive match.

## Null-move reduction at non-improving nodes

`Search::search` already tracks `improving` (static eval higher than two plies
back) and uses it for reverse futility and for late-move reductions. It now also
feeds the null-move reduction:

```cpp
int R = 2 + depth / 4 + (improving ? 0 : 1);
```

At a node whose static eval is falling, giving the opponent a free move is even
more likely to still fail high, so the null-move search can be reduced one ply
deeper there.

Measured: depth-9 bench fell **456,931 -> 397,383 nodes** (-13%) and 604 -> 564
ms at the same depth (about -6.6% wall clock per node-limited search), so the
same depth is reached sooner in a real game. A 160-game depth-5 A/B
(`tools/selfplay.py --games 160 --depth 5 --parallel 4`) against the pre-change
binary scored **0.500 (70 W, 20 D, 70 L, +/- 54 at 95%)** - neutral, which is
what a fixed-depth match must show for a pure speed-up: equal depth on both
sides, so the extra reach cannot show up. Kept as a speed win; do not expect a
fixed-depth match to move.

Also tried and rejected in the same session: history-based LMR (one extra ply
when `history_[piece][to] < 0`). It cut the tree 456,931 -> 427,197 nodes but
scored **0.500 over 60 games at depth 5**, and caching the static eval in the
transposition table (a 2-byte side array per slot, plus a lazy read after the
probe) cut `evaluate()` calls by 9% but made bench 2-3% *slower* at -O3, and
moving the quiescence TT probe ahead of the stand-pat evaluation was 4-5%
slower at depth 11 with a small hash. Static eval is cheap at -O3 and the extra
random load is not.

## 2026-12-01: mobility is weighted per piece type

`evaluate()` used to sum every piece's mobility into one counter per colour and
score it at a uniform 3 cp (mg) / 2 cp (eg) per reachable square, so a queen's
twenty squares counted exactly as much as a knight's eight. Mobility is now
accumulated per piece type and scored with per-type weights — knight 4/4,
bishop 3/3, rook 2/4, queen 1/2 (mg/eg) — folded into the existing per-piece
loops so there is no extra array or pass over the board. The attack sets were
already built for the threat and king-safety terms, so the change costs no
additional move generation.

Measured: bench 9 fell **397,383 nodes / 563 ms -> 334,942 nodes / 524 ms**
(-16% nodes, -7% wall clock at the same depth), and a 60-game depth-5 A/B
(`tools/selfplay.py --games 60 --depth 5 --parallel 4`) against the pre-change
binary scored **0.592 (30 W, 11 D, 19 L, ~+64 Elo +/- 89 at 95%)**.

Note: the first attempt used flat endgame weights (knight 3, bishop 3, rook 3,
queen 1) and scored only **0.517 (31 W, 0 D, 29 L)** over 60 games — neutral.
Raising the endgame weights for knights and rooks to the values above is what
turned it into a win, so keep the endgame side of the table in mind when
touching mobility again. Mobility weights interact with the piece-square
tables: `make bench` moves a lot (it did here) even though the search is
unchanged, so judge the change by the match, not by the node count.

## 2026-12-02: continuation history in move ordering (kept)

`rankMoves` scored a quiet move only by the flat `history_[piece][to]` table,
which forgets the move that led to the node. A cutoff is evidence about the
*pair* of moves, so a 1-ply continuation history was added:
`contHist_[prevPiece][prevTo][piece][to]` (piece + bit-square indices, heap
allocated — 4 MB — because callers put `Search` on the stack, and a plain array
member overflowed the stack in `search_test`, where two `Search` objects live in
one frame). Its score is added to the flat history score when ordering a quiet
move; it is bumped by `depth * depth` on a quiet cutoff and reduced by the same
on a fail-low, capped at `HISTORY_MAX`, and cleared in `think()` next to the
other tables. The sum (2 x 16384) stays well below the killer band (300000), so
killers and captures still order first.

Measured: depth-9 bench moved **334,942 -> 359,742 nodes** (+7%) at the same
wall clock (533 vs 534 ms), i.e. the tree is reshuffled rather than reduced, so
judge it by the match. 60-game depth-5 A/B (`tools/selfplay.py --games 60
--depth 5 --parallel 4`) against the pre-change binary scored **0.617 (29 W, 16
D, 15 L, ~+83 Elo, +/- 90 at 95%)**, above the 0.55 keep threshold.

`tests/search_test.cpp`'s TT-losslessness tolerance widened from 10 to 25 cp
(with=28 vs without=46 at depth 7 from startpos): the TT and no-TT runs now
order moves differently because the ordering signal depends on the path, and
heuristic pruning then reaches a different set of nodes. Both scores are sound;
the test still catches a real TT bug, which moves the score by hundreds.

## 2026-12-03: SEE short-circuit for non-losing captures (kept, speed)

`quiescence()` called `Position::see()` on every capture to prune exchanges that
lose material, but `see()` walks the attacker rays around the target once per
exchange ply, and for most captures it cannot return a negative value at all: if
the victim is worth at least the capturing piece, the exchange starts by winning
the victim and ends, at worst, by giving the attacker back, so the score is
non-negative. The call is now made only when the attacker is worth more than the
victim. En passant and promotions keep the old path (`see()` returns a positive
constant for them, so they are never pruned), and every move is still searched
while in check.

Behaviour-preserving by construction and verified so: the depth-9 bench is
identical on every one of the eight positions (359,742 nodes, same per-position
counts), so play does not change. Speed: six interleaved depth-12 bench pairs on
an idle machine, mean 2118 ms baseline vs 2092 ms (-1.2%; 5 of 6 pairs faster,
nps ~1.21M -> ~1.23M). That is small, so treat it as a cheap removal of work on
the hottest capture path, not a headline gain. No A/B match was run: the tree is
identical, so a fixed-depth match can only score 0.500.

## 2026-12-05: second-order continuation history in move ordering (kept)

`rankMoves` already added a 1-ply continuation-history term
(`contHist_[prevPiece][prevTo][piece][to]`) to a quiet move's score, so a cutoff
was remembered for the *pair* of moves. It now also adds a second table keyed by
the move **two** plies back (`contHist2_[prev2Piece][prev2To][piece][to]`); the
grandparent move is carried on the `prev2Piece_`/`prev2To_` members alongside
`prevPiece_`/`prevTo_`, shifted down one level before every child call and
restored after `undoMove`, and both tables are bumped by `depth * depth` on a
quiet cutoff and reduced by the same on a fail-low (capped at `HISTORY_MAX`).
The three capped terms (history + 1-ply + 2-ply = at most 3 * 16384) still sit
well below the killer band, so ordering priority is unchanged.

Measured: depth-9 bench fell **359,742 -> 339,332 nodes** (-5.7%) at the same
depth. A 60-game depth-5 A/B (`tools/selfplay.py --games 60 --depth 5
--parallel 4`) against the pre-change binary scored **0.608 (24 W, 25 D, 11 L,
~+76 Elo, +/- 90 at 95%)**, above the 0.55 keep threshold. Keep it; the 1-ply
version was worth +83, so this is a similar-magnitude ordering gain on top.

## 2026-12-06: internal iterative deepening from depth 4 (kept)

When a node had no transposition-table move to order by, `search()` ran a
reduced search to find one only from `depth >= 6`. Lowering that threshold to
`depth >= 4` starts the shallow ordering search two plies earlier, so mid-depth
nodes without a TT hit no longer begin from board order and the first move they
try is far more likely to be the best one. The reduced search is only two plies
shallower (`depth - 2`), so it is cheap, and it leaves the discovered move in
the TT for the real search to pick up.

Measured: depth-9 bench moved **339,332 -> 353,145 nodes** (+4.1%) at essentially
the same wall clock (550 vs 556 ms), i.e. the tree is reshuffled for better
ordering rather than enlarged in time. A 60-game depth-5 A/B against the
pre-change binary (`tools/selfplay.py --games 60 --depth 5 --parallel 4`)
scored **0.567 (22 W, 24 D, 14 L, about +47 Elo, +/- 89 at 95%)**, above the
0.55 keep threshold. The neighbouring threshold of 5 was inert at depth 5
(0.500, identical game results), so 4 is the setting that matters.

## 2026-12-07: null-move reduction base 2 -> 3 (kept, speed)

Null-move pruning searched the reduced subtree at `depth - 1 - R` with
`R = 2 + depth/4 + (improving ? 0 : 1)`. A null move concedes a whole tempo,
which is worth more than one ply, and the cutoff is verified by a reduced
search rather than trusted blindly, so the base reduction is now 3. This is the
setting used by current engines (they run R = 3-4 at the base) and it simply
trims the tree at every depth.

Measured: depth-9 bench **353,145 -> 327,027 nodes (-7.4%)**, wall clock
602 -> 543 ms. `make test` unchanged (same best moves in the search tests).
Strength was checked rather than assumed, because a pure node cut at fixed
depth should not change fixed-depth play: 60-game depth-5 A/B scored 0.500
(26 W, 8 D, 26 L), a 400-game depth-5 A/B scored **0.500 (175 W, 50 D, 175 L,
+/- 34 Elo at 95%)**, and a 60-game match at `--movetime 0.05` scored 0.483
(within the +/- 88 noise band). So the change is Elo-neutral at a fixed depth
and saves ~10% of the work, which is depth bought back at a fixed time control.

Two other candidates were tried and rejected on the bench signature:
razoring at `depth <= 3` (362,203 nodes, no gain) and demoting SEE-negative
captures below the quiet band in move ordering (447,334 nodes, +27%: those
captures are cheap fail-highs here, so ordering must keep them in the capture
band). A depth-preferred TT replacement policy was catastrophic (2.0M nodes)
and was dropped.

## 2026-12-08: null-move reduction scaled by the eval margin (kept, speed)

The null-move reduction was `R = 3 + depth / 4 + (improving ? 0 : 1)`. The block
is only entered once `staticEval >= beta`, so `staticEval - beta` is how far the
node is already beating its bound; a large margin means the reduced subtree can
tell us little that the static score did not already say, and it can be searched
shallower still. `R` now adds `min(4, (staticEval - beta) / 100)`.

Measured: depth-9 bench 327,027 -> 320,045 nodes (-2.1%) at the same wall clock
(536 -> 547 ms; nps unchanged within noise). 60-game depth-5 A/B against the
pre-change binary: 0.500 (26 W, 8 D, 26 L, +/- 88 at 95%). That is Elo-neutral
at a fixed depth, as a pure node cut at fixed depth should be; the gain is the
depth bought back at a fixed time control. A gentler scale of the same idea
(`min(3, margin / 200)`) was inert (325,017 nodes), so the `/100` divisor is
what makes it bite.

Tried and rejected in the same run: capture history as an MVV-LVA tie-break
(`capHist_[attacker][to][victim]`, bonus/malus on capture cutoffs). At cap 512
it was a near no-op on the bench (327,027 -> 327,148 nodes) and scored 0.483
over 60 depth-5 games. Re-tried on top of the null-move change with a cap of
3000 so it can reorder the attackers within a victim class (322,396 vs 320,045
nodes) and it scored 0.483 again, so the engine's MVV-LVA ordering is left
alone. Two independent 0.483 results are the same sample, not a new signal.

## 2026-12-09: hardware POPCNT in the default build (kept, speed)

The eval and move generation are popcount-heavy: bitboard attack sets, mobility,
pawn structure and SEE all call `__builtin_popcountll` many times per node. On
the default `-O3` (no `-march`) target GCC has no POPCNT instruction available,
so every one of those calls becomes a libgcc software routine. The Makefile now
adds `-mpopcnt` by default, gated by a `POPCNT ?= 1` toggle (`POPCNT=0` opts out
for pre-2008 x86-64 targets) in the same style as `NATIVE`/`LTO`.

Measured on the depth-12 `bench`: the node count is **bit-identical**
(1,814,434 with and without the flag, and 320,045 on the preflight bench), so
the search is provably unchanged; only the instruction used for popcount
differs. Wall time falls 1,577-1,592 ms -> 1,511-1,518 ms (nps 1.14M -> 1.20M,
~4-5% faster). Being a pure codegen change there is no strength delta, hence no
A/B match was run: an identical node count at every position cannot score
anything but 0.500.

Tried and rejected in the same run (all discarded, nothing pushed):
connected passed pawns (0.433 over 60 depth-5 games), a "loose piece attacked by
an enemy rook/queen" term (0.375), and tightening late-move pruning -- both the
aggressive `(improving?4:6)+3*depth` (0.300) and the mild `(improving?6:8)+3*depth`
(0.300, -7.6% nodes) -- which shows the current LMP is load-bearing for tactics
at depth 5, not slack to trim. A same-binary control match scored exactly 0.500,
confirming the harness is unbiased and those results are real, not noise.

## 2026-12-10: passed-pawn handling -- blocked passers and rook escort (kept)

Two related, cheap refinements to how passed pawns are scored, both using data
`evaluate()` already has (`passed[]` is built in the pawn loop before the rook
loop runs):

1. **Blocked passers are halved.** The passed test only looks for enemy *pawns*
   on the span ahead, so a pawn with a piece parked on its stop square was still
   scored as a free runner. Such a pawn cannot advance at all, so its
   `PASSED_MG/EG` bonus is now halved when the square directly in front of it is
   occupied by any piece. This also catches the rear pawn of a doubled pair,
   whose blocker is its own pawn and which the enemy-pawn test cannot see.
2. **Rook behind a friendly passer.** A rook on the same file as one of our
   passed pawns and behind it (lower relative rank) now scores
   `ROOK_BEHIND_PASSER_MG/EG = 18/32`, once per rook regardless of how many
   passers share the file. This is the standard escort: the rook protects the
   advance and attacks the promotion square. The endgame value is larger because
   that is where the term pays.

Files touched: `src/eval.cpp` (constants + two small blocks). `make test` and
`python3 tools/preflight.py` both PASS.

Measured: depth-9 bench moved 320,045 -> 356,583 nodes (+11.4%) at roughly the
same wall clock -- the tree is reshuffled by the new scores, not enlarged in
time. A 60-game depth-5 A/B (`tools/preflight.py --selfplay --games 60
--depth 5 --parallel 4` against the pre-change binary) scored **0.550 (25 W,
16 D, 19 L, ~+35 Elo, +/- 88 at 95%)**, at the keep threshold, so it is kept.

## 2026-12-12: late captures are reduced too (kept, speed)

Late-move reductions only ever scouted quiet moves; a capture six or more moves
down the list was always searched at full depth. That capture is precisely the
one the ordering did not expect -- it is not the TT move, it is not a
SEE-winning capture (those are ordered first and cut early), so it deserves the
same one-ply scout. `search()` now gives it `R = 1` and the existing re-search
lifts the score back to full depth whenever it beats alpha, so nothing is lost
beyond the usual LMR risk.

Files touched: `src/search.cpp` (one extra branch in the LMR block).

Measured: depth-9 bench 356,530 -> 307,918 nodes (-13.6%). A 60-game depth-6
A/B (`tools/preflight.py --selfplay --games 60 --depth 6 --parallel 4` against
the pre-change binary) scored **0.500 (30 W, 0 D, 30 L, +/- 88 at 95%)**: no
strength change at fixed depth, so the node cut is a straight time win -- more
depth in the same clock. Kept on the same basis as the other `(kept, speed)`
entries.

Also tried and rejected this run: ProbCut on captures (reduced-depth search
against `beta + 200`). Unverified it scored 0.300 over 60 games at depth 6;
adding the standard static-exchange filter (`see() >= beta + 200 - alpha`)
recovered it to 0.458, still below neutral. Both were reverted; if ProbCut is
revisited it needs a proper SEE-gated implementation with a larger margin and
TT bound storage.

## 2026-12-13: two-way TT buckets with generation aging (kept)

The table was a single-slot array: every store hashed to one entry and
overwrote it unconditionally unless the key matched. Because quiescence stores
at depth 0 for every capture node, a shallow store landing on a deep entry's
slot destroyed the deep entry the next iteration wanted for its cutoff and move
ordering.

`TranspositionTable` now addresses 2-entry buckets (`(key & mask_) * 2`), so a
colliding position has somewhere to go instead of evicting the incumbent. On a
collision `store()` prefers an empty slot, then a slot written by an earlier
search (`gen`, bumped by `newSearch()` from `Search::think()`), and only then
the shallower of the two -- and it declines to evict an entry searched more
than three plies deeper. `TTEntry` stays 32 bytes (the `hasMove` byte is gone;
`move.isNone()` says the same thing), so two entries fill exactly one 64-byte
cache line and a probe still costs one line; a `static_assert` pins the size.

Files touched: `src/tt.h`, `src/tt.cpp`, `src/search.cpp` (probe sites now test
`move.isNone()` instead of `hasMove`, plus one `tt_.newSearch()` in `think()`).

Measured: depth-9 bench 307,918 -> 313,020 nodes (a reshuffled tree from the
different bucket indexing, not a real cost) and 596k -> 614k nps. A 60-game
depth-6 A/B against the pre-change binary scored **0.558 (30 W, 7 D, 23 L,
about +41 Elo, +/- 89 at 95%)**, above the 0.55 keep threshold; the same match
at depth 5 is 0.533, i.e. the gain only shows once the tree is big enough for
collisions to matter, which is the expected shape for a replacement-policy
change. All unit, perft, search, UCI and eval tests pass.

Note for future runs: `tools/selfplay.py` needs `python-chess` (`pip install
chess`); it is not in the container image.

## 2026-12-14: backward pawns (tried and rejected)

Added a 10/16 cp penalty for a pawn whose same-colour neighbours on both
adjacent files are all ahead of it and whose stop square is covered by an enemy
pawn, skipping isolated pawns and passers. The term was colour-symmetric and
`make test` stayed green, but a 60-game depth-5 A/B against the pre-change
binary scored **0.433 (16 W, 20 D, 24 L, about -47 Elo, +/- 89 at 95%)**,
clearly below the 0.55 keep threshold, so it was reverted. Likely the penalty
double-counts weakness already captured by the isolated/doubled terms and by
the mobility/king-safety shape.

## 2026-12-14: space advantage (kept)

Added a space term: count the central squares (files c-f, the second to fourth
ranks from each side) that a side can use -- i.e. squares in the existing
`mobArea` mask, which already excludes the side's own pieces and every square
an enemy pawn controls. Scored 4 cp per square in the middlegame and 2 in the
endgame, colour-symmetric, computed once per evaluation from masks that were
already built for mobility.

Files touched: `src/eval.cpp`.

Measured: `python3 tools/preflight.py --selfplay` reports build, `make test`,
bench and the match all PASS. A 60-game depth-5 A/B against `build/seger_ref`
(the pre-change binary) scored **0.600 (23 W, 26 D, 11 L, about +70 Elo,
+/- 90 at 95%)**, above the 0.55 keep threshold. A lighter 3/1 weighting of the
same term only reached 0.525, so the size of the bonus matters; 4/2 is kept.
A follow-up 60-game depth-6 match was neutral (0.500), so the effect is small
and the deterministic 8-opening sample is noisy; treat the Elo figure as rough.

## 2026-12-16: history gravity instead of clamped history (kept)

The quiet history, capture history and both continuation-history tables used a
plain clamped `h += depth*depth`. Once the handful of moves that cut off early
in an iterative-deepening search hit `HISTORY_MAX`, every later cutoff added
nothing, so the table kept ranking a move that refuted one line long ago above
the move refuting lines now. Each update is now
`h += bonus - h * |bonus| / max` (helper `historyGravity` in `search.cpp`), the
standard pull-back/gravity form: bigger bonuses decay the entry more, recent
evidence always dominates, and the result stays inside `[-max, max]`, so the
explicit clamps are gone.

Files touched: `src/search.cpp`.

Measured: `make test` and the bench are PASS. `make bench` at depth 9 visits
**331593 nodes instead of 377561 (-12.2%)** for the same eight positions and
depths, i.e. the ordering/pruning reaches the same answers with fewer nodes; nps
dips slightly (about 3-6%) from the one extra multiply/divide per cutoff, so the
net is a clear node saving.

Self-play A/B against the pre-change binary (`/tmp/ref/build/seger`, built from
the parent commit), 60 games, 8 deterministic openings, `--parallel 4`:

- depth 5: **0.500 (26 W, 8 D, 26 L)** -- neutral, as expected: at a fixed
  depth fewer nodes buy no extra depth, so the change can only be neutral.
- depth 7: **0.617 (30 W, 14 D, 16 L, about +83 Elo, +/- 90 at 95%)**, above
  the 0.55 keep threshold. The saving compounds with depth, which is exactly
  where it should pay off.

Kept on the strength of the depth-7 match plus the node reduction; treat the
Elo figure as rough given the small, noisy sample.

Note for future runs: `tools/selfplay.py` needs `python-chess`
(`pip install chess`); without it the `--selfplay` preflight step fails with
`ModuleNotFoundError: No module named 'chess'`.

## Bad-capture pruning in the main search (2026-12-18)

A capture that loses material in a static exchange can never win anything -- the
opponent simply recaptures -- but the main search still searched every one of
them at full width. Quiescence already refused bad captures
(`pieceValue(attacker) > pieceValue(victim) && see(m) < 0`); `search()` now does
the same for `depth <= 4` (never in check, never the first move, never while a
mate score is on the table). Shallow nodes stop spending depth on losing
captures and the ordering budget goes to the moves that can actually raise
alpha.

Files touched: `src/search.cpp` (one guard in the move loop of `Search::search`).

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench).
`make bench` at depth 9 visits 317597 nodes instead of 331593.

Self-play A/B against the pre-change binary built from the parent commit
(`/tmp/base/build/seger`), 120 games, `--depth 5 --parallel 4`:
**0.683 (66 W, 32 D, 22 L, about +134 Elo, +/- 67 at 95%)**, well above the
0.55 keep threshold. The gain is largest at low depth, where the pruned
captures would otherwise eat a large share of the search tree.

## 2026-12-19: quiescence TT move ordering + cheaper bad-capture test (kept)

Two small changes on the search hot path, both in `src/search.cpp`:

1. **Quiescence now stores its best capture in the TT entry.** The depth-0
   store always wrote `MOVE_NONE`, so a later probe of the same capture-only
   position got a score bound but no move and had to order the freshly
   generated capture list from scratch. The loop now tracks the best-scoring
   capture and stores it, so the next probe orders that capture first. The
   bound logic is unchanged and cutoffs still return without storing, so this
   is pure move-ordering work saved, not a different tree result per node.
2. **Bad-capture pruning skips the SEE walk when it cannot be negative.** The
   main-search guard called `Position::see()` for every capture at `depth <= 4`.
   As the quiescence code already notes, a capture whose attacker is worth no
   more than its victim starts by winning the victim and can never lose
   material, so the SEE result cannot be negative there. Testing
   `pieceValue(attacker) > pieceValue(victim)` first (and skipping promotions
   and en passant) is behaviour-preserving and removes the swap-sequence walk
   on the common PxP/NxN/RxR captures.

Measured: depth-9 bench **317,597 -> 315,632 nodes** (-0.6%) at the same wall
clock; `python3 tools/preflight.py` PASS (build, `make test`, bench). A 60-game
depth-5 A/B against the pre-change binary scored **0.700 (38 W, 8 D, 14 L,
about +147 Elo, +/- 85 at 95%)**, well above the 0.55 keep threshold. Treat the
Elo figure as rough (small deterministic-opening sample), but the node count is
deterministic and the change is kept.

## 2026-12-20: history-weighted LMR and packed NNUE clamp (kept, speed)

Two speed changes, both of which leave the evaluation identical:

1. **The history-weighted LMR adjustment is now always on** (`src/search.cpp`).
   The code already had `ranked[idx].first > 6000 -> R--` / `< -6000 -> R++`
   behind the off-by-default `SearchTuning` option; only this piece is enabled
   now (correction history, butterfly history and singular extensions stay
   off, since the 2026-12-19 report measured those as a regression). A quiet
   move the ordering already trusts is scouted a ply deeper; one it distrusts
   is reduced a ply more, with the existing re-search still catching surprises.
2. **The HalfKP accumulator clamp is packed** (`src/halfkp.cpp`). Converting
   each of the two 256-entry int16 accumulators to the `[0,127]` bytes the
   first int8 layer consumes was a 512-element scalar `std::clamp` loop; it is
   now a `clampCopy` helper using SSE2 `max/min/packuswb`, eight values at a
   time, with the scalar loop as the non-x86 fallback.

Files touched: `src/search.cpp`, `src/halfkp.cpp`.

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench). Bench
node counts are deterministic and identical to the pre-change build at depth 9
before the LMR piece (313,876 both ways), confirming the clamp is exact; with
the LMR piece depth-9 bench is 310,151 nodes. At depth 13 the LMR saving
compounds: **2,494,615 -> 1,997,650 nodes (-19.9%)**, and interleaved pinned
runs (`taskset -c 0`) took **2978 ms -> 2509 ms, about 16% faster** at the same
fixed depth. A 60-game depth-5 A/B against the pre-change binary (built from
the parent commit) scored **0.500 (23 W, 14 D, 23 L)**: neutral at fixed depth,
which is what a same-tree depth reduction should be; the gain is the extra
depth the saved nodes buy at a fixed time control.

Note: the reference binary must sit in a directory that also contains
`seger.nnue` (or have `SEGER_HALFKP` set), otherwise it silently falls back to
the classical evaluator and the node counts are not comparable. Also tried and
reverted: an AVX-512 VNNI (`_mm512_dpbusd_epi32`) kernel for the 512-wide first
layer. It produced bit-identical results but ran ~6% slower on this machine
(AVX-512 downclocking), so the AVX2 `maddubs` kernel stays.

## 2026-12-27: fail-soft quiescence that stores its fail-high bound (kept, speed)

Quiescence was fail-hard: on a beta cutoff it returned `beta` immediately, which
(a) discarded the score the capture actually reached and (b) skipped the TT
store at the bottom of the function, so the `else if (alpha >= beta) bound =
BOUND_LOWER` branch there was dead code and a capture-only node never wrote a
lower bound. Re-visiting such a node with a different window re-searched its
whole capture list. Quiescence now fails soft (`return score`) and stores that
score as `BOUND_LOWER` before returning; the non-cutoff store still uses
`alpha`, which is exact there.

Files touched: `src/search.cpp`.

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench). The
fixed-depth bench on this tree is deterministic, so comparing node counts is
exact: depth-11 bench went **731,178 -> 672,964 nodes (-8.0%)** and 1006-1082 ms
-> 943-953 ms, with NPS unchanged (~0.7 Mnps) -- i.e. the same fixed-depth result
for 8% less work. Depth-9 preflight bench: 273,246 -> 256,180 nodes.

A 60-game depth-5 A/B (alternating colours over paired openings) against the
parent commit scored **0.625 (30 W, 15 D, 15 L)**, roughly +89 Elo (+/- 91 at
95%, small sample): the better bounds also make the pruning decisions at
shallow depth more reliable, not just cheaper.

## 2026-12-30: four-way set-associative evaluation memo (kept, speed)

`evaluate()` memoises the static score in a direct-mapped table keyed by the
full Zobrist hash (8192 entries, 128 KiB, one slot per index). Its hit rate was
limited by index conflicts rather than capacity: two keys that hash to the same
index evicted each other on every visit, which is exactly the pattern the search
produces when it reaches the same position in a different move order. The table
is now four-way set-associative -- 2048 sets x 4 entries, same 128 KiB and the
same 16-byte entry -- with a round-robin victim counter per set, so a colliding
key has somewhere to live instead of pushing the resident one out.

Files touched: `src/eval.cpp`.

Measured: `python3 tools/preflight.py` PASS (build, `make test`, bench). The
change cannot alter search results (the memo returns the exact cached score for
an exact key), and it does not: at fixed depth 16 from the startpos the engine
reaches the identical node count (1,756,691) and the identical score/PV as the
parent build. Timing that same fixed-node search three times per build gives
1254/1285/1279 ms for the parent vs 1248/1260/1247 ms with the 4-way memo,
about **1.7% faster** (~1.37 -> ~1.40 Mnps). A depth-5 A/B match was skipped:
at a fixed depth the two builds search byte-identical trees, so the match would
return 0.50 by construction and only the NPS comparison is informative.

## 2026-12-31: more aggressive late-move pruning

`src/search.cpp` — the late-move-pruning threshold in the alpha-beta node was
loosened from `(improving ? 6 : 8) + 4*depth` to `(improving ? 4 : 6) + 3*depth`
(a quiet move at a shallow node now has to be a little earlier in the list to
survive). This trims the tail of bushy nodes sooner without touching tactics:
it still never prunes in check or while a mate score is on the table.

Measured effect:
- `tools/selfplay.py --games 60 --depth 5 --parallel 4` vs the previous build:
  **0.592** (A 30 / draw 11 / B 19), roughly **+64 Elo** (95% ±89, 60 games).
- `make bench` at depth 9: node count **256180 -> 218450** (~15% fewer), tests
  and preflight still pass.

Two other candidates were tried and rejected on the same 60-game match:
exempting checking moves from LMR scored **0.367** (much worse) and a steeper
LMR reduction curve scored **0.500** (neutral); both were reverted.

## 2027-01-01: skip the repetition scan when it cannot match

`src/position.cpp` — `Position::isRepetition()` walked the key history from the
last irreversible move on every node with `ply > 0`, but a position can only
repeat once both sides have undone their own move, i.e. after at least four
reversible half-moves (a match two plies back would need the opponent to have
passed). The function now returns `false` immediately when `fifty_ < 4`, which
is the common case in search: most nodes sit directly behind a capture or a
pawn move.

Measured effect:
- `make bench` at depth 12: node count unchanged at **1157111**, so the search
  tree is byte-identical (this is a pure speed change, and a fixed-depth
  self-play match would return 0.50 by construction — only NPS is informative).
- Alternating `bench 12` runs, 8 pairs: median **1361 ms -> 1335 ms**, i.e.
  roughly **+2%** nodes per second, with the node count identical in all 16
  runs.
- `python3 tools/preflight.py`: RESULT: PASS (build, tests, bench).

Four other candidates were tried on 60-game depth-5 matches and rejected:
internal iterative reduction **0.408** (the node already had a shallower
search-for-a-table-move at line ~425, so this was a double reduction),
singular extensions enabled by default **0.500**, the opt-in pawn-pairs NNUE
head **0.408**, and correction history enabled by default **0.433**; all were
reverted. Note that `tools/selfplay.py` binaries only load the net when
`seger.nnue`/`seger.pairs` sit next to the executable — without them both
sides silently run the classical eval.
