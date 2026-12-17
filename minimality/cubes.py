#!/usr/bin/env python3
"""Split an encode.py CNF into cubes: one per choice of (operands, operator) of the given instructions.

    cubes.py FILE.cnf OUTDIR INSTRUCTION [INSTRUCTION ...]      (a negative INSTRUCTION counts from the end)

Every model picks exactly one operand tuple per instruction and, for gates, exactly one operator, so the cubes
cover the instance: it is unsatisfiable iff all of them are.  A table has no operator to split on, so with
--lut3 there is one cube per operand triple.
"""

from __future__ import annotations

import itertools
import json
import sys
from pathlib import Path


def split(cnf_path, outdir, instructions):
    """Write the cube CNFs to `outdir`; returns [(path, label)] in a fixed order."""
    info = json.loads(Path(f"{cnf_path}.map.json").read_text())
    names, m, lut3 = info["names"], info["m"], info["lut3"]
    lines = Path(cnf_path).read_text().splitlines()
    header = next(i for i, line in enumerate(lines) if line.startswith("p cnf"))
    _, _, nvars, nclauses = lines[header].split()
    choices = []
    for instr in instructions:
        instr %= m
        sels = sorted((name, var) for name, var in names.items() if name.startswith(f"s{instr}_"))
        if lut3:
            choices.append([(name, [var]) for name, var in sels])
        else:
            p, q = names[f"p{instr}"], names[f"q{instr}"]
            ops = (("AND", [-p, q]), ("OR", [p, q]), ("XOR", [p, -q]))
            choices.append([(f"{name}:{op}", [var, *lits]) for name, var in sels for op, lits in ops])
    outdir = Path(outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    cubes = []
    for index, combo in enumerate(itertools.product(*choices)):
        label = " ".join(name for name, _ in combo)
        units = [lit for _, lits in combo for lit in lits]
        body = [*lines[:header], f"c cube {label}", f"p cnf {nvars} {int(nclauses) + len(units)}"]
        body += [f"{lit} 0" for lit in units] + lines[header + 1:]
        path = outdir / f"c{index:05d}.cnf"
        path.write_text("\n".join(body) + "\n")
        cubes.append((path, label))
    return cubes


if __name__ == "__main__":
    print(len(split(sys.argv[1], sys.argv[2], [int(arg) for arg in sys.argv[3:]])), "cubes")
