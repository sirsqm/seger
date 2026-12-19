"""Check incremental NNUE evaluation against a full Python recomputation."""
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
H = 64


class NnueTest(unittest.TestCase):
    def test_incremental_matches_recompute(self):
        rng = random.Random(12)
        bias = [rng.randint(0, 100) for _ in range(H)]
        weights = [[rng.randint(-8, 8) for _ in range(H)] for _ in range(768)]
        output = [[rng.randint(-30, 30) for _ in range(H)] for _ in range(2)]
        ob = 1234
        with tempfile.TemporaryDirectory() as tmp:
            net = Path(tmp) / "test.nnue"
            with net.open("wb") as f:
                f.write(b"SEGERN01")
                for row in [bias, *weights, *output]:
                    f.write(struct.pack("<64h", *row))
                f.write(struct.pack("<i", ob))
            boards = []
            board = chess.Board()
            moves = []
            for _ in range(60):
                if board.is_game_over():
                    break
                board.push(rng.choice(list(board.legal_moves)))
                moves.append(board.peek().uci())
                boards.append((board.copy(), "position startpos moves " + " ".join(moves)))
            # Exercise special moves and search make/unmake as well.
            for fen, move in [
                ("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", "e1g1"),
                ("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 1", "e5d6"),
                ("4k3/P7/8/8/8/8/8/4K3 w - - 0 1", "a7a8q"),
            ]:
                board = chess.Board(fen)
                board.push_uci(move)
                boards.append((board, "position fen " + fen + " moves " + move))
            commands = "".join(command + "\neval\n" for _, command in boards)
            commands += "go depth 4\nstop\neval\nquit\n"
            env = dict(os.environ, SEGER_NNUE=str(net))
            env.pop("SEGER_HALFKP", None)
            env.pop("SEGER_CLASSICAL", None)
            result = subprocess.run([str(ENGINE)], input=commands, text=True, capture_output=True,
                                    env=env, timeout=30, check=True)
            actual = [int(line.split(":")[1]) for line in result.stdout.splitlines()
                      if line.startswith("static eval:")]
            expected = []
            for board, _ in boards:
                total = ob
                for index, perspective in enumerate((board.turn, not board.turn)):
                    acc = bias.copy()
                    for square, piece in board.piece_map().items():
                        feature = ((piece.color != perspective) * 6 + piece.piece_type - 1) * 64
                        feature += square ^ (56 if perspective == chess.BLACK else 0)
                        acc = [a + b for a, b in zip(acc, weights[feature])]
                    total += sum(max(0, min(256, a)) * b for a, b in zip(acc, output[index]))
                expected.append(math.trunc(total * 400 / 65536))
            self.assertEqual(actual, expected + [expected[-1]])

    def test_invalid_network_fails(self):
        with tempfile.NamedTemporaryFile() as f:
            env = dict(os.environ, SEGER_NNUE=f.name)
            env.pop("SEGER_HALFKP", None)
            env.pop("SEGER_CLASSICAL", None)
            result = subprocess.run([str(ENGINE)], input="quit\n", text=True,
                                    capture_output=True, env=env, timeout=5)
            self.assertNotEqual(result.returncode, 0)


if __name__ == "__main__":
    unittest.main()
