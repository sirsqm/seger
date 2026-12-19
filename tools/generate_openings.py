"""Generate reproducible, paired opening positions with a local UCI engine."""
import argparse
from pathlib import Path
import random

import chess
import chess.engine


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--count", type=int, default=100)
    parser.add_argument("--seed", type=int, default=2026)
    args = parser.parse_args()
    rng = random.Random(args.seed)
    positions = set()
    lines = []
    with chess.engine.SimpleEngine.popen_uci(str(Path(args.engine).resolve())) as engine:
        engine.configure({"Threads": 1, "Hash": 32})
        while len(lines) < args.count:
            board = chess.Board()
            moves = []
            for _ in range(rng.choice((6, 8, 10))):
                if board.is_game_over():
                    break
                choices = engine.analyse(board, chess.engine.Limit(depth=5), multipv=3)
                choices = [c["pv"][0] for c in choices if c.get("pv")]
                if not choices:
                    break
                move = rng.choices(choices, weights=[5, 3, 2][:len(choices)])[0]
                moves.append(move.uci())
                board.push(move)
            key = " ".join(board.fen().split()[:4])
            if len(moves) >= 6 and key not in positions and not board.is_check():
                positions.add(key)
                lines.append(" ".join(moves))
    args.out.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
