#!/usr/bin/env python3
"""Train the quantized eight-unit pawn-pair residual head from JSONL examples."""
import argparse
import json
from pathlib import Path

import chess
import numpy as np


def pair_indices(board, color):
    squares = sorted(s ^ (0 if color == chess.WHITE else 56)
                     for s in board.pieces(chess.PAWN, color))
    return [a * 64 + b for i, a in enumerate(squares) for b in squares[i + 1:]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    rows = [json.loads(line) for line in args.data.read_text(encoding="utf8").splitlines()]
    if len(rows) < 100:
        parser.error("at least 100 examples are required")
    x = np.full((len(rows), 2, 28), 4096, dtype=np.int32)
    y = np.array([np.clip(teacher - base, -500, 500) / 100
                  for _, base, teacher in rows], dtype=np.float32)
    for k, (fen, _, _) in enumerate(rows):
        board = chess.Board(fen)
        for side, color in enumerate((board.turn, not board.turn)):
            ids = pair_indices(board, color)
            x[k, side, :len(ids)] = ids

    rng = np.random.default_rng(42)
    cut = int(len(x) * .8)
    embeddings = rng.normal(0, .01, (4097, 8)).astype("float32")
    embeddings[-1] = 0
    bias = np.full(8, .4, dtype="float32")
    output = rng.normal(0, .04, 8).astype("float32")
    params = [embeddings, bias, output]
    moments = [np.zeros_like(p) for p in params]
    variances = [np.zeros_like(p) for p in params]

    def forward(ids):
        z = embeddings[ids].sum(axis=2) + bias
        h = np.clip(z, 0, 1)
        return (h[:, 0] - h[:, 1]) @ output, z, h

    def validation():
        pred, _, _ = forward(x[cut:])
        return float(np.sqrt(np.mean((pred - y[cut:]) ** 2)) * 100)

    best = validation()
    saved = [p.copy() for p in params]
    step = 0
    for epoch in range(25):
        for ids in np.array_split(rng.permutation(cut), max(1, cut // 64)):
            pred, z, h = forward(x[ids])
            delta = np.clip(pred - y[ids], -1.5, 1.5) / len(ids)
            dh = delta[:, None] * output
            dz = np.stack((dh, -dh), axis=1) * ((z > 0) & (z < 1))
            ge = np.zeros_like(embeddings)
            np.add.at(ge, x[ids].reshape(-1),
                      np.broadcast_to(dz[:, :, None, :], (len(ids), 2, 28, 8)).reshape(-1, 8))
            ge[-1] = 0
            grads = [ge + .002 * embeddings, dz.sum(axis=(0, 1)),
                     (h[:, 0] - h[:, 1]).T @ delta]
            step += 1
            for p, m, v, g in zip(params, moments, variances, grads):
                m *= .9
                m += .1 * g
                v *= .999
                v += .001 * g * g
                p -= .003 * (m / (1 - .9 ** step)) / (np.sqrt(v / (1 - .999 ** step)) + 1e-8)
            embeddings[-1] = 0
        err = validation()
        if err < best:
            best, saved = err, [p.copy() for p in params]
    embeddings, bias, output = saved

    def quantize(a, scale):
        return np.rint(np.clip(a * scale, -32768, 32767)).astype("<i2").tobytes()

    # Scale the residual by one half to limit extrapolation.
    args.out.write_bytes(b"SEGERPP2" + quantize(bias, 256) +
                         quantize(embeddings[:-1], 256) + quantize(output * 50, 256))
    print(f"Best unscaled validation RMSE {best:.2f} cp. Wrote {args.out}")


if __name__ == "__main__":
    main()
