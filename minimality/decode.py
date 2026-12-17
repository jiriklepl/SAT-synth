#!/usr/bin/env python3
"""Turn a model of an encode.py CNF into a sat_synth_cpp program and check it on the encoded Examples.

    decode.py FILE.cnf SOLVER_OUTPUT

SOLVER_OUTPUT is what a SAT solver printed (the model is read from its `v` lines) or a bare list of literals.
The program goes to stdout in the format that `sat_synth_cpp --assume` reads; the exit status is 1 if the
program is wrong on an Example.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

_GATES = {(0, 1): "AND", (1, 1): "OR", (1, 0): "XOR"}


def read_model(text):
    """The set of true variables."""
    lines = text.splitlines()
    value_lines = [line[1:] for line in lines if line.startswith("v")]
    tokens = " ".join(value_lines or lines).split()
    return {int(tok) for tok in tokens if int(tok) > 0}


def decode(cnf_path, model_text):
    """Returns (program lines, number of Examples, number of Examples the program gets wrong)."""
    info = json.loads(Path(f"{cnf_path}.map.json").read_text())
    n, m, lut3, examples, names = info["n"], info["m"], info["lut3"], info["examples"], info["names"]
    true = read_model(model_text)

    def on(name):
        return names[name] in true

    def name_of(source):
        return "1" if source == 0 else f"I{source - 1}" if source <= n else f"T{source - n - 1}"

    program = []
    for i in range(m):
        chosen = [name for name in names if name.startswith(f"s{i}_") and on(name)]
        if len(chosen) != 1:
            raise ValueError(f"instruction {i} selects {len(chosen)} operand tuples")
        ops = [int(v) for v in chosen[0].split("_")[1:]]
        if lut3:
            program.append(("LUT3", sum(on(f"t{i}_{r}") << r for r in range(8)), ops))
        else:
            program.append((_GATES[int(on(f"p{i}")), int(on(f"q{i}"))], None, ops))

    bad = 0
    for ins, out in examples:
        values = [1, *ins]
        for op, table, ops in program:
            a = [values[o] for o in ops]
            if op == "AND":
                values.append(a[0] & a[1])
            elif op == "OR":
                values.append(a[0] | a[1])
            elif op == "XOR":
                values.append(a[0] ^ a[1])
            else:
                values.append((table >> (a[0] << 2 | a[1] << 1 | a[2])) & 1)
        bad += values[-1] != out

    lines = []
    for i, (op, table, ops) in enumerate(program):
        args = ", ".join(name_of(o) for o in ops)
        lines.append(f"T{i}: {op}({args})" if table is None else f"T{i}: LUT3(0x{table:02x}, {args})")
    lines.append(f"OUT0: T{m - 1}")
    return lines, len(examples), bad


def main():
    lines, total, bad = decode(sys.argv[1], Path(sys.argv[2]).read_text())
    print("\n".join(lines))
    print(f"# mismatches on {total} examples: {bad}", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
