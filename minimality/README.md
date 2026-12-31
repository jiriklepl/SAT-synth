# Lower bounds on program length

`sat_synth_cpp` finds short programs. This directory asks the opposite question: is a program it found the shortest one? It holds two ways to refute a Length, and the results obtained with them for `gol` in December 2026: a CNF encoder with a driver that runs a SAT solver on it (tables and gates), and an exhaustive search over sets of gate functions (gates only, but thousands of times faster).

## Results

| Function | Instructions | Best known | Proven lower bound | Status |
|---|---|---|---|---|
| `gol` (= `life-compressed`) | LUT3 | 6 | 6 | **minimal** |
| `gol` (= `life-compressed`) | gates | 14 | 14 | **minimal** |
| `[sum = 3]`: `gol` with `alive = 0` | gates | 9 | 9 | **minimal** |
| `gol2` | gates | 8 | 8 | **minimal** |
| `gol2` | LUT3 | 4 | 4 | **minimal** |
| `gol` with `alive = 0` and `right < 2` | gates | 6 | 6 | **minimal** |

`gol` and `life-compressed` are the same partial function: seven inputs, 96 Examples, and identical Examples in their `--dump-dataset` output. The best known programs are in [`results/`](results/): [`gol-gates-14.txt`](results/gol-gates-14.txt) and [`gol-gates-14.exhaust.txt`](results/gol-gates-14.exhaust.txt), [`gol-lut3-6.txt`](results/gol-lut3-6.txt) and [`gol-alive0-gates-9.txt`](results/gol-alive0-gates-9.txt). Gates are AND, OR and XOR over two of {constant 1, inputs, earlier instructions}, so a NOT costs a gate. A LUT3 is any function of three sources, so constants and complements are free.

"Proven" here means that every shorter Length was refuted: by the exhaustive search for `gol` with gates, by a SAT solver's UNSAT answer for the tables, and by both for `[sum = 3]` and `gol2` with gates. There is no proof object. For the SAT solver the claim rests on three things:

1. **The encoder writes the problem it claims to write.** It finds the same minimum as `sat_synth_cpp` without symmetry breaking on 40 random four-input partial functions with gates (minima of 1 to 7 gates) and 40 with tables (1 to 3 tables, so a light test), it reproduces the known minima of `gol2`, and every model it produces is decoded and checked on the Examples.
2. **The arguments on this page hold**: each extra constraint is satisfied by some Program of minimum Length, and the restriction lemma is correct. The lemma also held on all 37 of those random functions to which it applies.
3. **The solver is right when it says UNSAT.** The LUT3 refutation was run with two unrelated solvers (the SAT core of z3 4.13.3 and CryptoMiniSat 5.11) and they agree on all 39 instances. The gate refutations were run with z3 only.

For the exhaustive search it rests on [the argument below](#exhaustive-search-gates) and on the code, which was checked in four ways, all but the third by `validate_exhaust.py`:

1. **An enumeration without any pruning.** On 244 random partial functions of three and four inputs, 154 of them with symmetries, both find the same sets of gate functions at every Length up to the minimum. For `[sum = 3]` and `gol2`, the sets found with and without the use of symmetries agree.
2. **The CNF encoder with a SAT solver.** Both find the same minimum on 90 random partial functions of four to six inputs.
3. **A second run.** Two complete runs for 13 gates, on different machines, kept the same number of sets for every number of gates.
4. **Known Programs for `gol` itself.** A full adder of 5 gates, an OR and one of the 924 minimal Programs for `gol2` make a Program of 14 gates. With all pruning in force for 14 gates, the search finds each of 4,000 such Programs among its own gate functions. And run for 14 gates, it ends with a Program that is correct on all 96 Examples ([`gol-gates-14.exhaust.txt`](results/gol-gates-14.exhaust.txt)) and is not one of these, as it never computes the carry of the full adder.

The validation also fails, as it should, for each of five deliberate mistakes in the search that were tried.

### A Program of 14 gates

The Program that the exhaustive search found, [`gol-gates-14.exhaust.txt`](results/gol-gates-14.exhaust.txt), can be read. Let `carry` be the majority of the low bits of `left`, `center` and `right`. The sum of the three has a low bit, and four bits that count 2 each: the three high bits and `carry`. The cell lives on or is born if the sum is 3, or 2 with a live cell, that is, if exactly one of those four bits is 1, and the low bit or `alive` is.

| Gates | Compute |
|---|---|
| `T1`, `T5` | the low bit of the sum |
| `T7` | the low bit or `alive` |
| `T0`, `T3`, `T6`, `T8` | the high bit of `left` XOR `carry`. A majority is `a ^ ((a ^ b) & (a ^ c))`; here `a ^` is joined with the XOR of the high bit in `T0`, so no gate holds `carry` itself. |
| `T4`, `T10` | the parity of the four bits: one or three of them are 1 |
| `T2`, `T9`, `T11` | if the parity is 1: whether one of the four bits is 1, and not three. `T9` is 0 where the high bits of `left` and `center` and `carry` are all equal. Where they are, a single 1 has to be the high bit of `right`; where they are not, one of them is the single 1 if that bit is 0. |
| `T12`, `T13` | the AND of `T7`, `T10` and `T11` |

## What is open

No minimum in the table is open any more. What is missing is a reason for the 14 gates that one could read, and a certificate that a verified checker could check: the refutation of 13 gates is a search that keeps 15 billion sets of functions, and rests on the points above. The [restriction lemma](#restriction-lemma-gates) proves 12 with a far smaller computation, and says at its end what a proof of 14 along those lines would need.

## Method

### Encoding

`encode.py` writes one CNF per Length `m`: "is there a Program of minimum Length, with exactly `m` instructions, that is correct on all Examples?" Examples whose Output is a Don't-care constrain nothing and are dropped first. Each instruction has a one-hot choice of its operand pair (or triple), two operator bits (or eight table bits), and one value variable per Example. The output is the last instruction.

A Program of fewer than `m` instructions does not satisfy the CNF for `m`, so a Lower bound of `M + 1` needs UNSAT for every Length `1..M`, plus the check (done by the encoder) that the target is not a constant or an input.

### Minimum-length constraints

The search is cut down with constraints that some Program of minimum Length always satisfies. The first group holds in *every* Program of minimum Length, because a Program that violates one can be made shorter:

| `--sym` name | Constraint | A violating Program shrinks because |
|---|---|---|
| `used` | every instruction but the last is read by a later one | an unread instruction can be deleted |
| `inputs` | every input the target depends on is read | (it cannot be correct otherwise) |
| `const` | gates: the constant 1 is an operand of XOR only | `AND(1, y) = y` and `OR(1, y) = 1` |
| `reapply` | gates: if `g'` reads `g` and an operand of `g`, exactly one of the two is an XOR | `a ^ (a ^ b) = b`; `a & (a & b)`, `a \| (a \| b)` equal `g`; `a & (a \| b)`, `a \| (a & b)` equal `a` |
| `distinct` | an instruction other than the last differs on some Example from 0, 1, every input and the target (tables: and from their complements) | its readers can read the equal source instead; if it equals the target, the rest can be dropped |
| `distinct2` | two instructions other than the last differ on some Example (tables: and are not complements) | the readers of the later one can read the earlier one |

Operands of one instruction are always distinct sources: `AND(s, s)` and `OR(s, s)` equal `s`, and `XOR(s, s)` is the constant 0, which no Program of minimum Length needs unless the target itself is 0.

The second group picks one representative among equivalent Programs of minimum Length:

- **`normal`** (tables): every table but the last maps `(0, 0, 0)` to 0, and every table depends on its largest operand unless its operands are the first three inputs. A table can be complemented if its readers' tables are adjusted, which is free. A table that depends on fewer than two sources is redundant. One that depends on two sources is padded with an input below the larger one; only the pair of the first two inputs has no such input, and is padded with the third.
- **`order`**: consecutive instructions ascend strictly in (largest operand, …, smallest operand, operator or table). Such an order exists for every Program that satisfies the first group. Build it greedily: among the instructions whose operands are already placed, place one with the smallest key. An instruction that becomes ready only after the previous one was placed reads it, so its largest operand, and hence its key, is larger; one that was ready before was not chosen, so its key is not smaller. Equal keys would be the same instruction twice, which `distinct2` excludes. The output is read by no instruction and every instruction feeds it, so it comes last in any order.

The normal form does not depend on the order (padding uses inputs only), so the two can be imposed together.

`count` is an implied cardinality constraint on operand slots. It is off by default because it helped at some lengths and hurt at others. A refutation on a random sample of the Examples would still be a refutation, but samples small enough to be faster were satisfiable, so `encode.py` encodes every Example.

### Restriction lemma (gates)

**Lemma.** Let a Program of `s` gates compute the partial function `f`, and let `r` of its gates read the input `x`. Let `f0` be `f` on the Examples with `x = 0`. Then `f0` has a Program of at most `s - r` gates, or `f0` is 0 on all its Examples.

*Proof.* Go through the gates in order and give each a replacement that agrees with it on all Examples with `x = 0`: either the constant 0, or a source of the new Program (the constant 1, an input other than `x`, or a gate that is kept). The input `x` is replaced by 0. For a gate whose operands have the replacements `a` and `b`: if one is 0, an AND is replaced by 0, and an OR or XOR by the other replacement; if `a` and `b` are the same source, an AND or OR is replaced by `a` and an XOR by 0; otherwise the gate is kept, reading `a` and `b`. A gate that reads `x` is never kept. The replacement of the output is 0, a source without gates, or a kept gate, so the new Program consists of kept gates only. ∎

**Corollary.** Write `C(f)` for the least number of gates of a Program for `f`, its circuit complexity (the literature calls a Program a circuit). If `f` depends on `x` and `f0` is not 0 on all its Examples, then `C(f) ≥ C(f0) + 1`, since some gate must read `x`.

For `gol` and `x = alive`, `f0` is `[sum = 3]` on 48 Examples, so `C(gol) ≥ C([sum = 3]) + 1 = 10`. The lemma cannot give more, because `[sum = 3]` has a Program of 9 gates ([`results/gol-alive0-gates-9.txt`](results/gol-alive0-gates-9.txt)). The known Programs for `gol` do not come close to it: a single gate reads `alive`, in [`results/gol-gates-14.txt`](results/gol-gates-14.txt) it is `T10: OR(I6, T5)`, and replacing `T10` by `T5` leaves 13 gates for `[sum = 3]` ([`results/gol-alive0-gates-13.txt`](results/gol-alive0-gates-13.txt)), four more than it needs.

The other inputs give more. These are the least numbers of gates for `gol` with one input fixed, from the exhaustive search:

| Input | fixed to 0 | fixed to 1 |
|---|---|---|
| low bit of `left` or `right` | 9 | 11 |
| high bit of `left` or `right` | 11 | 9 |
| low bit of `center` | 11 | 9 |
| high bit of `center` | 11 | 7 |
| `alive` | 9 | 11 |

So `C(gol) ≥ 11 + 1 = 12` has a short proof: the lemma, and the refutation of 10 gates for `gol` with `center < 2` ([`results/gol-center1-gates.exhaust.tsv`](results/gol-center1-gates.exhaust.tsv)), a search that keeps 1.3 million sets of functions instead of the 10.7 million for a direct refutation of 11 gates. The lemma counts only one gate for the fixed input. A proof along these lines that 14 are minimal would have to find an input with 11 in the first column that costs a Program 3 gates when it is fixed to 0. [`gol-gates-14.txt`](results/gol-gates-14.txt) has three such inputs, among them the high bit of `center`. But [`gol-gates-14.exhaust.txt`](results/gol-gates-14.exhaust.txt) has none: each of the four costs it 2 gates at most, even if gates that become equal are merged. So this does not hold for every Program for `gol`, and a proof would have to use that a Program has only 13 gates.

The lemma does not hold for `x = 1` (an XOR becomes a NOT, which is a gate), and it has no counterpart for tables.

### Exhaustive search (gates)

`exhaust.cpp` needs no SAT solver. It uses that `gol` has few Examples: the values of a gate on all of them fit into two machine words. What matters about a gate for the rest of a Program is only this function, so the search enumerates **sets of gate functions** instead of Programs. It takes the lengths `m = 1, 2, …` in turn and relies on the refutation of every smaller Length. All functions are compared by their values on the Examples, and `f` is the target.

**What is searched.** In a Program of minimum Length `m` the gates compute `m` different functions, none of them a constant or an input (see `distinct` and `distinct2` above). Call a set of functions *closed* if its members can be ordered so that each is one gate over the constant 1, the inputs and earlier members. Then a Program of `m` gates exists if and only if some closed set of `m` functions contains `f`; call it a *solution*.

**Each set once.** A node of the search tree is a closed set `S` with a list of *options*, functions that one more gate over `S` can compute. The branch of an option adds it to `S` and excludes the options listed before it from the whole subtree; new options go to the end of the list. If a closed set `T` contains `S` and no excluded option, exactly one branch leads towards it, that of the first option in `T`. So no closed set is missed, and none is visited twice.

**Reads.** Let `T` be a solution and let the node `S` be a part of it. Each gate in `S` has the two sources with which it was offered. Adding the other `t = m − |S|` functions of `T` one by one gives a Program of `m` gates that keeps these sources. No Program is shorter, so it reads every gate except the last, and every input on which `f` depends. The `t` later gates have `2t` operands, and at least `t − 1` of these read another later gate, so they read at most `t + 1` sources of `S`. Among these are all *unread* sources, those that no gate in `S` reads.

**Supports.** The sources of `S` that the later gates read determine `f`. So they *separate* every pair of an Example with `f = 1` and one with `f = 0`: some source among them differs on the two. A set of at most `t + 1` sources that contains all unread ones and separates every pair is a *support* of `S`. A node without a support is a dead end.

**Options.** Let the next gate compute `c` from `a` and `b`. For `S ∪ {c}`, the same argument gives a support of at most `t` sources, `c` among them (unless `c = f` is the last gate). Replacing `c` by `a` and `b` in it gives a support of `S`, because `c` is a function of the two. So it is enough to list the supports of `S` once and to look at the gates over two members of one of them. An option is kept if, for some support, it separates every pair together with the other members (and with `a` or `b` or both as well, as far as the support has fewer than `t + 1` members). An option that is not kept lies in no solution that contains `S`, so it is dropped in the whole subtree.

**Symmetries.** The sum does not change when the low bits of `left` and `right` are swapped, or their high bits. Such a permutation of the inputs maps solutions to solutions. Let `G` be a group of them that preserves the node `S`. Of each orbit of options under `G` only the first listed is a branch; it also excludes the orbits of earlier branches, and its subtree uses the permutations in `G` that fix the option. Nothing is lost: let `T` be a solution that contains `S` but no excluded option and no image of one. Every image of `T` under `G` is a solution that contains `S`, so with an option in `T` its whole orbit is listed. Among the orbits that meet `T`, take the one whose first option `c` is listed first, and a permutation in `G` that maps some member of `T` to `c`. The image of `T` is a solution that contains `S` and `c` but nothing from an earlier orbit, so by induction the branch of `c` finds it or one of its images.

**Quick filter.** Of the 24 · 72 = 1,728 pairs, 256 are tested first. As a solution has to separate all of them, the choice of these pairs only affects the speed. They are chosen on random parts of the tree such that few sets of sources separate them but not the others. The other pairs are tested whenever the quick filter lets an option pass, so the numbers of sets that are kept do not depend on the choice.

### Cubes

`cubes.py` splits a CNF by the operands and operator of chosen instructions (63 cubes for instruction 0 of `[sum = 3]` with gates, 35 for instruction 0 of `gol` with tables). Every model selects exactly one of them, so the instance is unsatisfiable exactly when all cubes are. This did not reduce the total work, it only made it parallel.

## Reproducing

```bash
cd minimality
g++ -O2 -std=c++20 z3sat.cpp -o z3sat -lz3            # or any solver, see below
mkdir -p work
../build/release/sat_synth_cpp --dataset gol --dump-dataset > work/gol.json

# 6 LUT3 are minimal: lengths 1-5, length 5 split into 35 cubes
python3 refute.py work/gol.json --lut3 --lengths 1-5 --cube-from 5 --solver ./z3sat --jobs 10 --out results/gol-lut3.z3.tsv

# [sum = 3] needs 9 gates: input 6 (alive) fixed to 0, lengths 7 and 8 split into 63 cubes
python3 refute.py work/gol.json --fix 6=0 --lengths 1-8 --cube-from 7 --solver ./z3sat --jobs 10 --out results/gol-alive0-gates.z3.tsv

# the encoder against sat_synth_cpp on random functions
python3 validate.py ../build/release/sat_synth_cpp
python3 validate.py ../build/release/sat_synth_cpp --lut3
```

```bash
./build_exhaust.sh                                    # needs AVX2 and a C++20 compiler, best Clang 22 or newer
../build/release/sat_synth_cpp --dataset gol2 --dump-dataset > work/gol2.json

# 14 gates are minimal for gol: lengths 1-13, 6 to 11 hours of processor time; continues if it was interrupted
python3 exhaust.py work/gol.json --lengths 1-13 --threads 10 --out results/gol-gates.exhaust.tsv

# 9 gates are minimal for [sum = 3], and 8 for gol2
python3 exhaust.py work/gol.json --fix 6=0 --lengths 1-9 --out results/gol-alive0-gates.exhaust.tsv
python3 exhaust.py work/gol2.json --lengths 1-8 --out results/gol2-gates.exhaust.tsv

# the exhaustive search against an enumeration without pruning, the CNF encoder and known Programs
python3 validate_exhaust.py --solver ./z3sat
```

Any C++20 compiler builds a correct `exhaust` (`g++ -O3 -march=native -std=c++20 exhaust.cpp -o exhaust -pthread`), but the speed differs. `build_exhaust.sh` takes the fastest Clang or GCC that works, or the one that it is given (`./build_exhaust.sh g++`), builds with a profile of its own run if the compiler can do that, and checks the result against the recorded numbers of sets. In processor cycles for the same tasks, all with `-O3 -march=native`:

| Compiler | without a profile | with a profile |
|---|---|---|
| GCC 16 | 1.00 | 0.94 |
| Clang 22 | 0.91 | 0.79 |
| Clang 23 | 0.84 | 0.74 |

GCC 14, 15 and 17 and Clang 19 were slower than GCC 16, `-O2` was slower than `-O3` with both compilers, and link-time optimization, more inlining and context-sensitive profiles gained nothing. Every build kept the same sets of functions.

The cache does not limit the search. For one set of functions it touches about 11 KB; in a simulated L1 cache of 32 KB, 16 of its 1,500 accesses miss. The processor counts more, about 55 loads that wait for the L2 cache and 2 for the L3 cache or memory, but a variant with 40 % fewer misses took 10 % more cycles, because it computed again what the code now stores.

`refute.py` and `exhaust.py` exit with 20 if every Length is refuted, 10 if it found a Program (printed in the `--assume` format and checked on the Examples), and 2 if a run ended without a verdict. The header of each file in [`results/`](results/) records how it was made.

`--solver` takes any command that follows the SAT competition conventions (CNF path as the last argument, exit status 10 or 20, model in `v` lines), so Kissat or CaDiCaL should work unchanged, but only the two front ends here were tried. `z3sat.cpp` and `cmsat.c` exist because the machine these results come from has `libz3` and `libcryptominisat5` installed without their solver binaries. A solver that writes DRAT proofs, checked with `drat-trim`, would turn the UNSAT answers into certificates; z3's own `sat.drat.file` output is not in a form a standard checker reads.

## Measurements

All times are solver seconds summed over the runs of one length, on one core each (12-core machine, 10 runs at a time).

**`gol`, gates, exhaustive search** ([`results/gol-gates.exhaust.tsv`](results/gol-gates.exhaust.tsv))

| Length | Verdict | Sets of functions kept | Processor time (s) |
|---|---|---|---|
| 1–8 | refuted | 547 in all | 0.0 |
| 9 | refuted | 12,118 | 0.0 |
| 10 | refuted | 336,764 | 0.4 |
| 11 | refuted | 10,671,618 | 13.1 |
| 12 | refuted | 380,029,772 | 487.4 |
| 13 | refuted | 15,020,333,431 | 20,419.2 |

Length 13 was also run on a second machine, in 40,664.4 s of processor time and less than 11 minutes on all its cores. Both runs kept the same numbers of sets.

**`gol`, LUT3, z3** ([`results/gol-lut3.z3.tsv`](results/gol-lut3.z3.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.2 | 0.2 |
| 4 | 1 | UNSAT | 15.3 | 15.3 |
| 5 | 35 | all UNSAT | 2591.2 | 148.3 |

**`gol`, LUT3, CryptoMiniSat** ([`results/gol-lut3.cryptominisat.tsv`](results/gol-lut3.cryptominisat.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.1 | 0.1 |
| 4 | 1 | UNSAT | 24.4 | 24.4 |
| 5 | 35 | all UNSAT | 3699.7 | 190.6 |

**`[sum = 3]` (`gol` with `--fix 6=0`), gates, z3** ([`results/gol-alive0-gates.z3.tsv`](results/gol-alive0-gates.z3.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.0 | 0.0 |
| 4 | 1 | UNSAT | 0.1 | 0.1 |
| 5 | 1 | UNSAT | 0.2 | 0.2 |
| 6 | 1 | UNSAT | 7.0 | 7.0 |
| 7 | 63 | all UNSAT | 219.9 | 11.7 |
| 8 | 63 | all UNSAT | 5849.3 | 380.9 |

Each further gate cost 20 to 30 times more solver time, which put 13 gates for `gol` out of reach of this encoding. The exhaustive search refutes 8 gates for `[sum = 3]` in less than 0.1 s.

**`gol` directly, gates, z3** ([`results/gol-gates.z3.tsv`](results/gol-gates.z3.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.1 | 0.1 |
| 4 | 1 | UNSAT | 0.2 | 0.2 |
| 5 | 1 | UNSAT | 0.3 | 0.3 |
| 6 | 1 | UNSAT | 7.1 | 7.1 |

**`gol` with `--fix 6=0 --fix 5=0`, gates, z3** ([`results/gol-alive0-right1-gates.z3.tsv`](results/gol-alive0-right1-gates.z3.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.0 | 0.0 |
| 4 | 1 | UNSAT | 0.1 | 0.1 |
| 5 | 1 | UNSAT | 0.2 | 0.2 |
| 6 | 45 | SAT (stopped after the first model: 21 UNSAT, 22 not run) | 4.0 | 0.4 |

**`gol2`, gates, z3** ([`results/gol2-gates.z3.tsv`](results/gol2-gates.z3.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.0 | 0.0 |
| 4 | 1 | UNSAT | 0.1 | 0.1 |
| 5 | 1 | UNSAT | 0.4 | 0.4 |
| 6 | 1 | UNSAT | 5.5 | 5.5 |
| 7 | 45 | all UNSAT | 209.3 | 13.8 |
| 8 | 45 | SAT (stopped after the first model: 15 UNSAT, 25 not run) | 840.3 | 247.5 |

**`gol2`, LUT3, z3** ([`results/gol2-lut3.z3.tsv`](results/gol2-lut3.z3.tsv))

| Length | Runs | Verdict | Sum (s) | Longest run (s) |
|---|---|---|---|---|
| 1 | 1 | UNSAT | 0.0 | 0.0 |
| 2 | 1 | UNSAT | 0.0 | 0.0 |
| 3 | 1 | UNSAT | 0.1 | 0.1 |
| 4 | 1 | SAT | 0.1 | 0.1 |

### What did not help

The timings in the first three items are single earlier runs on the unsplit instance under heavier machine load, so they compare with each other and not with the tables above.

- **Dropping or adding constraints.** 7 gates for `[sum = 3]`, one z3 run each: all constraints 385 s, without `distinct2` 513 s, without `distinct` and `distinct2` 303 s, without `reapply` 483 s, only `used` and `order` 401 s. With `count`: 6 gates 13 s instead of 38 s, but 7 gates for `gol2` more than 300 s instead of 225 s.
- **Another solver.** CryptoMiniSat took 737 s on the same 7-gate instance.
- **Fewer Examples.** 32 of the 48 Examples: 404 s with one sample, satisfiable with another; 24 and 16 Examples were satisfiable.
- **`gol1` and `gol2`.** Their minima (6 and 8) show that 14 is the least number of gates among Programs that compute exactly the two intermediate outputs of that decomposition. They say nothing about other Programs, and both Programs of 14 gates in [`results/`](results/) are such: they never compute the carry of the low bits. `gol2` is `gol` with inputs substituted (left-low = right-low = carry, center-low = 0), which with the lemma gives `C(gol) ≥ 8 + 1`, weaker than the bound above.
- **Fixing a second input.** `gol` with `alive = 0` and the high bit of `right` fixed to 0 keeps a 12-gate Program from the 14-gate one, so a refutation of 11 gates for it would have settled 14 for `gol`. Its minimum is 6 gates ([`results/gol-alive0-right1-gates.z3.txt`](results/gol-alive0-right1-gates.z3.txt)), so this route gives only `C(gol) ≥ 6 + 2`.
- **`sat_synth_cpp` itself.** On `gol` with `--do-all --no-shuffle`, it refuted 6 gates in 17 s and 4 LUT3 in 107 s with `--force-ordered` and `--force-useful`. That was the fastest of the four combinations at both lengths, and both are on by default since; without them (now `--force-ordered=false --force-useful=false`) it took 40 s and 181 s. With both it gave no verdict for 5 LUT3 in 10 hours, nor for 8, 9 or 10 gates in 25 minutes each. The 5-LUT3 refutation above took 43 minutes of solver time.
