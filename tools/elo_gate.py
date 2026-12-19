#!/usr/bin/env python3
"""Run a capped, paired match and evaluate a fixed-sample confidence interval."""
import argparse
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile


def elo(p):
    return 400 * math.log10(p / (1 - p))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--a", required=True, help="candidate engine")
    parser.add_argument("--b", required=True, help="reference engine")
    parser.add_argument("--games", type=int, default=200)
    parser.add_argument("--movetime", type=float, default=.04)
    parser.add_argument("--parallel", type=int, default=4)
    parser.add_argument("--max-seconds", type=float, default=600)
    parser.add_argument("--openings", type=Path)
    parser.add_argument("--a-tuning", choices=("true", "false"))
    parser.add_argument("--a-pairs", choices=("true", "false"))
    parser.add_argument("--min-elo", type=float, default=0)
    args = parser.parse_args()
    if args.games < 40 or args.games % 2 or args.max_seconds <= 0 or args.movetime <= 0 or args.parallel < 1:
        parser.error("use an even game count >= 40 and positive time and parallelism")
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp) / "match.json"
        cmd = [sys.executable, str(Path(__file__).with_name("selfplay.py")),
               "--a", args.a, "--b", args.b, "--games", str(args.games),
               "--movetime", str(args.movetime), "--parallel", str(args.parallel),
               "--max-seconds", str(args.max_seconds), "--json", str(report)]
        if args.openings:
            cmd += ["--openings", str(args.openings)]
        if args.a_tuning is not None:
            cmd += ["--a-tuning", args.a_tuning]
        if args.a_pairs is not None:
            cmd += ["--a-pairs", args.a_pairs]
        subprocess.run(cmd, check=True)
        data = json.loads(report.read_text(encoding="utf-8"))
    pairs = data["pairs"]
    if len(pairs) != args.games // 2 or len(pairs) < 20:
        print("INCONCLUSIVE: match did not finish all requested pairs.")
        return 2
    mean = statistics.mean(pairs)
    margin = 1.96 * statistics.stdev(pairs) / math.sqrt(len(pairs))
    lo, hi = max(0, mean - margin), min(1, mean + margin)
    threshold = 1 / (1 + 10 ** (-args.min_elo / 400))
    def display(p):
        return f"{elo(p):+.1f}" if 0 < p < 1 else ("-inf" if p == 0 else "+inf")
    print(f"Paired Elo {display(mean)} [{display(lo)}, {display(hi)}] (approximate 95%)")
    if lo > threshold:
        print("PASS")
        return 0
    if hi < threshold:
        print("FAIL")
        return 1
    print("INCONCLUSIVE")
    return 2


if __name__ == "__main__":
    sys.exit(main())
