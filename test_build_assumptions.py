#!/usr/bin/env python3
"""Tests for build_assumptions.py; run with `python3 -m unittest test_build_assumptions`.

The Datasets come from `sat_synth_cpp --dump-dataset`, and `sat_synth_cpp --assume` checks the Reference programs, so
sat_synth_cpp must be built first. The tests use $SAT_SYNTH_CPP, or else the first build under build/ that exists.
"""

import functools
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from build_assumptions import NOT_MATERIALIZED, build_reference_program, read_dump

_ROOT = Path(__file__).resolve().parent
_SCRIPT = _ROOT / "build_assumptions.py"


@functools.cache
def _sat_synth_cpp() -> Path:
    if env := os.environ.get("SAT_SYNTH_CPP"):
        return Path(env)
    for preset in ("release", "debug", "release-with-debug-info", "debug-sanitize"):
        candidate = _ROOT / "build" / preset / "sat_synth_cpp"
        if candidate.is_file():
            return candidate
    raise RuntimeError("build sat_synth_cpp first (cmake --build --preset release), or set SAT_SYNTH_CPP")


def _run(command: list[str | Path], stdin: str | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(part) for part in command], input=stdin, capture_output=True, text=True, check=False)


@functools.cache
def _run_dump(name: str) -> subprocess.CompletedProcess[str]:
    return _run([_sat_synth_cpp(), "--dataset", name, "--dump-dataset", "--quiet"])


def _dump(name: str) -> str:
    """The text of `sat_synth_cpp --dataset NAME --dump-dataset`."""
    result = _run_dump(name)
    if result.returncode != 0:
        raise AssertionError(f"--dump-dataset failed for {name}: {result.stderr}")
    return result.stdout


def _header(program: str, key: str) -> str | None:
    """The value of the header line `# KEY: VALUE` of the program, or None if it has none."""
    prefix = f"# {key}: "
    return next((line.removeprefix(prefix) for line in program.splitlines() if line.startswith(prefix)), None)


def _length(program: str) -> int:
    return int(_header(program, "length"))


def _eval_program_lines(lines: list[str], inputs: list[bool], num_outputs: int) -> list[bool]:
    values: dict[str, bool] = {"1": True}
    values.update({f"I{idx}": value for idx, value in enumerate(inputs)})
    outputs: list[bool | None] = [None] * num_outputs

    for line in lines:
        if not line or line.startswith("#"):
            continue
        lhs, rhs = [part.strip() for part in line.split(":", 1)]
        if lhs.startswith("OUT"):
            outputs[int(lhs[3:])] = values[rhs]
            continue

        op, args_part = rhs.split("(", 1)
        left_name, right_name = [arg.strip() for arg in args_part.rstrip(")").split(",", 1)]
        left = values[left_name]
        right = values[right_name]
        if op == "AND":
            values[lhs] = left and right
        elif op == "OR":
            values[lhs] = left or right
        elif op == "XOR":
            values[lhs] = left != right
        else:
            raise AssertionError(f"Unexpected operator: {op}")

    if any(output is None for output in outputs):
        raise AssertionError("Missing Output in the program")
    return [bool(output) for output in outputs]


class ReferenceProgramTests(unittest.TestCase):
    def build(self, *args: str, stdin: str | None = None) -> str:
        result = _run([sys.executable, _SCRIPT, *args], stdin=stdin)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def assert_passes_assume(self, program: str, dataset_args: list[str]) -> None:
        """`sat_synth_cpp --assume` checks the program on every Example of the Dataset."""
        with tempfile.NamedTemporaryFile("w", suffix=".assume") as file:
            file.write(program)
            file.flush()
            result = _run([
                _sat_synth_cpp(), *dataset_args, "--budget", str(_length(program)),
                "--assume", file.name, "--quiet",
            ])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_reads_the_dump_from_a_file(self) -> None:
        with tempfile.NamedTemporaryFile("w", suffix=".json") as dump:
            dump.write(_dump("life-compressed"))
            dump.flush()
            program = self.build("--dataset", "life-compressed", dump.name)
        self.assertLess(_length(program), 100)
        self.assert_passes_assume(program, ["--dataset", "life-compressed"])

    def test_reads_the_dump_from_stdin(self) -> None:
        program = self.build("--dataset", "traffic", "-", stdin=_dump("traffic"))
        self.assert_passes_assume(program, ["--dataset", "traffic"])

    def test_hand_written_cellular_automaton_programs_pass_assume(self) -> None:
        for name in [
            "gol",
            "life",
            "life-compressed",
            "maze",
            "maze-compressed",
            "brian",
            "brian-compressed",
            "fire",
            "fire-compressed",
            "wire",
            "wire-compressed",
            "excitable",
            "excitable-compressed",
            "cyclic",
            "cyclic-compressed",
            "fluid",
            "critters",
            "traffic",
        ]:
            with self.subTest(name=name):
                if name in NOT_MATERIALIZED:
                    program = self.build("--dataset", name)
                else:
                    program = self.build("--dataset", name, "-", stdin=_dump(name))
                self.assertIsNone(_header(program, "fallback"))
                self.assert_passes_assume(program, ["--dataset", name])

    def test_states_sets_the_state_count_of_the_hand_written_program(self) -> None:
        for name in ["excitable", "cyclic"]:
            with self.subTest(name=name), tempfile.NamedTemporaryFile("w", suffix=".json") as dataset_file:
                json.dump({"type": name, name: {"states": 3}}, dataset_file)
                dataset_file.flush()
                dump = _run([_sat_synth_cpp(), "--dataset", dataset_file.name, "--dump-dataset", "--quiet"]).stdout
                program = self.build("--dataset", name, "--states", "3", "-", stdin=dump)
                # An exact DNF of these 19683 Examples would be far longer.
                self.assertLessEqual(_length(program), 100)
                self.assert_passes_assume(program, ["--dataset", dataset_file.name])

    def test_states_below_the_minimum_of_the_dataset_are_refused(self) -> None:
        for name, states, error in [
            ("cyclic", "1", "cyclic.states must be at least 2"),
            ("excitable", "2", "excitable.states must be at least 3"),
            ("cyclic-compressed", "1", "cyclic-compressed.states must be at least 2"),
            ("excitable-compressed", "2", "excitable-compressed.states must be at least 3"),
        ]:
            with self.subTest(name=name):
                result = _run([sys.executable, _SCRIPT, "--dataset", name, "--states", states, "-"], stdin="")
                self.assertEqual(result.returncode, 2)
                self.assertIn(f"error: argument --states: {error}", result.stderr)

    def test_a_state_count_other_than_the_default_runs_with_a_matching_dataset_file(self) -> None:
        for name in ["excitable", "cyclic"]:
            with self.subTest(name=name), tempfile.NamedTemporaryFile("w", suffix=".json") as dataset_file:
                program = self.build("--dataset", name, "--states", "3")
                run_with = _header(program, "run with")
                self.assertRegex(run_with, r"^--dataset DATASET\.json (--budget \d+ )?--assume <this-file>, ")
                dataset_json = json.loads(run_with.split(", where DATASET.json is ", 1)[1])
                self.assertEqual(dataset_json, {"type": name, name: {"states": 3}})
                json.dump(dataset_json, dataset_file)
                dataset_file.flush()
                self.assert_passes_assume(program, ["--dataset", dataset_file.name])

    def test_a_dump_with_another_state_count_and_no_states_gets_a_dnf_that_says_why(self) -> None:
        with tempfile.NamedTemporaryFile("w", suffix=".json") as dataset_file:
            json.dump({"type": "excitable-compressed", "excitable-compressed": {"states": 5}}, dataset_file)
            dataset_file.flush()
            dump = _run([_sat_synth_cpp(), "--dataset", dataset_file.name, "--dump-dataset", "--quiet"]).stdout
            program = self.build("--dataset", "excitable-compressed", "-", stdin=dump)
            self.assertEqual(
                _header(program, "fallback"),
                "exact DNF, as the hand-written program of excitable-compressed with 8 states per cell gets an example "
                "wrong; give --states if the dump has another number of states per cell",
            )
            self.assert_passes_assume(program, ["--dataset", dataset_file.name])

    def test_a_dataset_without_a_hand_written_program_gets_a_dnf(self) -> None:
        program = self.build("--dataset", "adder", "-", stdin=_dump("adder"))
        self.assertEqual(_header(program, "fallback"), "exact DNF, as adder has no hand-written program")
        self.assert_passes_assume(program, ["--dataset", "adder"])

    def test_the_hand_written_program_of_a_dataset_is_not_used_for_the_examples_of_another(self) -> None:
        program = self.build("--dataset", "life", "-", stdin=_dump("maze"))
        self.assertEqual(_header(program, "fallback"),
                         "exact DNF, as the hand-written program of life gets an example wrong")
        self.assert_passes_assume(program, ["--dataset", "maze"])

    def test_strategy_dnf_passes_assume(self) -> None:
        program = self.build("--dataset", "life-compressed", "--strategy", "dnf", "-", stdin=_dump("life-compressed"))
        self.assertGreater(_length(program), 28)
        self.assert_passes_assume(program, ["--dataset", "life-compressed"])

    def test_help_says_that_the_output_is_a_reference_program(self) -> None:
        usage = " ".join(self.build("--help").split())
        self.assertIn("Build a reference program for a dataset", usage)
        self.assertIn("--output OUTPUT Write the reference program to this file instead of stdout", usage)
        self.assertNotIn("assumption", usage.replace("build_assumptions.py", ""))

    def test_help_calls_the_gates_strategy_a_hand_written_program(self) -> None:
        usage = " ".join(self.build("--help").split())
        self.assertIn("--strategy {gates,dnf} Use the hand-written program of --dataset when it computes every "
                      "example", usage)
        self.assertNotIn("gate network", usage)

    def test_the_gates_strategy_is_the_default_and_says_so_in_the_header(self) -> None:
        dump = _dump("traffic")
        program = self.build("--dataset", "traffic", "-", stdin=dump)
        self.assertEqual(_header(program, "strategy"), "gates")
        self.assertEqual(self.build("--dataset", "traffic", "--strategy", "gates", "-", stdin=dump), program)

    def test_the_length_header_is_the_length_of_the_program(self) -> None:
        program = self.build("--dataset", "traffic", "-", stdin=_dump("traffic"))
        length = sum(1 for line in program.splitlines() if line.startswith("T"))
        self.assertEqual(_length(program), length)
        for old_key in ("budget", "required-instructions"):
            self.assertIsNone(_header(program, old_key))

    def test_the_run_with_line_gives_the_budget_only_where_it_differs_from_the_given_one(self) -> None:
        dump = _dump("traffic")
        length = _length(self.build("--dataset", "traffic", "-", stdin=dump))
        same = self.build("--dataset", "traffic", "--budget", str(length), "-", stdin=dump)
        self.assertEqual(_header(same, "run with"), "--assume <this-file>")
        other = self.build("--dataset", "traffic", "--budget", str(length + 1), "-", stdin=dump)
        self.assertEqual(_header(other, "run with"), f"--budget {length} --assume <this-file>")

    def test_a_program_longer_than_the_limit_is_refused_with_its_length(self) -> None:
        result = _run([sys.executable, _SCRIPT, "--dataset", "adder", "--max-length", "1", "-"], stdin=_dump("adder"))
        self.assertNotEqual(result.returncode, 0)
        self.assertRegex(result.stderr, r"The reference program has length \d+, more than --max-length=1")

    def test_the_removed_flags_and_the_circuit_strategy_are_refused(self) -> None:
        for args in (["--instructions", "5"], ["--max-generated-instructions", "5"], ["--strategy", "circuit"]):
            with self.subTest(args=args):
                result = _run([sys.executable, _SCRIPT, "--dataset", "adder", *args, "-"], stdin=_dump("adder"))
                self.assertEqual(result.returncode, 2)
                self.assertIn("error:", result.stderr)

    def test_the_header_says_that_the_examples_of_a_dataset_that_is_not_materialized_are_not_checked(self) -> None:
        program = self.build("--dataset", "excitable")
        self.assertIn(
            "# examples: not checked, as the dataset is not materialized; sat_synth_cpp --assume checks them\n", program
        )

    def test_only_datasets_that_are_not_materialized_go_without_a_dump(self) -> None:
        for args in (["--dataset", "life"], ["--dataset", "excitable", "--strategy", "dnf"]):
            with self.subTest(args=args):
                result = _run([sys.executable, _SCRIPT, *args])
                self.assertEqual(result.returncode, 2)
                self.assertIn("error:", result.stderr)

    def test_every_dataset_is_dumped_or_has_a_hand_written_program_that_needs_no_dump(self) -> None:
        names = _run([_sat_synth_cpp(), "--list-datasets"]).stdout.split()
        self.assertIn("life", names)
        for name in names:
            with self.subTest(name=name):
                result = _run_dump(name)
                self.assertEqual(result.returncode != 0, name in NOT_MATERIALIZED, result.stderr)


class BuildReferenceProgramTests(unittest.TestCase):
    def test_dnf_matches_examples(self) -> None:
        examples = [
            {"inputs": [False, False], "outputs": [False]},
            {"inputs": [False, True], "outputs": [True]},
            {"inputs": [True, False], "outputs": [True]},
            {"inputs": [True, True], "outputs": [False]},
        ]
        lines, length = build_reference_program(examples, 2, 1)

        self.assertGreater(length, 0)
        for ex in examples:
            self.assertEqual(_eval_program_lines(lines, ex["inputs"], 1), ex["outputs"])

    def test_falls_back_to_dnf_when_the_hand_written_program_gets_an_example_wrong(self) -> None:
        dataset = read_dump(io.StringIO(_dump("life-compressed")))
        flipped = [dict(ex) for ex in dataset.examples]
        flipped[0] = {"inputs": flipped[0]["inputs"], "outputs": [not flipped[0]["outputs"][0]]}
        _, hand_written_length = build_reference_program(
            dataset.examples, dataset.num_inputs, dataset.num_outputs, dataset_name="life-compressed"
        )
        lines, length = build_reference_program(
            flipped, dataset.num_inputs, dataset.num_outputs, dataset_name="life-compressed"
        )

        self.assertGreater(length, hand_written_length)
        for ex in flipped:
            self.assertEqual(_eval_program_lines(lines, ex["inputs"], 1), ex["outputs"])

    def test_rejects_removed_auto_and_circuit_strategies(self) -> None:
        for strategy in ("auto", "circuit"):
            with self.subTest(strategy=strategy), self.assertRaisesRegex(ValueError, f"Unknown strategy: {strategy}"):
                build_reference_program([], 0, 0, strategy=strategy)

    def test_rejects_examples_with_unset_inputs(self) -> None:
        with self.assertRaisesRegex(ValueError, "Cannot build a reference program from examples with unset inputs"):
            build_reference_program([{"inputs": [None], "outputs": [True]}], 1, 1)


def _bits(value: int, width: int) -> list[bool]:
    return [(value & (1 << bit)) != 0 for bit in range(width)]


def _state_bits(states: list[int], width: int) -> list[bool]:
    result: list[bool] = []
    for state in states:
        result.extend(_bits(state, width))
    return result


def _outputs_by_input(name: str) -> dict[tuple[bool, ...], list[bool | None]]:
    return {tuple(ex["inputs"]): ex["outputs"] for ex in read_dump(io.StringIO(_dump(name))).examples}


class InputLayoutTests(unittest.TestCase):
    """The hand-written Programs read the Inputs in the layout that these Examples pin down."""

    def test_life_raw_birth_rule(self) -> None:
        by_input = _outputs_by_input("life")

        states = [0, 1, 1, 1, 0, 0, 0, 0, 0]
        self.assertEqual(by_input[tuple(_state_bits(states, 1))], [True])

    def test_life_compressed_birth_rule(self) -> None:
        by_input = _outputs_by_input("life-compressed")

        self.assertEqual(len(by_input), 96)
        self.assertEqual(by_input[tuple(_bits(1, 2) + _bits(1, 2) + _bits(1, 2) + [False])], [True])

    def test_fire_spread_and_ash_rules(self) -> None:
        by_input = _outputs_by_input("fire")

        tree_with_fire_neighbor = [1, 2, 0, 0, 0]
        ash_without_fire_neighbor = [3, 0, 0, 0, 0]

        self.assertEqual(by_input[tuple(_state_bits(tree_with_fire_neighbor, 2))], _bits(2, 2))
        self.assertEqual(by_input[tuple(_state_bits(ash_without_fire_neighbor, 2))], _bits(0, 2))

    def test_fire_compressed_spread_and_ash_rules(self) -> None:
        by_input = _outputs_by_input("fire-compressed")

        self.assertEqual(len(by_input), 48)
        self.assertEqual(by_input[tuple(_bits(1, 1) + _bits(0, 2) + _bits(0, 1) + _bits(1, 2))], _bits(2, 2))
        self.assertEqual(by_input[tuple(_bits(0, 1) + _bits(0, 2) + _bits(0, 1) + _bits(3, 2))], _bits(0, 2))

    def test_wire_compressed_head_count_rule(self) -> None:
        by_input = _outputs_by_input("wire-compressed")

        self.assertEqual(by_input[tuple(_bits(1, 2) + _bits(0, 2) + _bits(1, 2) + _bits(1, 2))], _bits(2, 2))
        self.assertEqual(by_input[tuple(_bits(1, 2) + _bits(1, 2) + _bits(1, 2) + _bits(1, 2))], _bits(1, 2))

    def test_excitable_and_cyclic_compressed_predicates(self) -> None:
        excitable_by_input = _outputs_by_input("excitable-compressed")
        cyclic_by_input = _outputs_by_input("cyclic-compressed")

        self.assertEqual(len(excitable_by_input), 384)
        self.assertEqual(excitable_by_input[tuple(_bits(1, 2) + _bits(0, 2) + _bits(0, 2) + _bits(0, 3))], _bits(1, 3))

        self.assertEqual(len(cyclic_by_input), 1536)
        self.assertEqual(cyclic_by_input[tuple(_bits(1, 2) + _bits(0, 2) + _bits(0, 2) + _bits(31, 5))], _bits(0, 5))

    def test_critters_block_rules(self) -> None:
        by_input = _outputs_by_input("critters")

        self.assertEqual(by_input[(True, True, False, False)], [True, True, False, False])
        self.assertEqual(by_input[(True, True, True, False)], [True, False, False, False])

    def test_traffic_right_moving_substep(self) -> None:
        by_input = _outputs_by_input("traffic")

        right_phase = False
        right_car = 1
        empty = 0

        incoming_right_car = [right_phase, *_state_bits([right_car, empty, empty], 2)]
        leaving_right_car = [right_phase, *_state_bits([empty, right_car, empty], 2)]

        self.assertEqual(by_input[tuple(incoming_right_car)], _bits(right_car, 2))
        self.assertEqual(by_input[tuple(leaving_right_car)], _bits(empty, 2))


if __name__ == "__main__":
    unittest.main()
