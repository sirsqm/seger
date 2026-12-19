# NNUE and search experiments, 2026-12-19

Baseline is `e6198ed`. Matches used 40 ms per move, one thread per engine,
32 MB hash and paired openings with colours reversed. Elo intervals below
use the normal approximation to the opening-pair scores.

| Candidate | Games | W / D / L | Score | Elo difference, approximate 95% interval |
| --- | ---: | ---: | ---: | ---: |
| Pawn pairs and search tuning | 200 | 54 / 84 / 62 | 96/200 | -14 (-53 to +25) |
| Pawn pairs only | 120 | 37 / 34 / 49 | 54/120 | -35 (-86 to +15) |
| Search tuning only | 120 | 31 / 33 / 56 | 47.5/120 | -74 (-127 to -23) |

The experimental pawn-pair head has eight clipped hidden units trained on
2,297 Stockfish 19 depth-8 examples. The unscaled validation RMSE was
268.28 cp versus 268.61 cp for the initial head. The exported
head scales the residual by one half. Its match result does not establish a gain.

Search tuning adds correction history, singular extensions, butterfly history
and history-dependent reductions. The search-only result indicates a regression.
Both experimental features therefore default to off and can be enabled with
the UCI options `PawnPairs` and `SearchTuning`.

The default retains the previous search heuristics and HalfKP network.
The build also adds per-thread accumulator refresh caches, staged move
ordering, optional parallel search with a synchronized transposition table,
and a paired-match gate. Fixed-depth checks with experiments disabled
matched the baseline node counts and scores on three positions.

A fixed-depth start-position benchmark at depth 11 visited 136,379 nodes
in both builds. Median wall times over five alternating runs were 0.222 s
for the new build and 0.219 s for the baseline. This small difference is
within the limits of a short timing test.

## Default configuration match

The default configuration scored 85/160 (57 W, 56 D, 47 L), approximately
+22 Elo (-25 to +69 at 95%) against `e6198ed`. The result is inconclusive.
No +200 Elo gain has been demonstrated.

The earlier Stockfish 19 absolute estimate of approximately 2,740 applies to
`e6198ed`. No new absolute anchor was measured for this build.
