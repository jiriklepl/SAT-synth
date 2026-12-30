#!/usr/bin/env python3
"""Look for a program of each length in a range by exhaustive search; all lengths refuted is a lower bound.

    exhaust.py DATASET.json --lengths 1-12 --threads 10 --out results/x.tsv

The counterpart of refute.py without a SAT solver, for gates only.  It writes the Examples in the form that
exhaust.cpp reads and runs it on each Length.  The search for a Length relies on the refutation of every smaller one,
so start at 1 unless they are known to be refuted.  The first Length with a Program ends the run: the Program is
checked on the Examples and printed.

Finished tasks are logged in the work directory, so that a run that was interrupted continues where it stopped.

Exit status: 20 if every Length is refuted, 10 if a Program was found, 2 if a run ended without a verdict.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

import encode
import refute


def errors(program, examples):
    """The number of Examples on which a program in the text form of sat_synth_cpp is wrong."""
    wrong = 0
    for ins, out in examples:
        values = {"1": 1, **{f"I{i}": bit for i, bit in enumerate(ins)}}
        for line in program:
            name, op, a, b = re.fullmatch(r"(T\d+): (AND|OR|XOR)\((\w+), (\w+)\)", line).groups()
            a, b = values[a], values[b]
            values[name] = a & b if op == "AND" else a | b if op == "OR" else a ^ b
        wrong += values[name] != out
    return wrong


def write_examples(path, examples):
    path.write_text("".join("".join(map(str, ins)) + f" {out}\n" for ins, out in examples))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dataset", help="JSON of sat_synth_cpp --dump-dataset")
    ap.add_argument("--fix", action="append", default=[], help="INPUT=VALUE, e.g. 6=0: restrict and drop an input")
    ap.add_argument("--lengths", required=True, type=refute.parse_lengths, help="lengths, e.g. 1-12 or 13")
    ap.add_argument("--exhaust", default=str(Path(__file__).with_name("exhaust")), help="the program of exhaust.cpp")
    ap.add_argument("--threads", type=int, default=1)
    ap.add_argument("--workdir", default="work", help="directory for the Examples and the logs of finished tasks")
    ap.add_argument("--out", required=True, help="result table (TSV), one line per length")
    args = ap.parse_args()

    examples = encode.load_examples(args.dataset, encode.parse_fix(args.fix))
    encode.check_needs_instructions(examples, lut3=False)
    workdir, out = Path(args.workdir), Path(args.out)
    workdir.mkdir(parents=True, exist_ok=True)
    out.parent.mkdir(parents=True, exist_ok=True)
    path = workdir / f"{out.stem}.examples.txt"
    write_examples(path, examples)

    with out.open("w") as table:
        table.write(f"# dataset={Path(args.dataset).name} fix={','.join(args.fix) or '-'} gates, exhaust.cpp\n")
        table.write(f"# inputs={len(examples[0][0])} examples={len(examples)}\n")
        table.write("length\tverdict\tprocessor seconds\tsets of functions kept, by number of gates\n")
        for m in args.lengths:
            command = [args.exhaust, str(path), str(m), "--threads", str(args.threads),
                       "--log", str(workdir / f"{out.stem}.{m}.log")]
            lines = subprocess.run(command, stdout=subprocess.PIPE, text=True, check=False).stdout.splitlines()
            program = [line for line in lines if re.match(r"T\d+:", line)]
            report = dict(line.split(": ", 1) for line in lines if ": " in line and line not in program)
            verdict, seconds = report.get("verdict", "none"), report.get("processor seconds", "-")
            kept = report.get("kept", "-") if verdict == "refuted" else "-"  # the first Program ends the search early
            table.write(f"{m}\t{verdict}\t{seconds}\t{kept}\n")
            table.flush()
            print(f"m={m}: {verdict}, processor seconds: {seconds}", file=sys.stderr)
            if verdict == "found":
                if errors(program, examples):
                    sys.exit(f"m={m}: the program that was found is wrong")
                print(f"# length {m}, correct on all {len(examples)} examples", *program, f"OUT0: T{m - 1}", sep="\n")
                table.write(f"# program of length {m} found\n")
                return 10
            if verdict != "refuted":
                table.write(f"# no verdict for length {m}\n")
                return 2
        lengths = f"{args.lengths[0]}..{args.lengths[-1]}"
        table.write(f"# no program of any length in {lengths}\n")
        print(f"no program of any length in {lengths}", file=sys.stderr)
    return 20


if __name__ == "__main__":
    sys.exit(main())
