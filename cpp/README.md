# C++ Core Solver (`sat_synth_cpp`)

`sat_synth_cpp` is the solver and post-processor for straight-line (SSA) boolean program synthesis.

It reads Datasets from JSON files with explicit Examples or a first-order Quantified specification, and built-in Datasets selected by the `type` key or by `--dataset`.

For quantified specifications with large or unmaterialized domains, it features a hybrid symbolic CEGIS engine (`SymbolicVerifier`) that couples quantifier-free bit-vector (`QF_BV`) miter checks with on-the-fly basis bitset accumulation, as well as two-tier counterexample-guided post-processing candidate verification.

## Dependencies & Setup

### Linux (Ubuntu / Debian)

```bash
sudo apt-get update
sudo apt-get install -y cmake ninja-build g++-15 libz3-dev
```

(GCC 14+/15+ or Clang 18+/22+ with C++23/26 support is recommended.)

CMake finds the system Z3 and fetches `nlohmann/json`, `cxxopts` and `Catch2` with `FetchContent`. Of Boost only the header-only `dynamic_bitset` is used, so the build fetches just that library and the seven Boost libraries its headers include; a configured build directory stays under 50 MB.

## Build

```bash
cmake --preset release
cmake --build --preset release -j
```

Available presets in `CMakePresets.json`:
- `debug`: `-O0 -g` debug build in `build/debug`
- `debug-sanitize`: AddressSanitizer + UndefinedBehaviorSanitizer build in `build/debug-sanitize`
- `release-with-debug-info`: `-O3 -g -DNDEBUG` build in `build/release-with-debug-info`
- `release`: `-O3 -DNDEBUG` production build in `build/release`

Project targets are compiled with `-Wall -Wextra -Wpedantic` (`-D SAT_SYNTH_ENABLE_WARNINGS=OFF` turns that off).

For local sanitizer validation with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake --preset debug-sanitize
cmake --build --preset debug-sanitize -j2
ctest --test-dir build/debug-sanitize --output-on-failure
```

## Authoring Declarative JSON Datasets

Datasets are declarative JSON files, either built in (`cpp/datasets/*.json`) or passed via `--dataset` as a path ending in `.json`.

A Dataset JSON file either lists explicit `examples` or gives a Quantified specification (`forall` + `inputs` + `outputs`):

```json
{
  "budget": 32,
  "defaults": {
    "excitable": {
      "states": 8
    }
  },
  "params": {
    "state_count": { "path": "excitable.states", "default": 8 }
  },
  "constraints": [
    {
      "check": "state_count >= 3",
      "error": "excitable.states must be at least 3"
    }
  ],
  "let": {
    "bits_per_state": "required_bits(state_count)"
  },
  "num_inputs": "9 * bits_per_state",
  "num_outputs": "bits_per_state",
  "forall": [
    { "var": "states", "tuple": { "size": 9, "range": [0, "state_count"] } }
  ],
  "let_example": {
    "center": "states[0]",
    "next_state": "center == 0 ? (count(states, 1, 1) > 0 ? 1 : 0) : (center == state_count - 1 ? 0 : center + 1)"
  },
  "inputs": [
    "state_bits(states, bits_per_state)"
  ],
  "outputs": [
    "bits(next_state, bits_per_state)"
  ]
}
```

### Schema Reference

- **`defaults`** *(object, optional)*: Default parameter values. `default_dataset_selector(name)` returns them, with `type` and `budget`, as the Dataset JSON that selects the built-in Dataset `name`.
- **`params`** *(object, optional)*: Parameter bindings `{"<name>": {"path": "<dotted.path>" | ["<path1>", ...], "default": <int|bool>}}` resolved against the Dataset JSON that selects this Dataset: the file given to `--dataset`, or the defaults for a built-in name.
- **`constraints`** *(array, optional)*: Static validation rules `{"check": "<expr>", "error": "<message>"}` evaluated before building the dataset.
- **`let`** *(object, optional)*: Static scalar constants evaluated in dependency order before quantification.
- **`num_inputs`** / **`num_outputs`** *(integer or expression string)*: The numbers of Inputs and Outputs.
- **`budget`** *(integer or expression string, optional)*: The default Instruction budget (`16` if absent).
- **`forall`** *(array of domains)*: Quantified variables spanning the input domain:
  - `{"var": "x", "range": ["<start_expr>", "<end_expr>"]}`: Scalar integer in `[start, end - 1]`.
  - `{"var": "x", "values": ["<expr1>", "<expr2>", ...]}`: Scalar integer taking each listed value in order.
  - `{"var": "x", "tuple": {"size": "<size_expr>", "range": ["<start_expr>", "<end_expr>"]}}`: Tuple of `size` integers each in `[start, end - 1]`.
- **`let_example`** *(object, optional)*: Per-assignment intermediate scalar bindings `{"<name>": "<expr>"}` evaluated in dependency order for each assignment of the `forall` variables.
- **`where`** *(expression string, optional)*: Boolean domain filter predicate. Only assignments where `where` evaluates to non-zero are included.
- **`inputs`** / **`outputs`** *(array of expression strings)*: Bit-emitting expressions defining the Inputs and the expected Outputs of each Example (`null` denotes a Don't-care).

The names in `params`, `let`, `forall` and `let_example` are all different, and the domains in `forall` use only `params` and `let`. Any other top-level key is an error. A Dataset JSON that selects a built-in Dataset by `type` holds only `type`, `budget` and the sections that the `path`s of its `params` start with, such as `excitable` for the Dataset above. A file of explicit Examples holds `num_inputs`, `num_outputs`, `budget` and `examples`.

### Supported Expressions & Built-in Functions

- **Variables & Indexing**: Reference scalar variables by identifier (`state_count`, `center`) and index tuple variables with `states[0]`. Literals include integers, `true` (`1`), `false` (`0`), and `null` (don't-care output).
- **Operators** (C-style precedence):
  - Ternary conditional: `cond ? then_expr : else_expr`
  - Logical: `||`, `&&`, `!`
  - Bitwise: `|`, `^`, `&`, `~`, `<<`, `>>`
  - Comparisons: `==`, `!=`, `<`, `<=`, `>`, `>=`
  - Arithmetic: `+`, `-`, `*`, `/` (truncating integer division), `%` (modulo)

  Integers have 64 bits in two's complement. Arithmetic wraps around, `>>` keeps the sign, and a shift by 64 or more (or by a negative count) shifts every bit out. Dividing by zero is an error, and so are an index outside a tuple and a `null` input, but only where the expression is evaluated: `&&`, `||` and `?:` skip what they do not need, and `inputs` and `outputs` are evaluated only where `where` holds. For a Dataset that is not Materialized, the solver looks for such an error before anything else.
- **Built-in Functions**:
  - `required_bits(n)`: Minimum bit width needed to represent states `0 .. n - 1` (`max(1, bit_width(n - 1))`).
  - `popcount(x)`: 64-bit population count of `x`.
  - `count(tuple_var, target[, start_index])`: Count elements in `tuple_var[start_index:]` equal to `target`.
  - `bit(expr)`: Emit a single boolean bit (`expr != 0`).
  - `bits(value, width)`: Emit `width` LSB-first bits `((value >> i) & 1) != 0` for `i in 0 .. width - 1`.
  - `state_bits(tuple_var, width)`: For each element `s` in `tuple_var`, emit `bits(s, width)`.

When the total domain size exceeds `--max-materialized-examples` (default `65536` for solving), `sat_synth_cpp` avoids unrolling all examples into RAM and automatically switches to symbolic QF_BV CEGIS (`SymbolicVerifier`). See [Solver options](#solver-options) for Datasets that are unrolled.

A Dataset that is not Materialized has a few limits, and exceeding them is an error: quantified values lie between 0 and 2^30; `required_bits`, a width, and the start index of `count` do not depend on quantified variables; and both branches of a conditional that emits bits emit the same number of them. The solver starts from sampled assignments, so `where` must hold for some of those.

## Layout

- `sat_synth_cpp.cpp`: thin `main()` entrypoint delegating to `run_cli`.
- `cli.*`: `cxxopts` command-line parsing, `run_cli` orchestration, and user-facing logging.
- `dataset_json.*`: loading a Dataset JSON file and dumping a Dataset.
- `datasets.*`: loader and evaluator for the declarative Dataset files in `cpp/datasets/*.json`.
- `datasets/*.json`: declarative quantified dataset definitions.
- `quantified_specification.hpp`: declarative AST for quantified domains, predicates, and basis seeds.
- `symbolic_verifier.*`: Z3 QF_BV symbolic miter verification, counterexample extraction, and the candidate
  verification oracle (packed simulation first, symbolic proof second).
- `program.*`: program/data model, operator table, lookup tables and their normal form, invariant checks,
  text/BLIF/C++ emission, and packed verifier.
- `lut_expression.*`: lookup tables as logic expressions of their operands (`--lut3-expressions`): the reader and
  a shortest expression for each of the 256 tables.
- `mask.*`: bit-packed example masks.
- `analysis.*`: program analyses shared by scoring and the candidate generators (depths, cones, fanouts,
  transitive fanout, observability masks, ...).
- `assumptions.*`: `--assume` file parsing.
- `encoding.*`: Z3 structure/example encoding, solver construction, and model extraction.
- `solver.*`: solver orchestration, CEGIS, batching, timing, and verification result packaging.
- `postprocess.*`: post-processing options and the beam search.
- `postprocess_canonical.cpp`: canonical program form and program identity.
- `postprocess_score.cpp`: score metrics.
- `postprocess_common.cpp`, `postprocess_generators.cpp`, `postprocess_resynthesis.cpp`: candidate generators
  and their shared infrastructure (see [Post-processing](#post-processing)).
- `sat_synth_codegen.cpp`: C++/CUDA rule generator (see [Generate C++ Rules](#generate-c-rules)).
- `tests/`: modular Catch2 unit and end-to-end CLI integration tests (`integration_tests.cpp`).

## Run

```bash
build/release/sat_synth_cpp --dataset path/to/dataset.json --cegis --cegis-initial-size 1
build/release/sat_synth_cpp --dataset adder --cegis
build/release/sat_synth_cpp --dataset typed-dataset.json --dump-dataset
build/release/sat_synth_cpp --dataset path/to/dataset.json --assume path/to/program.txt
build/release/sat_synth_cpp --dataset path/to/dataset.json --make-smt2
build/release/sat_synth_cpp --dataset path/to/dataset.json --make-dimacs
build/release/sat_synth_cpp --dataset path/to/dataset.json --make-blif
build/release/sat_synth_cpp --dataset path/to/dataset.json --output-blif
build/release/sat_synth_cpp --dataset path/to/dataset.json --post-process --post-process-resynthesis-max-instructions 5
build/release/sat_synth_cpp --dataset path/to/dataset.json --post-process --post-process-score 'program-length;max-output-depth,operator-cost'
build/release/sat_synth_cpp --dataset path/to/dataset.json --post-process --post-process-replace-patience 50
build/release/sat_synth_cpp --dataset path/to/dataset.json --post-process --post-process-plateau-rounds 0 --post-process-beam-width 4
build/release/sat_synth_cpp --dataset adder --budget 2 --lut3
build/release/sat_synth_cpp --dataset path/to/dataset.json -vv
build/release/sat_synth_cpp --dataset path/to/dataset.json --profile
build/release/sat_synth_cpp --list-datasets
```

The emitted program uses the text format:

```text
T0: XOR(I0, I1)
OUT0: T0
```

With `--lut3`, an instruction may also be a lookup table, `T0: LUT3(0x96, I0, I1, I2)`, see [Three-input lookup tables](#three-input-lookup-tables).

### Solver options

The solver looks for a Program within the Instruction budget, which `--budget` overrides.

- **Examples.** Up to 128 Examples go to the solver all at once. With more, it starts from 64 (`--cegis-initial-size`) and gets others only as Counterexamples to the Programs that it proposes, since the time and memory to encode an Example add up and few of them decide. `--cegis` asks for that with any number of Examples. If the Dataset is Materialized, `--cegis=false` or `--do-all` asks for all of them at once, and `--batch-size` for all of them in batches.
- **Constraints.** Among the Programs that differ only in the order of independent Instructions, the solver considers a single one, and it leaves out Programs with an Instruction that nothing reads. Neither changes whether there is a Program: a shorter one still counts, because it can be made longer. With Gates, the constraints halve the time that it takes to find out that there is none. A Program that exists turns up a little sooner on average, though a single search can also take much longer, above all with a budget far above the minimum; then lower `--budget` or try another `--seed`. With them, a Program of Gates that is found is as long as the budget, so lower `--budget` or add `--post-process` to get a short one. `--force-ordered=false` and `--force-useful=false` turn them off, and `--assume` does as well, because the assumed Instructions may be in another order or unread. `--make-smt2` and `--make-dimacs` export the constraints that are on. The windows of [post-processing](#candidate-generators) always have both.
- **Time.** `--timeout SECONDS` ends the search undecided, as does Ctrl-C while the solver runs. The limit does not cover post-processing and the final verification. In post-processing, Ctrl-C while the solver runs ends it with the best Program so far.

The exit status tells the outcomes apart:

| Status | Outcome |
| --- | --- |
| 0 | A Program was found and is correct on every Example. |
| 1 | There is no such Program within the Instruction budget. With `--assume`, there is none that has the assumed Instructions and Outputs, so a complete Program that was assumed is wrong. |
| 2 | An error, such as in the options or in the Dataset, or when the output cannot be written; also if the Program that was found turns out to be wrong, which would be a bug. |
| 3 | Undecided: the search was cut short, by `--timeout`, by Ctrl-C or by a lack of memory. |

A Program appears on stdout only with status 0.

### Assumptions and logs

Assumption files use the same text format. Blank lines and lines starting with `#` are ignored. Use `--assume -` to read assumptions from stdin. An assumption states what an instruction computes, so its operands may come in either order, and a gate may read the same source twice. When the assumptions spell out the whole program (every instruction and every output), the program is checked against the dataset directly, without building a solver query; this is the intended way to verify or post-process an existing program.

Human-readable progress logs go to stderr. By default, the solver prints high-level lifecycle messages. Use `-v`/`--verbose` for detailed solver progress and repeat it, for example `-vv`, for trace-level batch and post-processing round summaries. `--quiet` suppresses these progress logs but does not suppress errors or `--profile`.

`--profile` prints phase timings and counters to stderr. It covers Dataset loading, structure encoding, example packing/encoding, Z3 solve time, model extraction, post-processing (per candidate generator: time, rewrites considered, candidates materialized and accepted, timeouts), packed verification, symbolic verification, and Z3 bit-vector literal cache hits/misses.

## Post-processing

`--post-process` shortens a correct program by local search after model extraction and before text or BLIF emission. It needs no Instruction budget to spare: a typical use is to start from a Reference program.

```bash
build/release/sat_synth_cpp --dataset maze --dump-dataset | python3 build_assumptions.py --dataset maze - --output maze.assume
# --budget is the `length` value from the header of maze.assume
build/release/sat_synth_cpp --dataset maze --budget 62 --assume maze.assume --post-process
```

### Search

Each round derives single-step rewrites (*candidates*) of the programs in the beam, scores them, and moves to the best `--post-process-beam-width` of them (default 1), also when none of them beats the best program found so far. No rewrite makes a program longer, so with the default score such a round is a sideways step onto different programs of the same length, and these steps are what leads out of local optima. When every candidate of a round has been visited before, the search is stuck and goes back to the best candidates that it passed over in earlier rounds. The result is the best program seen. A score phase ends when

- `--post-process-plateau-rounds` consecutive rounds brought no improvement of the score metrics, whether they went back or not (default 32). With `0` there is no limit, but the search does not go back either and ends where it gets stuck, because otherwise it would practically never end,
- `--post-process-beam-rounds` rounds have run (default `0`, no limit), or
- there is nothing left to go back to, which happens only with very small programs.

The search goes back because its path depends on choices that look equally good at first. The Reference program of `gol` is an example: in the fifth round, 30 different groups of four gates can replace the same five gates. Without going back, 9 of them lead to 14 gates and 21 to 15. With it, all of 41 runs ended with 14 gates; they differed in the order of the inputs and rows of the windows, which changes the answers of the solver.

A larger limit helps only some programs: with 500 instead of 32 rounds, `critters` ends with 12 instead of 15 gates and `traffic` with 15 instead of 17, but the others that were tried stay the same and take several times as long.

`--post-process-beam-candidates` caps the candidates kept per generator and beam state, and `--generator-timeout` caps the time each generator spends per beam state.

Generators only guarantee that a candidate is correct on the example basis. For a Materialized Dataset that is every Example. For a Dataset that is not Materialized, the basis is the CEGIS basis plus 4096 sampled Examples, and the search proves candidates with the symbolic verifier best first and only until the beam is full; counterexamples of rejected candidates join the basis.

### Candidate generators

All generators are driven by two analyses of the current program on the example basis (`analysis.hpp`): the value of every source, and its *observability mask*, the examples on which complementing that source changes a cared-for output. A rewrite may change the value of a source wherever it is not observable.

| Generator | Rewrite | Effect |
| --- | --- | --- |
| `substitution` | Reroute every use of an instruction to another existing source (earlier or later) that agrees with it wherever it is observable. | Removes the instruction and everything only it kept alive. Covers merging of equivalent sources, constants, and every algebraic identity whose result already exists (idempotence, absorption, XOR cancellation, ...). |
| `output_select` | Point one output at an earlier source that matches it on the cared-for examples. | Sideways unless the old source dies; makes the old source less observable for later rounds. |
| `replacement` | Recompute one instruction as a different gate over two existing sources. Alternatives are tried in seeded random order; `--post-process-replace-patience` bounds how many are kept per instruction. | Shrinks the program when the old operands die, and otherwise supplies the sideways steps. |
| `resynthesis` | Exact SAT synthesis of a *window* with one instruction less. A window is a group of up to `--post-process-resynthesis-max-instructions` connected instructions of which only the root is read by other instructions. `--post-process-resynthesis-patience` bounds the windows replaced per beam state. | The only generator that rewrites several instructions at once. |

Resynthesis specifies a window by a truth table over the distinct input patterns that occur on the basis, not over all examples: patterns that never occur are free, and a window with a single visible instruction is only constrained where that instruction is observable. Windows whose function provably needs more gates (a count of essential inputs) are skipped without a solver query, and answers are cached by window function for the whole run.

### Score metrics

`--post-process-score` selects lexicographic score metrics; smaller is better. Separate metrics in one phase with commas and phases with semicolons, and prefix a metric with `-` to maximize it. For example `'program-length;max-output-depth,operator-cost'` first minimizes the length and then, starting from that result, the depth with operator cost as a tie-breaker.

| Metric | Value |
| --- | --- |
| `program-length` | Number of instructions. |
| `max-output-depth`, `sum-output-depth`, `output-depth` | Longest path to an output: the maximum, the sum, or the per-output profile in output order. |
| `total-instruction-depth` | Sum of the depths of all instructions. |
| `total-tree-size` | Sum over all instructions of the size of their fully expanded expression tree. |
| `operator-cost`, `xor-count` | Instructions weighted by operator (XOR counts 2, AND/OR 1), or just the number of XORs. |
| `max-output-cone-size`, `sum-output-cone-size`, `output-cone-size` | Instructions in the transitive fan-in of an output: maximum, sum, or per-output profile. |
| `max-fanout`, `sum-fanout`, `fanout`, `one-fanout-count` | Uses of an instruction by instructions and outputs: maximum, sum, the profile sorted from the largest value down, or the number of instructions used exactly once. |
| `independent-pairs` | Pairs of instructions of which neither depends on the other (usually maximized: `-independent-pairs`). |
| `entropy` | Entropy of the pooled instruction values over all examples. |
| `random` | A pseudo-random value that is deterministic for a fixed program and `--seed`; useful as a tie-breaker that diversifies sideways steps. |

Ties between equally scored programs are broken deterministically by the canonical program text.

With the default options `--seed` rarely changes the result: it only orders the replacement alternatives, which matters once `--post-process-replace-patience` truncates them, and samples the basis of symbolically solved datasets. To reach other local optima, add `random` as the last metric and keep the smallest program of several seeds:

```bash
for seed in 0 1 2 3 4 5 6 7; do
  ./build/release/sat_synth_cpp --dataset maze --budget 62 --assume maze.assume \
    --post-process --post-process-score program-length,random --seed "$seed" --quiet > "maze.$seed.txt"
done
```

One such run costs about as much as a default run.

## Three-input lookup tables

`--lut3` changes what an instruction is: a lookup table over three sources instead of a two-input AND, XOR or OR. That is the instruction that a GPU executes (`lop3`) and that AVX-512 has as `vpternlog`, and a program of lookup tables is roughly half as long as one of gates. Without the option, the solver never produces a lookup table and `--assume` refuses a program that contains one.

```text
T0: LUT3(0x96, I0, I1, I2)
T1: LUT3(0xe8, I0, I1, I2)
OUT0: T0
OUT1: T1
```

This is a full adder. The first argument is the table: for the values `a`, `b`, `c` of the three sources, in the order in which they are written, the result is bit `a << 2 | b << 1 | c` of the table, as in `lop3` and `vpternlog`. So `0x96` is the parity of the three sources and `0xe8` their majority. A table that depends on fewer than three sources has the constant `1` in its first slots: `LUT3(0x44, 1, I0, I1)` is `I0 and not I1`.

`--lut3-expressions` writes the table as the operation that it computes instead, the way the [PTX documentation of `lop3`](https://docs.nvidia.com/cuda/parallel-thread-execution/index.html#logic-and-shift-instructions-lop3) describes one. `a`, `b` and `c` are the three sources in the order in which they are written, and the operators are `~`, `&`, `^` and `|` of C. The same full adder:

```text
T0: LUT3(a ^ b ^ c, I0, I1, I2)
T1: LUT3(((a & b) | c) & (a | b), I0, I1, I2)
OUT0: T0
OUT1: T1
```

The table of an expression is that expression over the tables of the operands, `0xF0`, `0xCC` and `0xAA`, so `0x96`, `a ^ b ^ c` and `0xF0 ^ 0xCC ^ 0xAA` are one and the same table. Programs are read with any of these spellings, whether or not the option is given, and with the precedence of C (`a & b | c` is `(a & b) | c`). What is printed is one expression with the fewest two-input operators that the table allows, which is never more than four, and with as few complements as that leaves; it puts parentheses wherever two different operators meet. The two constant tables stay `0x00` and `0xff`.

A result is printed with as few lookup tables as it needs: a table that computes AND, XOR or OR of two sources is written as that gate, and a complement as `XOR(1, x)`. A program in which nothing else occurs is therefore also a program without `--lut3`. `--assume` takes both spellings.

With `--lut3`,

- the solver chooses three sources and a table for every instruction (the [constraints](#solver-options), `--encode-boolean` and `--balanced-select` apply as they do to gates);
- `--post-process` first rewrites the program into lookup tables, one per gate, and then shortens that. `substitution` and `output_select` work as before. `replacement` recomputes an instruction as a table over any one to three existing sources that determine its value wherever it is observable, which also merges an instruction into the instruction that reads it. `resynthesis` synthesizes windows of lookup tables, and its lower bound is halved, since a table connects three sources. Such windows are harder to decide than windows of gates, so `--post-process-resynthesis-max-instructions` defaults to 3 instead of 5;
- a complemented source, a copy and a constant cost nothing as operands of a lookup table, so the canonical form folds them into the tables that read them. A complement stays an instruction only where an output needs it;
- `program-length` counts lookup tables. `operator-cost` counts every table as 1 and `xor-count` counts none of them;
- `--output-blif` writes a table as the rows that it maps to one.

To shorten a Reference program into lookup tables, start from its gates:

```bash
build/release/sat_synth_cpp --dataset gol --budget 28 --assume gol.assume --post-process --lut3
```

This turns the 28 gates of Life over neighbor counts into 6 lookup tables, which is the minimum, in less than a second; the search among gates ends with 14 gates, which fit into 7 to 9 tables. The Reference programs of the other built-in cellular automata, except `cyclic` with its 1,397 gates, take two seconds at most. The result depends on the path of the search more than it does for gates, so it pays off to keep the best of several seeds with `--post-process-score program-length,random`: ten such runs end with 14 instead of 16 tables for `maze` and with 7 instead of 10 for `critters`. The 6 tables for Life are partly luck too, since 7 of the ten runs end with 7.

Windows of four tables, with `--post-process-resynthesis-max-instructions 4`, take about thirty times as long and rarely pay off: `brian-compressed` ends with 6 instead of 7 tables and `excitable` with 15 instead of 16, but Life ends with 7 and `maze` with 18.

Synthesis from scratch is slow beyond a handful of lookup tables (for a Life of seven, between 7 and more than 25 minutes, depending on the seed), so post-processing a Reference program is the way to larger programs.

## Generate C++ Rules

`sat_synth_codegen` verifies an existing program against a supported cellular automaton dataset and emits an inlinable C++/CUDA header operating on whole bit planes:

```bash
cmake --build --preset release --target sat_synth_codegen
build/release/sat_synth_codegen --dataset gol --program path/to/program.txt --name candidate --output candidate.hpp
```

The generator supports Life/GoL, Maze, Brian, Fire, Wire, Excitable, and Cyclic, including their compressed dataset variants, and Fluid, Critters, and Traffic. Use `--states N` for parameterized Excitable or Cyclic programs. Verification uses all materialized examples or the symbolic verifier for larger quantified domains. The output preserves AND/XOR/OR gates and can be evaluated on 32- or 64-bit words; the constant `1` means an all-ones word.

A program with [lookup tables](#three-input-lookup-tables) needs no option here. Each table becomes a call of `lut3<table, Word>`, which the header defines: for CUDA device code it is the `lop3` instruction (two of them for a 64-bit word), and everywhere else a sum of the rows of the table, which is left to the compiler. `--lut3-expressions` spells the tables of the header as above, `lut3<a ^ b ^ c, Word>(...)`, with `a`, `b` and `c` declared as the tables of the operands; the tables themselves do not change.

## Test

```bash
ctest --test-dir build/debug --output-on-failure
```

By default, CTest runs the native Catch2 test suite (`cpp_unit_tests`), which includes unit tests for all modules as well as end-to-end CLI integration tests (`cpp/tests/integration_tests.cpp`).

`build_assumptions.py`, the reference-program builder in the repository root, has its own standard-library tests. They run `sat_synth_cpp` (`$SAT_SYNTH_CPP`, or else the first build under `build/`), so build it first:

```bash
python3 -m unittest test_build_assumptions
```
