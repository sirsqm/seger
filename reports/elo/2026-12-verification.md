# Verification of a097831, 2026-12-19

## Relative strength

Against `e6198ed`, the default configuration scored **199.5/400**
(131 wins, 137 draws, 132 losses). The paired estimate is **-0.9 Elo**,
with an approximate 95% interval of **-27 to +25**.

The match used 40 ms per move, 32 MB hash, one thread per engine,
200 openings with colours reversed and four concurrent games. A +200
Elo improvement is incompatible with this result under these conditions.

## Stockfish 19 anchors

Both engines used 100 ms per move, 32 MB hash and one thread. Stockfish
used `UCI_LimitStrength`. Each anchor played 80 games over the same
40 colour-paired openings. Games reaching 300 plies counted as draws.
Two anchor workers ran concurrently with the four self-play workers on
the same host, which may affect wall-clock results.

| Stockfish UCI_Elo | W / D / L | Score | Seger estimate | Paired 95% interval |
| --- | --- | --- | --- | --- |
| 2700 | 37 / 18 / 25 | 46/80 | 2753 | 2691–2818 |
| 2800 | 15 / 31 / 34 | 30.5/80 | 2716 | 2662–2766 |

A pooled logistic fit gives **approximately 2734** on this Stockfish
limited-strength scale. A paired-opening bootstrap gives an approximate
95% interval of 2692–2774. This is a local estimate, not a FIDE rating.

## Reproduction

Build both commits separately and use Python with `python-chess`.

```sh
python3 tools/selfplay.py --a build/seger --b /path/to/e6198ed/seger \
  --games 400 --movetime 0.04 --parallel 4 --openings tools/paired_openings.txt \
  --max-seconds 1500 --json match.json
python3 tools/verify_anchors.py --seger build/seger --stockfish /path/to/stockfish \
  --openings tools/paired_openings.txt --offset 110 --elo 2700 --elo 2800 \
  --games 80 --movetime 0.1 --parallel 2 --json anchors.json
```

[Raw match results](2026-12-verification.json)
