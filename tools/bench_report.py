"""Run repeated fixed-depth benchmarks and emit JSON with median timings."""
import argparse
import json
from pathlib import Path
import re
import statistics
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--engine", default="build/seger")
parser.add_argument("--depth", type=int, default=9)
parser.add_argument("--runs", type=int, default=5)
args = parser.parse_args()
if args.runs < 1 or args.depth < 1:
    parser.error("depth and runs must be positive")
engine = args.engine
if not Path(engine).exists() and Path(engine + ".exe").exists():
    engine += ".exe"
samples = []
for _ in range(args.runs):
    output = subprocess.check_output([engine, "bench", str(args.depth)], text=True, timeout=180)
    match = re.search(r"bench total (\d+) nodes\s+time (\d+) ms\s+nps (\d+)", output)
    if not match:
        raise SystemExit("Missing benchmark summary")
    nodes, ms, nps = map(int, match.groups())
    samples.append({"nodes": nodes, "milliseconds": ms, "nps": nps})
print(json.dumps({"depth": args.depth, "samples": samples,
                  "stable_nodes": len({s["nodes"] for s in samples}) == 1,
                  "median_ms": statistics.median(s["milliseconds"] for s in samples),
                  "median_nps": statistics.median(s["nps"] for s in samples)}, indent=2))
