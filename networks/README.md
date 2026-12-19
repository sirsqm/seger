# Network attribution

`nn-62ef826d1a6d.nnue` is the Stockfish 13 default HalfKP network.
The [official Stockfish networks repository](https://github.com/official-stockfish/networks)
states that its networks are provided under CC0.

Source: https://tests.stockfishchess.org/api/nn/nn-62ef826d1a6d.nnue

SHA-256: `62ef826d1a6d11b9e814188025aa02a60815c037292e0ef9bbb9bf4f724e5e63`

The network is copied beside the executable by Make. The HalfKP inference
implementation is specific to Seger and accepts this network format.

## Experimental pawn-pair head

`pawn-pairs.bin` contains an eight-unit clipped neural residual head in
Seger format `SEGERPP2`. It was trained on the examples in
`training/pawn-pairs.jsonl` using `tools/nnue_pairs_train.py`. The examples
contain a FEN, the bundled HalfKP score and a Stockfish 19 depth-8 score,
both from the side to move. See the [experiment report](../reports/elo/2026-12-nnue-search.md)
for match results. The head is disabled by default.
