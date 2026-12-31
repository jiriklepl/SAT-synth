#!/usr/bin/env python3
"""Cross-check the encoder on random partial functions of four inputs.

    validate.py PATH/TO/sat_synth_cpp [--lut3] [--trials N] [--solver ./z3sat]

(1) The minimum Length found with encode.py, with all its minimum-length constraints, equals the minimum Length
    found by sat_synth_cpp without any symmetry breaking.
(2) Gates only: the restriction lemma C(f) >= C(f | x0 = 0) + 1 holds whenever f depends on x0 and f | x0 = 0
    is not constantly 0.
"""

from __future__ import annotations

import argparse
import itertools
import json
import random
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

import decode
import encode

INPUTS = 4


def write_dataset(path, table):
    examples = [{"inputs": [bool(b) for b in ins], "outputs": [bool(out)]} for ins, out in table.items()]
    path.write_text(json.dumps({"num_inputs": len(next(iter(table))), "num_outputs": 1, "budget": 1,
                                "examples": examples}))


def is_trivial(table, lut3):
    """The target is a constant or an input (or, for tables, the complement of one)."""
    columns = [[1] * len(table), [0] * len(table)]
    columns += [[ins[j] for ins in table] for j in range(len(next(iter(table))))]
    if lut3:
        columns += [[1 - v for v in column] for column in columns[2:]]
    return list(table.values()) in columns


def minimum_by_encoding(table, lut3, limit, solver, workdir):
    if set(table.values()) == {0} and not lut3:
        return 1  # XOR(s, s); the encoder only has instructions over distinct sources
    if is_trivial(table, lut3):
        return 0
    examples = sorted(table.items())
    cnf = workdir / "f.cnf"
    for m in range(1, limit + 1):
        encode.write_cnf(cnf, examples, m, set(encode.DEFAULT_SYM), lut3)
        result = subprocess.run([*solver, str(cnf)], capture_output=True, text=True, check=False)
        lines = result.stdout.splitlines()
        if "s SATISFIABLE" in lines:
            _, _, bad = decode.decode(cnf, result.stdout)
            assert bad == 0, "the decoded program is wrong"
            return m
        assert "s UNSATISFIABLE" in lines, result.stdout
    return None


def minimum_by_sat_synth(binary, table, lut3, limit, workdir):
    dataset = workdir / "f.json"
    write_dataset(dataset, table)
    for m in range(limit + 1):
        command = [binary, "--dataset", str(dataset), "--budget", str(m), "--do-all", "--quiet",
                   "--force-ordered=false", "--force-useful=false"]
        result = subprocess.run(command + (["--lut3"] if lut3 else []), capture_output=True, text=True, check=False)
        if result.returncode == 0:
            return m
        assert result.returncode == 1, f"no verdict from sat_synth_cpp: {result.stderr}"
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("binary", help="path to sat_synth_cpp")
    ap.add_argument("--lut3", action="store_true")
    ap.add_argument("--trials", type=int, default=40)
    ap.add_argument("--solver", default=str(Path(__file__).with_name("z3sat")))
    args = ap.parse_args()

    solver = shlex.split(args.solver)
    rng = random.Random(11 if args.lut3 else 7)
    limit = 4 if args.lut3 else 7
    agreed = lemma_checked = 0
    with tempfile.TemporaryDirectory() as tmp:
        workdir = Path(tmp)
        for trial in range(args.trials):
            density = rng.choice((1.0, 0.8, 0.6))
            care = [ins for ins in itertools.product((0, 1), repeat=INPUTS) if rng.random() < density]
            table = {ins: rng.randint(0, 1) for ins in care}
            if len(table) < 6:
                continue
            mine = minimum_by_encoding(table, args.lut3, limit, solver, workdir)
            reference = minimum_by_sat_synth(args.binary, table, args.lut3, limit, workdir)
            line = f"trial {trial}: examples={len(table)} encode.py={mine} sat_synth_cpp={reference}"
            assert mine == reference, line
            agreed += 1
            if not args.lut3 and mine is not None:
                restricted = {ins[1:]: out for ins, out in table.items() if ins[0] == 0}
                depends = any(table.get((1 - ins[0], *ins[1:]), out) != out for ins, out in table.items())
                if depends and restricted and set(restricted.values()) != {0}:
                    below = minimum_by_encoding(restricted, False, limit, solver, workdir)
                    line += f" restricted={below}"
                    assert below is not None and mine >= below + 1, line
                    lemma_checked += 1
            print(line, flush=True)
    print(f"agreed on {agreed} functions" + ("" if args.lut3 else f"; the lemma held on {lemma_checked}"))


if __name__ == "__main__":
    sys.exit(main())
