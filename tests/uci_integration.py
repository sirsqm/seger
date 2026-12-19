import unittest
from pathlib import Path
import queue
import subprocess
import threading
import time

ENGINE = Path(__file__).resolve().parents[1] / "build" / "seger"
if not ENGINE.exists():
    ENGINE = ENGINE.with_suffix(".exe")


class UciIntegration(unittest.TestCase):
    def setUp(self):
        self.proc = subprocess.Popen([str(ENGINE)], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self.read_lines, daemon=True)
        self.reader.start()

    def read_lines(self):
        for line in self.proc.stdout:
            self.lines.put(line.strip())

    def send(self, command):
        self.proc.stdin.write(command + "\n")
        self.proc.stdin.flush()

    def expect(self, prefix, timeout=5):
        deadline = time.monotonic() + timeout
        while True:
            line = self.lines.get(timeout=max(0.001, deadline - time.monotonic()))
            if line.startswith(prefix):
                return line
            if time.monotonic() >= deadline:
                self.fail(f"timed out waiting for {prefix}")

    def tearDown(self):
        try:
            if self.proc.poll() is None:
                self.send("quit")
                self.proc.wait(timeout=5)
        finally:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait()
            self.reader.join(timeout=2)
            self.proc.stdin.close()
            self.proc.stdout.close()

    def test_stop_and_ready_during_finite_search(self):
        self.send("position startpos")
        self.send("go depth 60")
        self.send("isready")
        self.expect("readyok")
        self.send("stop")
        self.assertNotEqual(self.expect("bestmove ").split()[1], "0000")

    def test_immediate_stop_infinite(self):
        self.send("position startpos")
        self.send("go infinite")
        self.send("stop")
        self.assertNotEqual(self.expect("bestmove ").split()[1], "0000")

    def test_invalid_commands_preserve_position(self):
        self.send("position startpos")
        self.send("position fen 8/8/8/8/8/8/8/8 w - - 0 1")
        self.send("position startpos moves e2e5")
        self.send("setoption name Hash value 999999")
        self.send("d")
        self.expect("FEN: rnbqkbnr/")
        self.send("go nodes")
        self.assertEqual(self.expect("bestmove "), "bestmove 0000")
        self.send("go depth 999999")
        self.assertEqual(self.expect("bestmove "), "bestmove 0000")

    def test_threads_stop_and_resize(self):
        self.send("setoption name Threads value 4")
        self.send("position startpos")
        self.send("go infinite")
        self.send("isready")
        self.expect("readyok")
        self.send("stop")
        self.assertNotEqual(self.expect("bestmove ").split()[1], "0000")
        self.send("setoption name Threads value 1")
        self.send("go depth 3")
        self.assertNotEqual(self.expect("bestmove ").split()[1], "0000")

    def test_experimental_options(self):
        for enabled in ("true", "false"):
            self.send("setoption name PawnPairs value " + enabled)
            self.send("setoption name SearchTuning value " + enabled)
            self.send("position startpos")
            self.send("go depth 4")
            self.assertNotEqual(self.expect("bestmove ").split()[1], "0000")

    def test_quit_during_search(self):
        self.send("go depth 60")
        self.send("quit")
        self.assertEqual(self.proc.wait(timeout=5), 0)


if __name__ == "__main__":
    unittest.main()
