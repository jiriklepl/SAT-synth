#!/usr/bin/env python3
"""Cross-check exhaust.cpp, which has to miss no program.

    validate_exhaust.py [--exhaust ./exhaust] [--solver ./z3sat] [--jobs N]

(1) On random partial functions of three and four inputs, many of them with symmetries, it finds at every length up to
    the minimum exactly the sets of gate functions that an enumeration without any pruning finds.  When it uses the
    symmetries, it finds at least one set of every orbit; this is also checked for [sum = 3] and gol2.
(2) On random partial functions of four to six inputs it finds the same minimum length as encode.py with a SAT solver.
(3) Known programs of 14 gates for gol: a full adder of 5 gates, an OR and a minimal program for gol2.  With every
    pruning rule in force for that length, the search has to find each of them among its own gate functions.
"""

from __future__ import annotations

import argparse
import itertools
import random
import re
import shlex
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import decode
import encode
import exhaust

NAMES = ("AND", "OR", "XOR")


def apply(op, a, b):
    return a & b if op == 0 else a | b if op == 1 else a ^ b


def run(binary, path, length, *options):
    """The verdict and the number of programs."""
    result = subprocess.run([binary, str(path), str(length), *options], capture_output=True, text=True, check=False)
    assert result.returncode in (10, 20), result.stdout + result.stderr
    report = dict(line.split(": ", 1) for line in result.stdout.splitlines() if ": " in line)
    return report["verdict"], int(report["programs"]), result.stdout


def columns(rows):
    return [sum(row[i] << t for t, row in enumerate(rows)) for i in range(len(rows[0]))]


def naive(rows, target, limit):
    """All sets of gate functions, level by level: (the least size of one with the target, those of this size)."""
    inputs, full = columns(rows), (1 << len(rows)) - 1
    known, level = {0, full, *inputs}, {frozenset()}
    for size in range(1, limit + 1):
        level = {chosen | {w} for chosen in level for a, b in itertools.combinations([full, *inputs, *chosen], 2)
                 for w in (a & b, a | b, a ^ b) if w not in known and w not in chosen}
        solutions = {chosen for chosen in level if target in chosen}
        if solutions:
            return size, solutions
    return None, set()


def function_sets(text, rows):
    """The sets of gate functions of the programs that exhaust printed, one per program."""
    result = []
    for program in text.split("OUT0")[:-1]:
        values = {"1": (1 << len(rows)) - 1, **{f"I{i}": column for i, column in enumerate(columns(rows))}}
        gates = re.findall(r"(T\d+): (\w+)\((\w+), (\w+)\)", program)
        for name, op, a, b in gates:
            values[name] = apply(NAMES.index(op), values[a], values[b])
        result.append(frozenset(values[name] for name, *_ in gates))
    return result


def orbits(sets, examples):
    """The sets and their images under every permutation of the inputs that keeps the examples."""
    index = {row: t for t, (row, _) in enumerate(examples)}
    images = set()
    for order in itertools.permutations(range(len(examples[0][0]))):
        moved = [index.get(tuple(row[i] for i in order)) for row, _ in examples]
        if any(t is None or examples[t][1] != out for t, (_, out) in zip(moved, examples)):
            continue
        for chosen in sets:
            images.add(frozenset(sum((w >> s & 1) << t for t, s in enumerate(moved)) for w in chosen))
    return images


def random_function(rng, inputs, gates, swaps=()):
    """A random partial function that a program of at most `gates` gates computes, as Examples in encode.py's form.
    With `swaps`, pairs of inputs, the function does not change when the inputs of a pair are swapped."""
    while True:
        density = rng.choice((1.0, 0.8, 0.6))
        orbit = {}  # a representative of each row
        for row in itertools.product((0, 1), repeat=inputs):
            first = list(row)
            for a, b in swaps:
                first[a], first[b] = sorted((first[a], first[b]))
            orbit[row] = tuple(first)
        cared = {row for row in sorted(set(orbit.values())) if rng.random() < density}
        rows = [row for row in orbit if orbit[row] in cared]
        if len(rows) < 5:
            continue
        values, full = columns(rows), (1 << len(rows)) - 1
        for _ in range(gates):
            a, b = rng.sample(values[-(inputs + 2):], 2)
            values.append(rng.choice((a & b, a | b, a ^ b, a ^ full)))
        value = {row: values[-1] >> t & 1 for t, row in enumerate(rows)}
        examples = [(row, value[orbit[row]]) for row in rows]
        target = sum(out << t for t, (_, out) in enumerate(examples))
        if target not in (0, full, *values[:inputs]):
            return examples


def check_orbits(args, path, examples, length):
    """The sets found without symmetries, which have to be those found with symmetries and their images."""
    rows = [row for row, _ in examples]
    _, _, text = run(args.exhaust, path, length, "--no-symmetry", "--all")
    every = function_sets(text, rows)
    _, _, text = run(args.exhaust, path, length, "--all")
    some = function_sets(text, rows)
    assert len(set(every)) == len(every), f"length {length}: a set was found twice\n{path.read_text()}"
    assert orbits(some, examples) == set(every), f"length {length}: an orbit was missed\n{path.read_text()}"
    return set(every), len(some)


def check_sets(args, seed, inputs, limit, trials, swaps):
    rng = random.Random(seed)
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "f.txt"
        for _ in range(trials):
            examples = random_function(rng, inputs, limit, swaps)
            exhaust.write_examples(path, examples)
            target = sum(out << t for t, (_, out) in enumerate(examples))
            minimum, solutions = naive([row for row, _ in examples], target, limit)
            for length in range(1, (minimum or limit) + 1):
                found, _ = check_orbits(args, path, examples, length)
                expected = solutions if length == minimum else set()
                assert found == expected, f"length {length}: {len(found)} sets, not {len(expected)}\n{path.read_text()}"
    return trials


def check_large_orbits(args):
    sum3 = [(row[:6], out) for row, out in gol_examples() if row[6] == 0]
    parts = []
    with tempfile.TemporaryDirectory() as tmp:
        for name, examples, length in (("[sum = 3]", sum3, 9), ("gol2", gol2_examples(), 8)):
            path = Path(tmp) / "f.txt"
            exhaust.write_examples(path, examples)
            every, some = check_orbits(args, path, examples, length)
            parts.append(f"{name}: {len(every)} sets of {length} gates, {some} of them found with symmetries")
    return "; ".join(parts)


def check_minima(args, seed, inputs, limit, trials):
    rng = random.Random(seed)
    solver = shlex.split(args.solver)
    with tempfile.TemporaryDirectory() as tmp:
        path, cnf = Path(tmp) / "f.txt", Path(tmp) / "f.cnf"
        for _ in range(trials):
            examples = random_function(rng, inputs, limit)
            exhaust.write_examples(path, examples)
            for length in range(1, limit + 1):
                encode.write_cnf(cnf, sorted(examples), length, set(encode.DEFAULT_SYM), False)
                result = subprocess.run([*solver, str(cnf)], capture_output=True, text=True, check=False)
                assert result.returncode in (10, 20), result.stdout + result.stderr
                verdict, _, _ = run(args.exhaust, path, length)
                assert (verdict == "found") == (result.returncode == 10), f"length {length}\n{path.read_text()}"
                if verdict == "found":
                    assert decode.decode(cnf, result.stdout)[2] == 0
                    break
    return trials


def full_adders():
    """Every set of five gate functions of three inputs that contains their sum and carry: {functions: gates}."""
    rows = list(itertools.product((0, 1), repeat=3))
    parity = sum((sum(row) & 1) << t for t, row in enumerate(rows))
    carry = sum((sum(row) >= 2) << t for t, row in enumerate(rows))
    adders = {}

    def grow(values, gates):
        missing = (parity not in values) + (carry not in values)
        if len(gates) + missing > 5:
            return
        if len(gates) == 5:
            adders.setdefault(frozenset(values[4:]), (values, gates))
            return
        for a, b in itertools.combinations(range(len(values)), 2):
            for op in (0, 1, 2) if a else (2,):
                w = apply(op, values[a], values[b])
                if w not in values and w not in (0, 255):
                    grow([*values, w], [*gates, (op, a, b)])

    grow([255, *columns(rows)], [])
    return [(values.index(parity), values.index(carry), gates) for values, gates in adders.values()]


def known_programs(args, tmp, count):
    """Programs of 14 gates for gol from its two halves, each checked against the rule."""
    exhaust.write_examples(tmp / "gol2.txt", gol2_examples())
    _, total, text = run(args.exhaust, tmp / "gol2.txt", 8, "--no-symmetry", "--all")
    halves = [re.findall(r"T(\d+): (\w+)\((\w+), (\w+)\)", part) for part in text.split("OUT0: T7\n")[:-1]]
    assert len(halves) == total
    adders = full_adders()
    pairs = list(itertools.product(adders, halves))
    programs = []
    for (parity, carry, gates), half in random.Random(5).sample(pairs, min(count, len(pairs))):
        low = ["1", "I0", "I2", "I4", *(f"T{i}" for i in range(5))]  # the low bits of left, center and right
        program = [f"T{i}: {NAMES[op]}({low[a]}, {low[b]})" for i, (op, a, b) in enumerate(gates)]
        program.append(f"T5: OR(I6, {low[parity]})")
        name = {"1": "1", "I0": "I1", "I1": "I3", "I2": "I5", "I3": low[carry], "I4": "T5"}  # the inputs of gol2
        name.update({f"T{i}": f"T{i + 6}" for i in range(8)})
        program += [f"T{int(i) + 6}: {op}({name[a]}, {name[b]})" for i, op, a, b in half]
        programs.append(program)
    return programs, len(adders), total


def gol2_examples():
    return [(row, int(sum(row[:4]) == 1 and row[4] == 1)) for row in itertools.product((0, 1), repeat=5)]


def gol_examples():
    bits = lambda value: (value & 1, value >> 1)  # noqa: E731
    examples = []
    for left, center, right, alive in itertools.product(range(4), range(3), range(4), (0, 1)):
        total = left + center + right
        row = (*bits(left), *bits(center), *bits(right), alive)
        examples.append((row, int(total == 3 or (total == 2 and alive == 1))))
    return examples


def check_known_programs(args, count):
    examples = gol_examples()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        programs, adders, halves = known_programs(args, tmp, count)
        assert not any(exhaust.errors(program, examples) for program in programs[:200])
        (tmp / "programs.txt").write_text("".join("\n".join([*program, "OUT0: T13"]) + "\n" for program in programs))
        exhaust.write_examples(tmp / "gol.txt", examples)
        result = subprocess.run([args.exhaust, str(tmp / "gol.txt"), "14", "--replay", str(tmp / "programs.txt")],
                                capture_output=True, text=True, check=False)
        assert result.returncode == 0, result.stdout + result.stderr
    return (f"{len(programs)} programs of 14 gates for gol ({adders} full adders, {halves} programs for gol2), "
            "none missed")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--exhaust", default=str(Path(__file__).with_name("exhaust")))
    ap.add_argument("--solver", default=str(Path(__file__).with_name("z3sat")), help="as for refute.py")
    ap.add_argument("--jobs", type=int, default=4)
    args = ap.parse_args()

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        swap, two = ((0, 1),), ((0, 1), (2, 3))
        jobs = [(3, 4, 60, ()), (3, 4, 60, swap), (3, 5, 12, swap),
                (4, 3, 30, ()), (4, 3, 40, swap), (4, 3, 40, two), (4, 4, 2, two)]
        sets = [pool.submit(check_sets, args, seed, *job) for seed, job in enumerate(jobs)]
        large = pool.submit(check_large_orbits, args)
        minima = [pool.submit(check_minima, args, seed, inputs, limit, trials)
                  for seed, (inputs, limit, trials) in enumerate([(4, 7, 30), (5, 7, 25), (6, 6, 25), (6, 7, 10)], 10)]
        known = pool.submit(check_known_programs, args, 4000)
        print(f"(1) {sum(job.result() for job in sets)} random functions: the same sets at every length", flush=True)
        print(f"    {large.result()}", flush=True)
        count = sum(job.result() for job in minima)
        print(f"(2) {count} random functions: the same minimum as with the SAT solver", flush=True)
        print(f"(3) {known.result()}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
