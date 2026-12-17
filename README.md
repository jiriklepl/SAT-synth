# Synthesising Logic Programs with z3

This repository synthesizes and optimizes straight-line (SSA-style) boolean logic programs using Z3 (`sat_synth_cpp`).

The solver and post-processor are documented in [`cpp/README.md`](cpp/README.md).

## Datasets & CLI

Built-in declarative datasets are located in `cpp/datasets/*.json` and can be selected via `--dataset`:

- Built-ins: `adder`, `gol`, `gol1`, `gol2`, `sloppy-adder`, `sloppy-adder3`, `life`, `life-compressed`, `maze`, `maze-compressed`, `brian`, `brian-compressed`, `fire`, `fire-compressed`, `wire`, `wire-compressed`, `excitable`, `excitable-compressed`, `cyclic`, `cyclic-compressed`, `fluid`, `critters`, and `traffic`.
- Custom: pass a JSON path via `--config` (see [`cpp/README.md`](cpp/README.md) for the declarative quantified JSON schema).

Schema options:
- Built-in Dataset selected by `type`, with parameters:
  - GoL: `{ "type": "gol", "instructions": 14, "gol": { "left_range": 4, "center_range": 3, "right_range": 4, "include_alive": true } }`
  - Adder: `{ "type": "adder", "num_inputs": 4, "instructions": 6 }`
- Explicit examples: `{ "num_inputs": N, "num_outputs": M, "instructions": K, "examples": [{"inputs": [..], "outputs": [..]}, ...] }`
- Quantified specification: `{ "forall": [...], "let_row": [...], "where": "...", "inputs": ..., "outputs": ... }`

## Building & Running (`sat_synth_cpp`)

```bash
# Build the C++ release binary
cmake --preset release
cmake --build --preset release -j

# Solve built-in adder dataset with CEGIS
./build/release/sat_synth_cpp --dataset adder --cegis

# Solve incrementally with batches of 16 examples
./build/release/sat_synth_cpp --dataset gol --batch-size 16

# Use a custom Dataset and override its Instruction budget
./build/release/sat_synth_cpp --config path/to/dataset.json --instructions 12

# Shorten the synthesized program by local search (see cpp/README.md, "Post-processing")
./build/release/sat_synth_cpp --dataset gol --post-process

# Run native Catch2 unit & integration tests
ctest --test-dir build/release --output-on-failure
```

## Building Reference Programs (`build_assumptions.py`)

`build_assumptions.py` builds a Reference program for a Dataset. It reads the Dataset's Examples from `sat_synth_cpp --dump-dataset`, from a file or from stdin (`-`), and needs only the Python standard library:

```bash
./build/release/sat_synth_cpp --dataset life-compressed --dump-dataset > /tmp/life-compressed.json
python3 build_assumptions.py --dataset life-compressed /tmp/life-compressed.json --output /tmp/life-compressed.assume
./build/release/sat_synth_cpp --dataset life-compressed --instructions 28 --assume /tmp/life-compressed.assume --post-process
```

`build_assumptions.py` emits a complete program in the `--assume` file format accepted by `sat_synth_cpp`. A complete assumed program is checked against the dataset directly, without a solver query, so this is also the way to verify or post-process a program you already have.
The default `circuit` strategy uses the hand-written Program of the cellular automaton dataset named by `--dataset` if it computes every Example, and falls back to exact DNF otherwise. Use `--strategy dnf` to force the exact DNF built from the Examples. When the `circuit` strategy builds a DNF, the `fallback` line of the header says why. If the header reports `required-instructions`, pass that value with `--instructions` when it differs from the dataset default.
`excitable` and `cyclic` are not Materialized, so `--dump-dataset` refuses them; `python3 build_assumptions.py --dataset cyclic` builds their hand-written Programs without a dump, and `sat_synth_cpp --assume` checks them symbolically. `--states` sets the number of states per cell of these two and of their compressed variants, at least the minimum that their Dataset JSON sets. `--dataset` selects the default number, so for any other the `run with` line of the header gives the Dataset JSON to pass with `--config` instead.

## Lower Bounds (`minimality/`)

[`minimality/`](minimality/) holds a separate CNF encoder for the opposite question, whether a program is the smallest one, and the results for `gol`: 6 LUT3 are minimal, and at least 10 gates are needed against the 14 known. See [`minimality/README.md`](minimality/README.md).
