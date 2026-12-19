#!/usr/bin/env python3
"""Collect HalfKP and teacher scores for training the pawn-pair residual head."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import random
import subprocess
import threading

import chess
import chess.engine

local = threading.local()
resources = []
resource_lock = threading.Lock()


def initialize(teacher, seger):
    if hasattr(local, "teacher"):
        return
    local.teacher = chess.engine.SimpleEngine.popen_uci(teacher)
    local.teacher.configure({"Threads": 1, "Hash": 16})
    local.base = subprocess.Popen([seger], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  text=True, bufsize=1, env=dict(os.environ, SEGER_NO_PAIRS="1"))
    with resource_lock:
        resources.append((local.teacher, local.base))


def static_score(board):
    proc = local.base
    proc.stdin.write("position fen " + board.fen() + "\neval\n")
    proc.stdin.flush()
    return int(proc.stdout.readline().strip().split()[-1])


def game(index, teacher, seger):
    initialize(teacher, seger)
    rng = random.Random(index + 881)
    board = chess.Board()
    rows = []
    for ply in range(100):
        if board.is_game_over():
            break
        if ply >= 8 and ply % 4 == index % 4:
            info = local.teacher.analyse(board, chess.engine.Limit(depth=8))
            score = info["score"].pov(board.turn).score(mate_score=1500)
            rows.append([board.fen(), static_score(board), max(-1200, min(1200, score))])
        if ply < 6 or rng.random() < .13:
            moves = list(board.legal_moves)
            move = rng.choices(moves, weights=[3 if board.is_capture(m) else 1 for m in moves])[0]
        else:
            move = local.teacher.play(board, chess.engine.Limit(nodes=1200)).move
        if move is None:
            break
        board.push(move)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--teacher", required=True, help="UCI teacher executable")
    parser.add_argument("--seger", required=True, help="HalfKP baseline executable")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--games", type=int, default=120)
    parser.add_argument("--workers", type=int, default=4)
    args = parser.parse_args()
    if args.games < 1 or args.workers < 1:
        parser.error("games and workers must be positive")
    try:
        with args.out.open("w", encoding="utf8") as out, ThreadPoolExecutor(args.workers) as pool:
            jobs = pool.map(lambda i: game(i, args.teacher, args.seger), range(args.games))
            for n, rows in enumerate(jobs, 1):
                for row in rows:
                    out.write(json.dumps(row) + "\n")
                if n % 10 == 0:
                    out.flush()
                    print("games", n, flush=True)
    finally:
        for teacher, base in resources:
            teacher.quit()
            base.stdin.close()
            base.wait(timeout=10)


if __name__ == "__main__":
    main()
