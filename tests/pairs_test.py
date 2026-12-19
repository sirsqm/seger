import os
from pathlib import Path
import random
import struct
import subprocess
import unittest

import chess

ROOT = Path(__file__).resolve().parents[1]
ENGINE = Path(os.environ.get("SEGER_TEST_ENGINE", ROOT / "build" / ("seger.exe" if os.name == "nt" else "seger")))
DATA = (ROOT / "networks/pawn-pairs.bin").read_bytes()


def expected(board):
    assert DATA[:8] == b"SEGERPP2"
    bias = struct.unpack_from("<8h", DATA, 8)
    weights = struct.unpack_from("<32768h", DATA, 24)
    output = struct.unpack_from("<8h", DATA, 24 + 65536)
    score = 0
    for color in (chess.WHITE, chess.BLACK):
        squares = sorted(s ^ (0 if color else 56) for s in board.pieces(chess.PAWN, color))
        hidden = list(bias)
        for i, a in enumerate(squares):
            for b in squares[i + 1:]:
                index = (a * 64 + b) * 8
                for k in range(8):
                    hidden[k] += weights[index + k]
        value = sum(max(0, min(256, h)) * w for h, w in zip(hidden, output))
        score += (1 if color else -1) * int(value / 65536)
    return score if board.turn else -score


class PawnPairsTest(unittest.TestCase):
    def test_head_matches_reference(self):
        env = dict(os.environ)
        for key in ("SEGER_CLASSICAL", "SEGER_NNUE", "SEGER_HALFKP", "SEGER_PAIRS", "SEGER_NO_PAIRS", "SEGER_ENABLE_PAIRS"):
            env.pop(key, None)
        engines = [subprocess.Popen([str(ENGINE)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    text=True, bufsize=1, env=dict(env, **extra))
                   for extra in ({"SEGER_ENABLE_PAIRS": "1"}, {"SEGER_NO_PAIRS": "1"})]
        try:
            rng = random.Random(12)
            board = chess.Board()
            for _ in range(90):
                values = []
                for proc in engines:
                    proc.stdin.write("position fen " + board.fen() + "\neval\n")
                    proc.stdin.flush()
                    values.append(int(proc.stdout.readline().split()[-1]))
                self.assertEqual(values[0] - values[1], expected(board), board.fen())
                moves = list(board.legal_moves)
                if not moves:
                    break
                board.push(rng.choice(moves))
        finally:
            for proc in engines:
                proc.stdin.close()
                proc.wait(timeout=10)
                proc.stdout.close()


if __name__ == "__main__":
    unittest.main()
