#!/usr/bin/env python3
"""Measure Seger against paired Stockfish UCI_Elo anchors."""
import argparse
import json
import math
import multiprocessing as mp
from pathlib import Path
import random
import statistics

import chess
import chess.engine

seger = stockfish = None


def initialize(seger_path, stockfish_path, hash_mb):
    global seger, stockfish
    seger = chess.engine.SimpleEngine.popen_uci(seger_path)
    stockfish = chess.engine.SimpleEngine.popen_uci(stockfish_path)
    seger.configure({"Hash": hash_mb, "Threads": 1})
    stockfish.configure({"Hash": hash_mb, "Threads": 1, "UCI_LimitStrength": True})


def play(job):
    elo, index, opening, seconds, max_plies = job
    stockfish.configure({"UCI_Elo": elo})
    board = chess.Board()
    for move in opening:
        board.push_uci(move)
    white = index % 2 == 0
    game = object()
    limit = chess.engine.Limit(time=seconds)
    while not board.is_game_over(claim_draw=True) and board.ply() < max_plies:
        engine = seger if board.turn == white else stockfish
        move = engine.play(board, limit, game=game).move
        if move is None:
            break
        board.push(move)
    score = float((not board.turn) == white) if board.is_checkmate() else .5
    return elo, index, score


def rating(anchor, score):
    score = min(.999, max(.001, score))
    return anchor + 400 * math.log10(score / (1 - score))


def pooled_rating(rows, anchors):
    target = sum(sum(row) for row in rows)
    low, high = 1000., 5000.
    for _ in range(60):
        mid = (low + high) / 2
        expected = sum(len(row) / (1 + 10 ** ((anchor - mid) / 400))
                       for row, anchor in zip(rows, anchors))
        if expected < target:
            low = mid
        else:
            high = mid
    return (low + high) / 2


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seger", required=True)
    parser.add_argument("--stockfish", required=True)
    parser.add_argument("--openings", type=Path, required=True)
    parser.add_argument("--offset", type=int, default=0, help="first opening index")
    parser.add_argument("--elo", type=int, action="append", required=True)
    parser.add_argument("--games", type=int, default=80, help="games per anchor")
    parser.add_argument("--movetime", type=float, default=.1)
    parser.add_argument("--parallel", type=int, default=2)
    parser.add_argument("--hash", type=int, default=32)
    parser.add_argument("--max-plies", type=int, default=300)
    parser.add_argument("--json", type=Path, required=True)
    args = parser.parse_args()
    if args.games < 4 or args.games % 2 or args.offset < 0 or args.movetime <= 0 or args.parallel < 1:
        parser.error("use an even game count >= 4 and positive time and parallelism")
    if len(set(args.elo)) != len(args.elo):
        parser.error("anchors must be unique")
    openings = [line.split() for line in args.openings.read_text(encoding="utf-8-sig").splitlines()
                if line.strip() and not line.lstrip().startswith("#")]
    openings = openings[args.offset:args.offset + args.games // 2]
    if len(openings) != args.games // 2:
        parser.error("not enough openings for the requested offset and game count")
    for opening in openings:
        board = chess.Board()
        for move in opening:
            board.push_uci(move)
    jobs = [(elo, i, openings[i // 2], args.movetime, args.max_plies)
            for elo in args.elo for i in range(args.games)]
    results = {elo: {} for elo in args.elo}
    with mp.Pool(args.parallel, initializer=initialize,
                 initargs=(args.seger, args.stockfish, args.hash)) as pool:
        for elo, i, score in pool.imap_unordered(play, jobs):
            results[elo][i] = score
            print(f"SF {elo}: {len(results[elo])}/{args.games}", flush=True)
    report = {}
    rows = []
    for elo in args.elo:
        values = results[elo]
        pairs = [(values[i] + values[i + 1]) / 2 for i in range(0, args.games, 2)]
        rows.append(pairs)
        score = statistics.mean(pairs)
        margin = 1.96 * statistics.stdev(pairs) / math.sqrt(len(pairs))
        report[elo] = dict(w=sum(v == 1 for v in values.values()),
                           d=sum(v == .5 for v in values.values()),
                           l=sum(v == 0 for v in values.values()), score=score,
                           estimate=rating(elo, score), lo=rating(elo, score - margin),
                           hi=rating(elo, score + margin), pairs=pairs)
        print(f"SF {elo}: estimate {rating(elo, score):.0f} "
              f"[{rating(elo, score - margin):.0f}, {rating(elo, score + margin):.0f}]")
    rng = random.Random(42)
    bootstrap = []
    for _ in range(10000):
        indices = rng.choices(range(args.games // 2), k=args.games // 2)
        bootstrap.append(pooled_rating([[row[i] for i in indices] for row in rows], args.elo))
    bootstrap.sort()
    report["pooled"] = dict(estimate=pooled_rating(rows, args.elo),
                            lo=bootstrap[250], hi=bootstrap[9749])
    print("Pooled:", report["pooled"])
    args.json.write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
