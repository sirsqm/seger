"""Verify HalfKP inference and incremental updates against a scalar reference."""
import math
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import unittest

import chess

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "build" / ("seger.exe" if os.name == "nt" else "seger")


def indices(board, color):
    flip = 0 if color == chess.WHITE else 63
    king = board.king(color) ^ flip
    return [king * 641 + ((p.piece_type - 1) * 2 + (p.color != color)) * 64
            + (sq ^ flip) + 1 for sq, p in board.piece_map().items()
            if p.piece_type != chess.KING]


class HalfKPTest(unittest.TestCase):
    def test_reference_and_incremental(self):
        rng = random.Random(72)
        boards = []
        board = chess.Board()
        moves = []
        for _ in range(35):
            board.push(rng.choice(list(board.legal_moves)))
            moves.append(board.peek().uci())
            boards.append((board.copy(), "position startpos moves " + " ".join(moves)))
        for fen, move in [
            ("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", "e1g1"),
            ("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", "e5d6"),
            ("4k3/P7/8/8/8/8/8/4K3 w - - 0 1", "a7a8q"),
        ]:
            board = chess.Board(fen)
            board.push_uci(move)
            boards.append((board, "position fen " + fen + " moves " + move))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "fixture.nnue"
            description = b"HalfKP test fixture"
            bias = [rng.randint(0, 100) for _ in range(256)]
            rows = {}
            for board, _ in boards:
                for color in (chess.WHITE, chess.BLACK):
                    for index in indices(board, color):
                        if index not in rows:
                            rows[index] = [rng.randint(-8, 8) for _ in range(256)]
            layers = []
            for ins, outs in ((512, 32), (32, 32), (32, 1)):
                b = [rng.randint(-1000, 1000) for _ in range(outs)]
                w = [[rng.randint(-4, 4) for _ in range(ins)] for _ in range(outs)]
                layers.append((b, w))
            with path.open("wb") as f:
                f.write(struct.pack("<III", 0x7af32f16, 0x3e5aa6ee, len(description)))
                f.write(description)
                f.write(struct.pack("<I256h", 0x5d69d7b8, *bias))
                start = f.tell()
                f.seek(start + 41024 * 512)
                f.write(struct.pack("<I", 0x63337156))
                for b, w in layers:
                    f.write(struct.pack("<" + "i" * len(b), *b))
                    for row in w:
                        f.write(struct.pack("<" + "b" * len(row), *row))
                for index, row in rows.items():
                    f.seek(start + index * 512)
                    f.write(struct.pack("<256h", *row))

            def reference(board):
                inp = []
                for color in (board.turn, not board.turn):
                    acc = bias.copy()
                    for index in indices(board, color):
                        acc = [a + b for a, b in zip(acc, rows[index])]
                    inp.extend(max(0, min(127, v)) for v in acc)
                for i, (b, w) in enumerate(layers):
                    sums = [v + sum(a * x for a, x in zip(row, inp)) for v, row in zip(b, w)]
                    if i < 2:
                        inp = [max(0, min(127, v >> 6)) for v in sums]
                return max(-20000, min(20000, math.trunc(sums[0] / 32)))

            commands = "".join(cmd + "\neval\n" for _, cmd in boards)
            commands += "go depth 4\nstop\neval\nquit\n"
            env = dict(os.environ, SEGER_HALFKP=str(path))
            env.pop("SEGER_NNUE", None)
            env.pop("SEGER_CLASSICAL", None)
            proc = subprocess.run([str(ENGINE)], input=commands, text=True, capture_output=True,
                                  env=env, timeout=30, check=True)
            actual = [int(s.split(":")[1]) for s in proc.stdout.splitlines()
                      if s.startswith("static eval:")]
            expected = [reference(board) for board, _ in boards]
            self.assertEqual(actual, expected + [expected[-1]])
            env["SEGER_DISABLE_AVX2"] = "1"
            scalar = subprocess.run([str(ENGINE)], input=commands, text=True, capture_output=True,
                                    env=env, timeout=30, check=True)
            self.assertEqual(proc.stdout.split("static eval:")[-1].splitlines()[0],
                             scalar.stdout.split("static eval:")[-1].splitlines()[0])
            scalar_values = [int(s.split(":")[1]) for s in scalar.stdout.splitlines()
                             if s.startswith("static eval:")]
            self.assertEqual(scalar_values, actual)

            def search(refresh):
                search_env = env.copy()
                search_env.pop("SEGER_DISABLE_AVX2", None)
                if refresh:
                    search_env["SEGER_HALFKP_REFRESH"] = "1"
                else:
                    search_env.pop("SEGER_HALFKP_REFRESH", None)
                with subprocess.Popen([str(ENGINE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      text=True, env=search_env) as child:
                    child.stdin.write("position startpos moves e2e4 e7e5 g1f3\ngo depth 4\n")
                    child.stdin.flush()
                    lines = []
                    for line in child.stdout:
                        if line.startswith("info depth "):
                            # Timing and node counts are independent of score correctness.
                            lines.append(line.split(" nps ")[0].split(" time ")[0])
                        if line.startswith("bestmove "):
                            lines.append(line.strip())
                            break
                    child.stdin.write("quit\n")
                    child.stdin.flush()
                    child.wait(timeout=10)
                return lines

            self.assertEqual(search(False), search(True))


if __name__ == "__main__":
    unittest.main()
