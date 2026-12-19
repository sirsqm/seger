#!/usr/bin/env python3
"""Play two Seger builds against each other and report the result.

Intended for measuring a change: point --a at the old binary and --b at the new
one (or the same binary twice), and read off the score and a rough Elo delta.

    make
    cp build/seger build/seger_old          # keep a reference first
    # ... change the engine, make ...
    python3 tools/selfplay.py --games 20 --depth 6

Requires python-chess. Use --depth for reproducible, hardware-independent play,
or --movetime for a time control. Use --parallel N to run N games at once across
cores, which roughly divides wall-clock time by N.

This is a small harness, not an SPRT replacement: a dozen games only resolves
large differences. Treat a +20 game scoreline as noise and run more games.
"""

import argparse
import itertools
import json
import math
from pathlib import Path
import statistics
import multiprocessing
import sys
import time

import chess
import chess.engine

# A handful of short openings so the two builds do not replay one game forever.
OPENINGS = [
    [],
    ["e2e4", "e7e5"],
    ["e2e4", "c7c5"],
    ["e2e4", "e7e6"],
    ["d2d4", "d7d5"],
    ["d2d4", "g8f6"],
    ["g1f3", "d7d5"],
    ["c2c4", "e7e5"],
]


def elo_diff(score: float, games: int) -> float:
    """Rough Elo difference from a score fraction, clipped away from 0/1."""
    if games == 0:
        return 0.0
    p = min(max(score, 0.5 / games), 1.0 - 0.5 / games)
    return -400.0 * math.log10(1.0 / p - 1.0)


def error_margin(score: float, games: int) -> float:
    """95% confidence half-width on the score fraction."""
    if games == 0:
        return 0.0
    se = math.sqrt(score * (1.0 - score) / games)
    return 1.96 * se


def play_game(engine_a, engine_b, opening, limit, a_is_white, max_plies):
    board = chess.Board()
    for uci in opening:
        board.push_uci(uci)

    while not board.is_game_over(claim_draw=True) and board.ply() < max_plies:
        engine = engine_a if (board.turn == chess.WHITE) == a_is_white else engine_b
        result = engine.play(board, limit)
        if result.move is None:
            break
        board.push(result.move)

    if board.is_checkmate():
        winner_white = not board.turn  # side to move is mated
        a_won = winner_white == a_is_white
        return 1.0 if a_won else 0.0
    return 0.5  # draw, stalemate, or adjudicated by the ply cap


def configure_feature(engine, name, value):
    if value is not None:
        if name not in engine.options:
            raise ValueError(f"engine does not support {name}")
        engine.configure({name: value == "true"})


def _play_one(job):
    """Worker for a parallel match: play a single game in its own process.

    Each worker starts its own pair of engine processes, so the games are fully
    independent and can run across cores.
    """
    index, a_path, b_path, opening, depth, movetime, hash_mb, a_is_white, max_plies, tuning_a, tuning_b, pairs_a, pairs_b = job
    limit = (chess.engine.Limit(time=movetime) if movetime > 0
             else chess.engine.Limit(depth=depth))
    engine_a = chess.engine.SimpleEngine.popen_uci([a_path])
    engine_b = chess.engine.SimpleEngine.popen_uci([b_path])
    try:
        for e in (engine_a, engine_b):
            try:
                e.configure({"Hash": hash_mb})
            except chess.engine.EngineError:
                pass
        configure_feature(engine_a, "SearchTuning", tuning_a)
        configure_feature(engine_b, "SearchTuning", tuning_b)
        configure_feature(engine_a, "PawnPairs", pairs_a)
        configure_feature(engine_b, "PawnPairs", pairs_b)
        result = play_game(engine_a, engine_b, opening, limit, a_is_white, max_plies)
    finally:
        engine_a.quit()
        engine_b.quit()
    return index, result


def _ordered_jobs(args, openings):
    """Yield (index, job) pairs, skipping games once the global budget is spent.

    Iterating lazily means a stopped match still produces a valid partial score
    over the games that did finish, instead of being killed mid-run.
    """
    for i in range(args.games):
        if args.max_seconds > 0 and time.monotonic() - args._start >= args.max_seconds:
            print(f"stopping after {i} games: --max-seconds "
                  f"{args.max_seconds:.0f} reached", flush=True)
            break
        yield (i, (i, args.a, args.b, openings[i // 2], args.depth, args.movetime,
                   args.hash, i % 2 == 0, args.max_plies, args.a_tuning, args.b_tuning,
                   args.a_pairs, args.b_pairs))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--a", default="build/seger", help="engine A path")
    ap.add_argument("--b", default="build/seger", help="engine B path")
    ap.add_argument("--games", type=int, default=20, help="number of games")
    ap.add_argument("--depth", type=int, default=6, help="fixed search depth")
    ap.add_argument("--movetime", type=float, default=0.0,
                    help="seconds per move (overrides --depth)")
    ap.add_argument("--hash", type=int, default=32, help="TT size in MB per engine")
    ap.add_argument("--max-plies", type=int, default=400)
    ap.add_argument("--openings", type=Path, help="file of space-separated UCI opening moves")
    ap.add_argument("--opening-offset", type=int, default=0,
                    help="rotate the opening list by this many entries")
    ap.add_argument("--parallel", type=int, default=1,
                    help="games to run at once (default 1; use your core count)")
    ap.add_argument("--max-seconds", type=float, default=0.0,
                    help="stop after this many wall-clock seconds (0 = no limit). "
                         "The partial score over finished games is still reported, "
                         "so an automation never hangs on a long match.")
    ap.add_argument("--a-tuning", choices=("true", "false"), help="set candidate SearchTuning")
    ap.add_argument("--b-tuning", choices=("true", "false"), help="set reference SearchTuning")
    ap.add_argument("--a-pairs", choices=("true", "false"), help="set candidate PawnPairs")
    ap.add_argument("--b-pairs", choices=("true", "false"), help="set reference PawnPairs")
    ap.add_argument("--json", type=Path, help="write completed game scores and pair statistics")
    args = ap.parse_args()
    args._start = time.monotonic()

    if args.movetime > 0:
        limit = chess.engine.Limit(time=args.movetime)
    else:
        limit = chess.engine.Limit(depth=args.depth)

    suite = OPENINGS
    if args.openings:
        suite = [line.split() for line in args.openings.read_text(encoding="utf-8-sig").splitlines()
                 if line.strip() and not line.lstrip().startswith("#")]
        if not suite:
            ap.error("opening file is empty")
        for opening in suite:
            board = chess.Board()
            try:
                for move in opening:
                    board.push_uci(move)
            except ValueError as exc:
                ap.error(f"invalid opening: {exc}")
    openings = list(itertools.islice(
        itertools.cycle(suite), args.opening_offset, args.opening_offset + (args.games + 1) // 2))

    score = 0.0
    wins = losses = draws = 0

    results = {}
    if args.parallel > 1 or args.max_seconds > 0:
        # Pair each opening with both colours: game 2k has A on white, game 2k+1
        # has A on black for the same opening. Decoupling colour from the opening
        # removes the side-A bias a plain i%2 / i%8 scheme produces.
        jobs = [job for _, job in _ordered_jobs(args, openings)]
        with multiprocessing.Pool(processes=max(1, args.parallel)) as pool:
            pending = pool.imap_unordered(_play_one, jobs)
            while len(results) < len(jobs):
                remaining = (args.max_seconds - (time.monotonic() - args._start)
                             if args.max_seconds > 0 else None)
                if remaining is not None and remaining <= 0:
                    print("stopping: --max-seconds reached", flush=True)
                    break
                try:
                    index, result = pending.next(timeout=remaining)
                except multiprocessing.TimeoutError:
                    print("stopping: --max-seconds reached", flush=True)
                    break
                results[index] = result
                score += result
                if result == 1.0:
                    wins += 1
                elif result == 0.0:
                    losses += 1
                else:
                    draws += 1
                print(f"game {len(results)}/{args.games} done "
                      f"| score {score:.1f}", flush=True)
                # Leave the pool (terminating in-flight workers) once the budget
                # is spent, so a scheduled match can never overrun its slot.
                if args.max_seconds > 0 and \
                        time.monotonic() - args._start >= args.max_seconds:
                    print(f"stopping after {len(results)} games: --max-seconds "
                          f"{args.max_seconds:.0f} reached", flush=True)
                    break
        games_played = len(results)
    else:
        engine_a = chess.engine.SimpleEngine.popen_uci([args.a])
        engine_b = chess.engine.SimpleEngine.popen_uci([args.b])
        for e in (engine_a, engine_b):
            try:
                e.configure({"Hash": args.hash})
            except chess.engine.EngineError:
                pass
        configure_feature(engine_a, "SearchTuning", args.a_tuning)
        configure_feature(engine_b, "SearchTuning", args.b_tuning)
        configure_feature(engine_a, "PawnPairs", args.a_pairs)
        configure_feature(engine_b, "PawnPairs", args.b_pairs)
        games_played = 0
        try:
            for i, _job in _ordered_jobs(args, openings):
                opening = openings[i // 2]
                a_is_white = (i % 2 == 0)
                result = play_game(engine_a, engine_b, opening, limit, a_is_white,
                                   args.max_plies)
                results[i] = result
                score += result
                games_played += 1
                if result == 1.0:
                    wins += 1
                elif result == 0.0:
                    losses += 1
                else:
                    draws += 1
                color = "white" if a_is_white else "black"
                print(f"game {i + 1}/{args.games}: A ({color}) "
                      f"{'win' if result == 1 else 'loss' if result == 0 else 'draw'} "
                      f"| score {score:.1f}", flush=True)
        finally:
            engine_a.quit()
            engine_b.quit()

    frac = score / games_played if games_played else 0.0
    print()
    print(f"games {games_played}  A wins {wins}  draws {draws}  B wins {losses}")
    print(f"A score {score:.1f}/{games_played} = {frac:.3f}")
    margin = error_margin(frac, games_played)
    ci_elo = 0.0
    if 0.0 < frac < 1.0:
        # d(Elo)/d(score) = 400 / (ln10 * score * (1 - score)).
        ci_elo = 400.0 * margin / (math.log(10.0) * frac * (1.0 - frac))
    print(f"A - B Elo ~ {elo_diff(frac, games_played):+.1f} "
          f"(+/- {ci_elo:.0f} at 95%, rough)")
    pairs = [(results[i] + results[i + 1]) / 2
             for i in range(0, args.games - 1, 2)
             if i in results and i + 1 in results]
    if len(pairs) >= 2:
        paired_margin = 1.96 * statistics.stdev(pairs) / math.sqrt(len(pairs))
        print(f"Paired openings: {len(pairs)}  score {statistics.mean(pairs):.3f} "
              f"(+/- {paired_margin:.3f} at 95%, normal approximation)")
    if args.json:
        args.json.write_text(json.dumps({
            "games": games_played, "wins": wins, "draws": draws, "losses": losses,
            "score": frac, "elo": elo_diff(frac, games_played),
            "pairs": pairs, "results": results
        }, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
