#!/usr/bin/env python3
"""CNF for "is there a MINIMUM-SIZE circuit of exactly m instructions for this dataset?"

Reads the JSON of `sat_synth_cpp --dump-dataset` (single output) and writes DIMACS plus a variable map.
Examples whose Output is a Don't-care constrain nothing and are dropped; "Examples" below are the others.
README.md in this directory argues why each constraint is sound and how the results were obtained.

Sources are numbered as in sat_synth_cpp: 0 is the constant one, 1..n the inputs, n+1.. the instructions.
The output is the last instruction.

Gates (default): AND / OR / XOR over two distinct sources.
  s[i][j,k]  instruction i reads sources j < k                       (exactly one pair)
  p[i], q[i] its value on operands (0,1)/(1,0) and on (1,1); p|q      (AND 01, OR 11, XOR 10; (0,0) gives 0)
  x[i][t]    its value on Example t (the last instruction's values are the target, i.e. constants)

--lut3: a lookup table over three distinct sources j < k < l (never the constant), 8 table bits.

Every constraint beyond the plain semantics holds in some minimum-size circuit, so UNSAT for m = 1..M (and the
target being no input or constant) means that no circuit with at most M instructions exists.  They are switched
on by --sym (comma separated, default all):
  used      every instruction but the last is read by a later one
  order     consecutive instructions ascend strictly in (larger operand, smaller operand, operator)
  inputs    every input that the target depends on is read
  const     the constant one is only an operand of XOR (AND(1,y) = y, OR(1,y) = 1)            [gates]
  reapply   if instruction i' reads instruction i and an operand of i, exactly one of them is XOR  [gates]
  distinct  an instruction differs on some Example from: 0, 1, every input, the target
  distinct2 ... and from every other instruction
  normal    every table but the last maps (0,0,0) to 0, and depends on its last operand        [lut3]
  count     (not a restriction, a consequence of used + inputs spelled out for the solver) the operand slots
            number arity * m, and every essential input and every instruction but the last takes one of them,
            so at most arity * m - (essential inputs + m - 1) slots hold a second read or a read of another source
"""
from __future__ import annotations

import argparse
import itertools
import json
import random
import sys
from pathlib import Path

DEFAULT_SYM = ["used", "order", "inputs", "const", "reapply", "distinct", "distinct2", "normal"]
ALL_SYM = DEFAULT_SYM + ["count"]


class CNF:
    def __init__(self):
        self.nvars = 0
        self.clauses = set()
        self.names = {}

    def var(self, name):
        self.nvars += 1
        self.names[name] = self.nvars
        return self.nvars

    def add(self, *lits):
        out = set()
        for lit in lits:
            if lit is True:
                return
            if lit is False:
                continue
            if -lit in out:
                return
            out.add(lit)
        self.clauses.add(tuple(sorted(out, key=abs)))


def neg(lit):
    return (not lit) if isinstance(lit, bool) else -lit


def load_examples(path, fix):
    data = json.loads(Path(path).read_text())
    examples = []
    for ex in data["examples"]:
        if len(ex["outputs"]) != 1:
            sys.exit("single-output datasets only")
        if ex["outputs"][0] is None:
            continue
        ins = [int(bool(v)) for v in ex["inputs"]]
        if any(ins[i] != v for i, v in fix.items()):
            continue
        ins = tuple(v for i, v in enumerate(ins) if i not in fix)
        examples.append((ins, int(bool(ex["outputs"][0]))))
    table = {}
    for ins, out in examples:
        if table.setdefault(ins, out) != out:
            sys.exit("contradictory Examples")
    return sorted(table.items())


def essential_inputs(examples, n):
    """Inputs on which every completion of the partial function depends."""
    table = dict(examples)
    result = []
    for i in range(n):
        for ins, out in examples:
            flipped = ins[:i] + (1 - ins[i],) + ins[i + 1:]
            if flipped in table and table[flipped] != out:
                result.append(i)
                break
    return result


def exactly_one(cnf, lits):
    cnf.add(*lits)
    for a, b in itertools.combinations(lits, 2):
        cnf.add(-a, -b)


def encode(examples, n, m, sym, lut3):
    cnf = CNF()
    T = len(examples)
    arity = 3 if lut3 else 2
    first = 1 if lut3 else 0  # lowest source that may be an operand

    def src(i):
        return n + 1 + i

    x = [[cnf.var(f"x{i}_{t}") for t in range(T)] for i in range(m - 1)]

    def val(source, t):
        if source == 0:
            return True
        if source <= n:
            return bool(examples[t][0][source - 1])
        i = source - n - 1
        return bool(examples[t][1]) if i == m - 1 else x[i][t]

    sel = []  # sel[i][operands] -> var
    top = []  # top[i][k]: the largest operand of i is k
    for i in range(m):
        sel.append({ops: cnf.var(f"s{i}_" + "_".join(map(str, ops)))
                    for ops in itertools.combinations(range(first, src(i)), arity)})
        if not sel[i]:
            cnf.add()
            return cnf
        top.append({k: cnf.var(f"k{i}_{k}") for k in sorted({ops[-1] for ops in sel[i]})})
        by_top = {k: [] for k in top[i]}
        for ops, v in sel[i].items():
            by_top[ops[-1]].append(v)
            cnf.add(-v, top[i][ops[-1]])
        exactly_one(cnf, list(top[i].values()))
        for k, group in by_top.items():
            cnf.add(-top[i][k], *group)
            for a, b in itertools.combinations(group, 2):
                cnf.add(-a, -b)

    if lut3:
        tbl = [[cnf.var(f"t{i}_{r}") for r in range(8)] for i in range(m)]
        for i in range(m):
            for ops, s in sel[i].items():
                for t in range(T):
                    c = val(src(i), t)
                    for r in range(8):
                        bits = [(r >> 2) & 1, (r >> 1) & 1, r & 1]
                        guard = [neg(val(o, t)) if b else val(o, t) for o, b in zip(ops, bits)]
                        cnf.add(-s, *guard, neg(c), tbl[i][r])
                        cnf.add(-s, *guard, c, -tbl[i][r])
    else:
        p = [cnf.var(f"p{i}") for i in range(m)]
        q = [cnf.var(f"q{i}") for i in range(m)]
        for i in range(m):
            cnf.add(p[i], q[i])
            for (j, k), s in sel[i].items():
                for t in range(T):
                    a, b, c = val(j, t), val(k, t), val(src(i), t)
                    cnf.add(-s, a, b, neg(c))
                    for la, lb, f in ((a, neg(b), p[i]), (neg(a), b, p[i]), (neg(a), neg(b), q[i])):
                        cnf.add(-s, la, lb, neg(c), f)
                        cnf.add(-s, la, lb, c, -f)

    def readers(source):
        return [v for i in range(m) for ops, v in sel[i].items() if source in ops]

    if "used" in sym:
        for i in range(m - 1):
            cnf.add(*readers(src(i)))

    if "inputs" in sym:
        for j in essential_inputs(examples, n):
            cnf.add(*readers(j + 1))

    if "count" in sym and "used" in sym and "inputs" in sym:
        mandatory = {j + 1 for j in essential_inputs(examples, n)} | {src(i) for i in range(m - 1)}
        extra = []
        seen = {}  # source -> "an instruction so far reads it"
        for i in range(m):
            for source in range(first, src(i)):
                group = [v for ops, v in sel[i].items() if source in ops]
                reads = cnf.var(f"r{i}_{source}")
                for v in group:
                    cnf.add(-v, reads)
                cnf.add(-reads, *group)
                if source not in mandatory:
                    extra.append(reads)
                elif source not in seen:
                    seen[source] = reads
                else:
                    before = seen[source]
                    again = cnf.var(f"e{i}_{source}")
                    cnf.add(-reads, -before, again)
                    cnf.add(-again, reads)
                    cnf.add(-again, before)
                    extra.append(again)
                    now = cnf.var(f"u{i}_{source}")
                    cnf.add(-before, now)
                    cnf.add(-reads, now)
                    cnf.add(-now, before, reads)
                    seen[source] = now
        at_most(cnf, extra, arity * m - len(mandatory), "cnt")

    if "order" in sym:
        for i in range(m - 1):
            for k, kv in top[i].items():
                for k2, kv2 in top[i + 1].items():
                    if k2 < k:
                        cnf.add(-kv, -kv2)
            for ops, s in sel[i].items():
                for ops2, s2 in sel[i + 1].items():
                    if ops2[-1] != ops[-1]:
                        continue
                    if ops2[::-1] < ops[::-1]:
                        cnf.add(-s, -s2)
                    elif ops2 == ops:
                        if lut3:
                            # same operands: the table, read as a number with row 7 on top, ascends strictly
                            lex_less(cnf, [s, s2], tbl[i][::-1], tbl[i + 1][::-1], f"o{i}")
                        else:
                            # AND < OR < XOR
                            cnf.add(-s, -s2, q[i])
                            cnf.add(-s, -s2, p[i + 1])
                            cnf.add(-s, -s2, -p[i], -q[i + 1])

    if not lut3 and "const" in sym:
        for i in range(m):
            for (j, k), s in sel[i].items():
                if j == 0:
                    cnf.add(-s, p[i])
                    cnf.add(-s, -q[i])

    if not lut3 and "reapply" in sym:
        for i in range(m):
            for (j, k), s in sel[i].items():
                for i2 in range(i + 1, m):
                    for shared in (j, k):
                        s2 = sel[i2][(shared, src(i))]
                        cnf.add(-s, -s2, -q[i], -q[i2])
                        cnf.add(-s, -s2, q[i], q[i2])

    if lut3 and "normal" in sym:
        for i in range(m):
            if i < m - 1:
                cnf.add(-tbl[i][0])
            # The table depends on its last (largest) operand.  A table of two sources j < k is written with an
            # ignored input below k as its third operand; only for (j, k) = (1, 2) there is none, and it is (1, 2, 3).
            d = [cnf.var(f"dep{i}_{r}") for r in range(0, 8, 2)]
            for dv, r in zip(d, range(0, 8, 2)):
                cnf.add(-dv, tbl[i][r], tbl[i][r + 1])
                cnf.add(-dv, -tbl[i][r], -tbl[i][r + 1])
            cnf.add(*d, sel[i][(1, 2, 3)])

    if "distinct" in sym:
        for i in range(m - 1):
            cnf.add(*x[i])
            cnf.add(*[-v for v in x[i]])
            for other in list(range(1, n + 1)) + [src(m - 1)]:
                cnf.add(*[neg(x[i][t]) if val(other, t) else x[i][t] for t in range(T)])
            if lut3:
                # ... and from the complement of every input and of the target (a complement is free for a table)
                for other in list(range(1, n + 1)) + [src(m - 1)]:
                    cnf.add(*[x[i][t] if val(other, t) else neg(x[i][t]) for t in range(T)])

    if "distinct2" in sym:
        for i in range(m - 1):
            for h in range(i):
                d = [cnf.var(f"d{i}_{h}_{t}") for t in range(T)]
                for t in range(T):
                    cnf.add(-d[t], x[i][t], x[h][t])
                    cnf.add(-d[t], -x[i][t], -x[h][t])
                cnf.add(*d)
                if lut3:
                    e = [cnf.var(f"e{i}_{h}_{t}") for t in range(T)]
                    for t in range(T):
                        cnf.add(-e[t], x[i][t], -x[h][t])
                        cnf.add(-e[t], -x[i][t], x[h][t])
                    cnf.add(*e)
    return cnf


def at_most(cnf, xs, k, tag):
    """At most k of xs (sequential counter)."""
    n = len(xs)
    if k >= n:
        return
    if k <= 0:
        for x in xs:
            cnf.add(-x)
        if k < 0:
            cnf.add()
        return
    s = [[cnf.var(f"{tag}_{i}_{j}") for j in range(k)] for i in range(n - 1)]
    cnf.add(-xs[0], s[0][0])
    for j in range(1, k):
        cnf.add(-s[0][j])
    for i in range(1, n - 1):
        cnf.add(-xs[i], s[i][0])
        cnf.add(-s[i - 1][0], s[i][0])
        for j in range(1, k):
            cnf.add(-xs[i], -s[i - 1][j - 1], s[i][j])
            cnf.add(-s[i - 1][j], s[i][j])
        cnf.add(-xs[i], -s[i - 1][k - 1])
    cnf.add(-xs[n - 1], -s[n - 2][k - 1])


def lex_less(cnf, guard, a, b, tag):
    """Under the conjunction of `guard`: the bit vector a < b, most significant bit first."""
    g = [-v for v in guard]
    eq = True  # prefix equal so far
    for idx, (u, v) in enumerate(zip(a, b)):
        last = idx == len(a) - 1
        # while the prefix is equal: u <= v, and at the last bit u < v
        if eq is True:
            cnf.add(*g, -u, v)
            if last:
                cnf.add(*g, -u)
                cnf.add(*g, v)
                break
            nxt = cnf.var(f"{tag}_eq{idx}")
            # nxt <-> (u == v)
            cnf.add(-nxt, -u, v)
            cnf.add(-nxt, u, -v)
            cnf.add(nxt, u, v)
            cnf.add(nxt, -u, -v)
        else:
            cnf.add(*g, -eq, -u, v)
            if last:
                cnf.add(*g, -eq, -u)
                cnf.add(*g, -eq, v)
                break
            nxt = cnf.var(f"{tag}_eq{idx}")
            cnf.add(-nxt, eq)
            cnf.add(-nxt, -u, v)
            cnf.add(-nxt, u, -v)
            cnf.add(nxt, -eq, u, v)
            cnf.add(nxt, -eq, -u, -v)
        eq = nxt


def check_needs_instructions(examples, lut3):
    """Exit unless the target needs at least one instruction: it is no constant and no input (nor, for tables,
    the complement of one).  The CNF for m instructions does not cover that case."""
    n = len(examples[0][0])
    target = [out for _, out in examples]
    trivial = [[1] * len(examples), [0] * len(examples)] + [[ins[j] for ins, _ in examples] for j in range(n)]
    if lut3:
        trivial += [[1 - v for v in col] for col in trivial[2:]]
    if target in trivial:
        sys.exit("the target is a constant or an input: no instruction is needed")
    if lut3 and n < 3:
        sys.exit("--lut3 needs at least three inputs")


def parse_fix(items):
    return {int(a): int(b) for a, b in (item.split("=") for item in items)}


def parse_sym(text):
    sym = {s for s in text.split(",") if s and s != "none"}
    if sym - set(ALL_SYM):
        sys.exit(f"unknown --sym: {sorted(sym - set(ALL_SYM))}")
    return sym


def write_cnf(path, examples, m, sym, lut3, comment=""):
    """Encode and write `path` and `path`.map.json; returns (variables, clauses)."""
    n = len(examples[0][0])
    cnf = encode(examples, n, m, sym, lut3)
    with open(path, "w") as out:
        out.write(f"c {comment} m={m} lut3={lut3} sym={sorted(sym)}\n")
        out.write(f"p cnf {cnf.nvars} {len(cnf.clauses)}\n")
        out.writelines(" ".join(map(str, clause)) + " 0\n"
                       for clause in sorted(cnf.clauses, key=lambda c: (len(c), c)))
    Path(f"{path}.map.json").write_text(
        json.dumps({"n": n, "m": m, "lut3": lut3, "rows": examples, "names": cnf.names}))
    return cnf.nvars, len(cnf.clauses)


def add_dataset_arguments(ap):
    ap.add_argument("dataset", help="JSON of sat_synth_cpp --dump-dataset")
    ap.add_argument("--fix", action="append", default=[], help="INPUT=VALUE, e.g. 6=0: restrict and drop an input")
    ap.add_argument("--lut3", action="store_true", help="three-input lookup tables in place of two-input gates")
    ap.add_argument("--sym", default=",".join(DEFAULT_SYM), help="minimum-circuit constraints, or none")
    ap.add_argument("--rows", type=int, default=0,
                    help="keep only this many Examples, sampled with --seed.  A Program correct on all Examples is "
                         "correct on the sample, so UNSAT on the sample (for every m up to M) carries over")
    ap.add_argument("--seed", type=int, default=0)


def examples_from_arguments(args):
    examples = load_examples(args.dataset, parse_fix(args.fix))
    if args.rows and args.rows < len(examples):
        examples = sorted(random.Random(args.seed).sample(examples, args.rows))
    check_needs_instructions(examples, args.lut3)
    return examples


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_dataset_arguments(ap)
    ap.add_argument("-m", type=int, required=True, help="number of instructions")
    ap.add_argument("-o", required=True, help="output .cnf (the variable map goes to <output>.map.json)")
    args = ap.parse_args()

    examples = examples_from_arguments(args)
    sym = parse_sym(args.sym)
    nvars, nclauses = write_cnf(args.o, examples, args.m, sym, args.lut3,
                                comment=f"dataset={args.dataset} fix={parse_fix(args.fix)}")
    n = len(examples[0][0])
    print(f"{args.o}: inputs={n} examples={len(examples)} essential={essential_inputs(examples, n)} "
          f"vars={nvars} clauses={nclauses}", file=sys.stderr)


if __name__ == "__main__":
    main()
