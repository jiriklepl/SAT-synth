#!/usr/bin/env python3
"""Look for a program of each length in a range, with a SAT solver; all lengths UNSAT is a lower bound.

    refute.py DATASET.json --lengths 1-5 --lut3 --cube-from 5 --solver ./z3sat --jobs 11 --out results/x.tsv

For each Length m the CNF of encode.py is solved, either whole or (from --cube-from on) as the cubes of
cubes.py, in parallel.  The first Length with a model ends the run: its Program is decoded, checked on the
Examples and printed.  If every Length is unsatisfiable, no Program of at most the largest Length exists.

The solver is any command that takes a DIMACS file as its last argument and follows the SAT competition
conventions (exit status 10 / 20, or an `s SATISFIABLE` / `s UNSATISFIABLE` line, and the model in `v` lines).

Exit status: 20 if every Length is refuted, 10 if a Program was found, 2 if a run ended without a verdict.
"""

from __future__ import annotations

import argparse
import shlex
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from itertools import repeat
from pathlib import Path

import cubes
import decode
import encode


def parse_lengths(text):
    low, _, high = text.partition("-")
    return range(int(low), int(high or low) + 1)


def solve(command, cnf, timeout, found):
    """Run the solver on one CNF; returns (verdict, wall seconds, path of the captured output).

    `found` is set once a run of this length has a model; runs that have not started by then are skipped."""
    out = Path(f"{cnf}.out")
    if found.is_set():
        return "SKIPPED", 0.0, out
    start = time.monotonic()
    with out.open("w") as stream:
        try:
            code = subprocess.run([*command, str(cnf)], stdout=stream, stderr=subprocess.STDOUT, timeout=timeout,
                                  check=False).returncode
        except subprocess.TimeoutExpired:
            code = None
    seconds = time.monotonic() - start
    lines = out.read_text().splitlines()
    if code == 20 or "s UNSATISFIABLE" in lines:
        verdict = "UNSAT"
    elif code == 10 or "s SATISFIABLE" in lines:
        verdict = "SAT"
        found.set()
    else:
        verdict = "TIMEOUT" if code is None else "UNKNOWN"
    return verdict, seconds, out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    encode.add_dataset_arguments(ap)
    ap.add_argument("--lengths", required=True, type=parse_lengths, help="lengths, e.g. 1-5 or 8")
    ap.add_argument("--cube-from", type=int, default=None, help="split lengths from this one on into cubes")
    ap.add_argument("--cube-instructions", default="0", help="instructions to split on, comma separated (default: 0)")
    ap.add_argument("--solver", required=True, help="solver command; the CNF path is appended")
    ap.add_argument("--jobs", type=int, default=1, help="solver processes to run at once")
    ap.add_argument("--timeout", type=float, default=None, help="seconds per solver run")
    ap.add_argument("--workdir", default="work", help="directory for the CNFs and solver outputs")
    ap.add_argument("--out", required=True, help="result table (TSV), one line per solver run")
    args = ap.parse_args()

    examples = encode.examples_from_arguments(args)
    sym = encode.parse_sym(args.sym)
    command = shlex.split(args.solver)
    split_instructions = [int(arg) for arg in args.cube_instructions.split(",")]
    workdir = Path(args.workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)

    status = 20
    with Path(args.out).open("w") as table:
        table.write(f"# dataset={Path(args.dataset).name} fix={','.join(args.fix) or '-'} lut3={args.lut3} "
                    f"cube_from={args.cube_from} cube_instructions={args.cube_instructions} "
                    f"solver={Path(command[0]).name}\n")
        table.write(f"# inputs={len(examples[0][0])} examples={len(examples)} sym={','.join(sorted(sym))}\n")
        table.write("length\tcube\tverdict\tseconds\tlabel\n")
        for m in args.lengths:
            cnf = workdir / f"m{m}.cnf"
            nvars, nclauses = encode.write_cnf(cnf, examples, m, sym, args.lut3, comment=f"dataset={args.dataset}")
            if args.cube_from is not None and m >= args.cube_from:
                tasks = cubes.split(cnf, workdir / f"m{m}.cubes", split_instructions)
            else:
                tasks = [(cnf, "")]
            found = threading.Event()
            with ThreadPoolExecutor(max_workers=args.jobs) as pool:
                results = list(pool.map(solve, repeat(command), [path for path, _ in tasks], repeat(args.timeout),
                                        repeat(found)))
            for index, ((_, label), (verdict, seconds, _)) in enumerate(zip(tasks, results, strict=True)):
                cube = index if len(tasks) > 1 or label else "-"
                table.write(f"{m}\t{cube}\t{verdict}\t{seconds:.2f}\t{label}\n")
            table.flush()

            verdicts = [verdict for verdict, _, _ in results]
            total = sum(seconds for _, seconds, _ in results)
            summary = ", ".join(f"{verdicts.count(v)} {v}" for v in sorted(set(verdicts)))
            print(f"m={m}: vars={nvars} clauses={nclauses} runs={len(tasks)} [{summary}] "
                  f"solver seconds: sum {total:.1f}, max {max(s for _, s, _ in results):.1f}", file=sys.stderr)

            if "SAT" in verdicts:
                task, result = next((t, r) for t, r in zip(tasks, results, strict=True) if r[0] == "SAT")
                # A cube keeps the variables of the CNF it was cut from, so the map of that CNF decodes it.
                lines, example_count, bad = decode.decode(cnf, result[2].read_text())
                if bad:
                    sys.exit(f"m={m}: the model of {task[0]} decodes to a program that is wrong on {bad} examples")
                print(f"# length {m}, correct on all {example_count} examples")
                print("\n".join(lines))
                table.write(f"# program of length {m} found\n")
                return 10
            if set(verdicts) != {"UNSAT"}:
                table.write(f"# no verdict for length {m}\n")
                status = 2
        if status == 20:
            lengths = f"{args.lengths[0]}..{args.lengths[-1]}"
            table.write(f"# every length in {lengths} is unsatisfiable\n")
            print(f"no program of any length in {lengths}", file=sys.stderr)
    return status


if __name__ == "__main__":
    sys.exit(main())
