"""Generate NNUE training positions with a local UCI teacher.

The teacher is used as a separate process. Supply a legally obtained binary.
Each worker writes a shard; validation is split by game.
"""
import argparse
import multiprocessing as mp
from pathlib import Path
import random

import chess
import chess.engine
import numpy as np

OPENINGS = [
    [], ["e2e4", "e7e5"], ["e2e4", "c7c5"], ["e2e4", "e7e6"],
    ["d2d4", "d7d5"], ["d2d4", "g8f6"], ["g1f3", "d7d5"],
    ["c2c4", "e7e5"], ["e2e4", "c7c6"], ["d2d4", "f7f5"],
]


def features(board, perspective):
    values = []
    for square, piece in board.piece_map().items():
        oriented = square ^ (56 if perspective == chess.BLACK else 0)
        values.append(((piece.color != perspective) * 6 + piece.piece_type - 1) * 64 + oriented)
    return values


def encode(board):
    result = np.full((2, 32), 768, dtype=np.int16)
    for i, color in enumerate((board.turn, not board.turn)):
        f = features(board, color)
        result[i, :len(f)] = f
    return result


def generate(job):
    teacher, depth, count, seed, destination = job
    rng = random.Random(seed)
    xs, ys, validation = [], [], []
    with chess.engine.SimpleEngine.popen_uci(teacher) as engine:
        engine.configure({"Threads": 1, "Hash": 32})
        while len(xs) < count:
            board = chess.Board()
            for move in rng.choice(OPENINGS):
                board.push_uci(move)
            for _ in range(rng.randint(0, 5)):
                if board.is_game_over():
                    break
                board.push(rng.choice(list(board.legal_moves)))
            is_val = rng.random() < 0.1
            for ply in range(160):
                if board.is_game_over(claim_draw=True):
                    break
                info = engine.analyse(board, chess.engine.Limit(depth=depth))
                pv = info.get("pv", [])
                if not pv:
                    break
                score = info["score"].pov(board.turn).score(mate_score=10000)
                if ply % 2 == 0 and not board.is_check() and abs(score) < 1600:
                    xs.append(encode(board))
                    ys.append(max(-800, min(800, score)) / 400.0)
                    validation.append(is_val)
                    if len(xs) >= count:
                        break
                move = pv[0]
                if rng.random() < 0.08:
                    move = rng.choice(list(board.legal_moves))
                board.push(move)
    np.savez_compressed(destination, x=np.asarray(xs), y=np.asarray(ys, dtype=np.float32),
                        validation=np.asarray(validation, dtype=np.bool_))
    return len(xs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--teacher", required=True)
    parser.add_argument("--positions", type=int, default=20000)
    parser.add_argument("--depth", type=int, default=7)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--seed", type=int, default=12345)
    args = parser.parse_args()
    if args.positions < 1 or args.workers < 1 or args.depth < 1:
        parser.error("positions, workers and depth must be positive")
    args.out.mkdir(parents=True, exist_ok=True)
    workers = min(args.workers, args.positions)
    jobs = [(str(Path(args.teacher).resolve()), args.depth,
             args.positions // workers + (i < args.positions % workers),
             args.seed + i, str(args.out / f"shard-{i:03}.npz"))
            for i in range(workers)]
    with mp.Pool(workers) as pool:
        for n in pool.imap_unordered(generate, jobs):
            print(f"wrote {n} positions", flush=True)


if __name__ == "__main__":
    main()
