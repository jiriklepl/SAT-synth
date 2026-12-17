#!/usr/bin/env python3
"""Build a reference program for a dataset, in the `--assume` format of sat_synth_cpp.

    sat_synth_cpp --dataset life --dump-dataset | build_assumptions.py --dataset life - > life.assume
    build_assumptions.py --dataset cyclic > cyclic.assume

The Examples come from `sat_synth_cpp --dump-dataset`, read from a file or from stdin (`-`). The program is the
hand-written Program of the cellular automaton dataset named by --dataset if that computes every Example, and an exact
DNF otherwise. `excitable` and `cyclic` are not Materialized, so --dump-dataset refuses them: their hand-written
Programs are built from the input layout alone, and only `sat_synth_cpp --assume` checks them.
"""

from __future__ import annotations

import argparse
import functools
import json
import operator
import os
import re
import sys
from collections.abc import Callable, Iterable, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any, NamedTuple, TextIO

IOList = list[bool | None]
Example = dict[str, IOList]


class Dataset(NamedTuple):
    examples: list[Example]
    num_inputs: int
    num_outputs: int
    instruction_budget: int


def read_dump(file: TextIO) -> Dataset:
    """The Dataset in the JSON that `sat_synth_cpp --dump-dataset` writes."""
    data = json.load(file)
    examples = [{"inputs": ex["inputs"], "outputs": ex["outputs"]} for ex in data["examples"]]
    if not examples:
        raise ValueError("Dataset contains no examples")
    return Dataset(examples, int(data["num_inputs"]), int(data["num_outputs"]), int(data["instructions"]))


def _datasets_directory() -> Path:
    env_dir = os.environ.get("SAT_SYNTH_DATASETS_DIR")
    if env_dir:
        candidate = Path(env_dir)
        if candidate.is_dir():
            return candidate
    script_dir = Path(__file__).resolve().parent
    candidates = [
        script_dir / "cpp" / "datasets",
        script_dir / "datasets",
        Path.cwd() / "cpp" / "datasets",
        Path.cwd() / "datasets",
    ]
    for candidate in candidates:
        if candidate.is_dir():
            return candidate
    raise RuntimeError("Could not locate datasets directory")


def available_dataset_names() -> list[str]:
    directory = _datasets_directory()
    return sorted(entry.stem for entry in directory.iterdir() if entry.is_file() and entry.suffix == ".json")


def _load_dataset_json(name: str) -> dict[str, Any]:
    if not name or "/" in name or "\\" in name or ".." in name:
        raise KeyError(f"unknown dataset: {name}")
    path = _datasets_directory() / f"{name}.json"
    if not path.is_file():
        raise KeyError(f"unknown dataset: {name}")
    with path.open("r", encoding="utf-8") as file:
        return json.load(file)


def _required_bits(state_count: int) -> int:
    return max(1, max(0, state_count - 1).bit_length())


@dataclass(frozen=True)
class Source:
    name: str
    idx: int


class ProgramBuilder:
    def __init__(self, num_inputs: int):
        self.num_inputs = num_inputs
        self.instructions: list[str] = []
        self.not_inputs: dict[int, Source] = {}
        self.and_cache: dict[tuple[int, int], Source] = {}
        self.or_cache: dict[tuple[int, int], Source] = {}
        self.xor_cache: dict[tuple[int, int], Source] = {}
        self.false_source: Source | None = None

    def input(self, input_idx: int) -> Source:
        return Source(f"I{input_idx}", input_idx + 1)

    def one(self) -> Source:
        return Source("1", 0)

    def false(self) -> Source:
        if self.false_source is None:
            self.false_source = self._emit("XOR", self.one(), self.one())
        return self.false_source

    def literal(self, input_idx: int, value: bool) -> Source:
        if value:
            return self.input(input_idx)
        if input_idx not in self.not_inputs:
            self.not_inputs[input_idx] = self._emit("XOR", self.one(), self.input(input_idx))
        return self.not_inputs[input_idx]

    # Both take all of `sources` before combining any of them, so that the instructions which produce the operands
    # come first in the program.
    def and_all(self, sources: Iterable[Source]) -> Source:
        return functools.reduce(self.and_, list(sources), self.one())

    def or_all(self, sources: Iterable[Source]) -> Source:
        # Not folded from false(): that would emit the constant false even where nothing needs it.
        items = list(sources)
        return functools.reduce(self.or_, items) if items else self.false()

    def not_(self, source: Source) -> Source:
        if self._is_one(source):
            return self.false()
        if self._is_false(source):
            return self.one()
        if source.name.startswith("I"):
            return self.literal(int(source.name[1:]), False)
        return self._cached_commutative("XOR", self.one(), source, self.xor_cache, same_is_left=False)

    def and_(self, left: Source, right: Source) -> Source:
        if self._is_one(left):
            return right
        if self._is_one(right):
            return left
        if self._is_false(left) or self._is_false(right):
            return self.false()
        return self._cached_commutative("AND", left, right, self.and_cache, same_is_left=True)

    def or_(self, left: Source, right: Source) -> Source:
        if self._is_one(left) or self._is_one(right):
            return self.one()
        if self._is_false(left):
            return right
        if self._is_false(right):
            return left
        return self._cached_commutative("OR", left, right, self.or_cache, same_is_left=True)

    def xor(self, left: Source, right: Source) -> Source:
        if left.idx == right.idx:
            return self.false()
        if self._is_one(left):
            return self.not_(right)
        if self._is_one(right):
            return self.not_(left)
        if self._is_false(left):
            return right
        if self._is_false(right):
            return left
        return self._cached_commutative("XOR", left, right, self.xor_cache, same_is_left=False)

    def program_lines(self, outputs: Sequence[Source]) -> tuple[list[str], int]:
        """The program text with `outputs` as its outputs, and its instruction count."""
        lines = [*self.instructions, *(f"OUT{out_idx}: {source.name}" for out_idx, source in enumerate(outputs))]
        return lines, len(self.instructions)

    @staticmethod
    def _is_one(source: Source) -> bool:
        return source.name == "1"

    def _is_false(self, source: Source) -> bool:
        return self.false_source is not None and source.idx == self.false_source.idx

    def _cached_commutative(
        self,
        op: str,
        left: Source,
        right: Source,
        cache: dict[tuple[int, int], Source],
        *,
        same_is_left: bool,
    ) -> Source:
        if left.idx == right.idx and same_is_left:
            return left
        first, second = sorted((left, right), key=lambda source: source.idx)
        key = (first.idx, second.idx)
        if key not in cache:
            cache[key] = self._emit(op, first, second)
        return cache[key]

    def _emit(self, op: str, left: Source, right: Source) -> Source:
        # Every Operator is commutative. Keep operands in source-index order so that the Reference program
        # satisfies structural constraints.
        first, second = sorted((left, right), key=lambda source: source.idx)
        instr_idx = len(self.instructions)
        self.instructions.append(f"T{instr_idx}: {op}({first.name}, {second.name})")
        return Source(f"T{instr_idx}", self.num_inputs + 1 + instr_idx)


def _input_bits(builder: ProgramBuilder, start: int, width: int) -> list[Source]:
    return [builder.input(start + bit) for bit in range(width)]


def _eq_const(builder: ProgramBuilder, bits: Sequence[Source], value: int) -> Source:
    if value >= (1 << len(bits)):
        return builder.false()
    return builder.and_all(
        bit if value & (1 << bit_idx) else builder.not_(bit)
        for bit_idx, bit in enumerate(bits)
    )


def _eq_any_const(builder: ProgramBuilder, bits: Sequence[Source], values: Iterable[int]) -> Source:
    return builder.or_all(_eq_const(builder, bits, value) for value in values)


def _lt_const(builder: ProgramBuilder, bits: Sequence[Source], value: int) -> Source:
    return _eq_any_const(builder, bits, range(max(0, value)))


def _gt_zero(builder: ProgramBuilder, bits: Sequence[Source]) -> Source:
    return builder.or_all(bits)


def _add_vectors(builder: ProgramBuilder, left: Sequence[Source], right: Sequence[Source]) -> list[Source]:
    width = max(len(left), len(right))
    carry = builder.false()
    result: list[Source] = []
    for bit_idx in range(width):
        a = left[bit_idx] if bit_idx < len(left) else builder.false()
        b = right[bit_idx] if bit_idx < len(right) else builder.false()
        a_xor_b = builder.xor(a, b)
        result.append(builder.xor(a_xor_b, carry))
        carry = builder.or_(builder.and_(a, b), builder.and_(carry, a_xor_b))
    result.append(carry)
    return result


def _sum_vectors(builder: ProgramBuilder, vectors: Sequence[Sequence[Source]]) -> list[Source]:
    terms = [list(vector) for vector in vectors]
    if not terms:
        return [builder.false()]
    while len(terms) > 1:
        next_terms: list[list[Source]] = []
        for idx in range(0, len(terms), 2):
            if idx + 1 < len(terms):
                next_terms.append(_add_vectors(builder, terms[idx], terms[idx + 1]))
            else:
                next_terms.append(terms[idx])
        terms = next_terms
    return terms[0]


def _mux(builder: ProgramBuilder, condition: Source, when_true: Source, when_false: Source) -> Source:
    return builder.or_(builder.and_(condition, when_true), builder.and_(builder.not_(condition), when_false))


def _state_eq(builder: ProgramBuilder, cell_idx: int, bits_per_state: int, value: int) -> Source:
    return _eq_const(builder, _input_bits(builder, cell_idx * bits_per_state, bits_per_state), value)


def _raw_neighbor_count(
    builder: ProgramBuilder,
    *,
    bits_per_state: int,
    cell_count: int,
    counted_state: int,
) -> list[Source]:
    return _sum_vectors(
        builder,
        [[_state_eq(builder, cell_idx, bits_per_state, counted_state)] for cell_idx in range(1, cell_count)]
    )


def _raw_neighbor_any(
    builder: ProgramBuilder,
    *,
    bits_per_state: int,
    cell_count: int,
    counted_state: int,
) -> Source:
    return builder.or_all(
        _state_eq(builder, cell_idx, bits_per_state, counted_state) for cell_idx in range(1, cell_count)
    )


def _compressed_moore_count(builder: ProgramBuilder) -> list[Source]:
    return _sum_vectors(
        builder,
        [
            _input_bits(builder, 0, 2),
            _input_bits(builder, 2, 2),
            _input_bits(builder, 4, 2),
        ],
    )


def _compressed_fire_count(builder: ProgramBuilder) -> list[Source]:
    return _sum_vectors(
        builder,
        [
            _input_bits(builder, 0, 1),
            _input_bits(builder, 1, 2),
            _input_bits(builder, 3, 1),
        ],
    )


def _or_state_terms(
    builder: ProgramBuilder,
    *,
    output_width: int,
    terms: Iterable[tuple[Source, int]],
) -> list[Source]:
    outputs: list[list[Source]] = [[] for _ in range(output_width)]
    for condition, value in terms:
        for bit_idx in range(output_width):
            if value & (1 << bit_idx):
                outputs[bit_idx].append(condition)
    return [builder.or_all(bit_terms) for bit_terms in outputs]


def _life_outputs(builder: ProgramBuilder, center_alive: Source, count_bits: Sequence[Source]) -> list[Source]:
    born = _eq_const(builder, count_bits, 3)
    survives = builder.and_(center_alive, _eq_const(builder, count_bits, 2))
    return [builder.or_(born, survives)]


def _maze_outputs(builder: ProgramBuilder, center_alive: Source, count_bits: Sequence[Source]) -> list[Source]:
    return [builder.or_(_eq_const(builder, count_bits, 3), builder.and_(center_alive, _lt_const(builder, count_bits, 6)))]


def _brian_outputs(builder: ProgramBuilder, center_bits: Sequence[Source], count_bits: Sequence[Source]) -> list[Source]:
    center_dead = _eq_const(builder, center_bits, 0)
    center_alive = _eq_const(builder, center_bits, 1)
    birth = builder.and_(center_dead, _eq_const(builder, count_bits, 2))
    return [birth, center_alive]


def _fire_outputs(builder: ProgramBuilder, center_bits: Sequence[Source], has_fire: Source) -> list[Source]:
    center_tree = _eq_const(builder, center_bits, 1)
    center_fire = _eq_const(builder, center_bits, 2)
    center_ash = _eq_const(builder, center_bits, 3)
    ash_stays = builder.and_(center_ash, has_fire)
    tree_ignites = builder.and_(center_tree, has_fire)
    tree_stays = builder.and_(center_tree, builder.not_(has_fire))
    return [
        builder.or_all([tree_stays, center_fire, ash_stays]),
        builder.or_all([tree_ignites, center_fire, ash_stays]),
    ]


def _wire_outputs(builder: ProgramBuilder, center_bits: Sequence[Source], count_bits: Sequence[Source]) -> list[Source]:
    center_conductor = _eq_const(builder, center_bits, 1)
    center_head = _eq_const(builder, center_bits, 2)
    center_tail = _eq_const(builder, center_bits, 3)
    one_or_two_heads = _eq_any_const(builder, count_bits, [1, 2])
    conductor_stays = builder.and_(center_conductor, builder.not_(one_or_two_heads))
    conductor_heads = builder.and_(center_conductor, one_or_two_heads)
    return [
        builder.or_all([center_head, center_tail, conductor_stays]),
        builder.or_(center_head, conductor_heads),
    ]


def _excitable_outputs(
    builder: ProgramBuilder,
    *,
    center_bits: Sequence[Source],
    has_excited_neighbor: Source,
    state_count: int,
) -> list[Source]:
    terms: list[tuple[Source, int]] = [(builder.and_(_eq_const(builder, center_bits, 0), has_excited_neighbor), 1)]
    terms.extend((_eq_const(builder, center_bits, center), center + 1) for center in range(1, state_count - 1))
    return _or_state_terms(builder, output_width=len(center_bits), terms=terms)


def _cyclic_outputs(
    builder: ProgramBuilder,
    *,
    center_bits: Sequence[Source],
    successor_has_neighbor: Sequence[Source] | Source,
    state_count: int,
) -> list[Source]:
    output_terms: list[list[Source]] = [[] for _ in range(len(center_bits))]
    for center in range(state_count):
        successor = (center + 1) % state_count
        center_match = _eq_const(builder, center_bits, center)
        has_neighbor = (
            successor_has_neighbor[center]
            if isinstance(successor_has_neighbor, list)
            else successor_has_neighbor
        )
        selected_bits = [
            _mux(
                builder,
                has_neighbor,
                builder.one() if successor & (1 << bit_idx) else builder.false(),
                center_bits[bit_idx],
            )
            for bit_idx in range(len(center_bits))
        ]
        for bit_idx, selected in enumerate(selected_bits):
            output_terms[bit_idx].append(builder.and_(center_match, selected))
    return [builder.or_all(terms) for terms in output_terms]


def _fluid_outputs(builder: ProgramBuilder, up: Source, down: Source, left: Source, right: Source) -> list[Source]:
    # A head-on collision is the only event: one axis carries both of its particles and the other axis none.
    # It complements all four particles, and without it every particle passes through.
    axes_differ = builder.xor(up, left)
    axis_half_full = builder.or_(builder.xor(up, down), builder.xor(left, right))
    collision = builder.and_(axes_differ, builder.not_(axis_half_full))
    return [builder.xor(particle, collision) for particle in (up, down, left, right)]


def _critters_outputs(builder: ProgramBuilder, cells: Sequence[Source]) -> list[Source]:
    # The block is two diagonal pairs, (0, 3) and (1, 2); rotating it by 180 degrees swaps the cells of each pair.
    pairs = [(0, 3), (1, 2)]
    one_alive = [builder.xor(cells[first], cells[second]) for first, second in pairs]
    both_alive = [builder.and_(cells[first], cells[second]) for first, second in pairs]
    # The alive count is 2 * (pairs with both alive) + (pairs with one alive); its bit 1 is set for counts 2 and 3.
    odd = builder.xor(one_alive[0], one_alive[1])
    two_or_three = builder.xor(builder.xor(both_alive[0], both_alive[1]), builder.and_(one_alive[0], one_alive[1]))
    three = builder.and_(two_or_three, odd)
    two = builder.xor(two_or_three, three)
    toggle = builder.not_(two)

    change: dict[int, Source] = {}
    for pair, differs in zip(pairs, one_alive, strict=True):
        # With three alive, a cell takes the value of its partner, which changes it only if the two differ.
        pair_change = builder.xor(builder.and_(three, differs), toggle)
        change.update(dict.fromkeys(pair, pair_change))
    return [builder.xor(cell, change[idx]) for idx, cell in enumerate(cells)]


def _traffic_outputs(
    builder: ProgramBuilder,
    phase: Source,
    previous: Sequence[Source],
    center: Sequence[Source],
    following: Sequence[Source],
) -> list[Source]:
    # A state is two bits, one per kind of car, and never both: the dataset has no example with such a state.
    # The phase picks the kind that moves in this sub-step; the bit of the other kind is copied.
    other_phase = builder.not_(phase)

    def moving(state: Sequence[Source]) -> Source:
        return _mux(builder, phase, state[1], state[0])

    def empty(state: Sequence[Source]) -> Source:
        return builder.not_(builder.or_(state[0], state[1]))

    leaves = builder.and_(moving(center), empty(following))
    arrives = builder.and_(empty(center), moving(previous))
    change = builder.or_(leaves, arrives)
    return [
        builder.xor(center[0], builder.and_(other_phase, change)),
        builder.xor(center[1], builder.and_(phase, change)),
    ]


class _HandWrittenProgram(NamedTuple):
    num_inputs: int
    num_outputs: int
    lines: list[str]
    length: int


_Shape = tuple[int, int]


class _HandWritten(NamedTuple):
    """How to build the hand-written Program of a cellular automaton dataset."""

    # The Outputs of the Program, from the builder and the number of states per cell (0 if the Dataset has none).
    outputs: Callable[[ProgramBuilder, int], list[Source]]
    # The Input and Output counts, or for a Dataset with a state count, the function of that count that gives them.
    shape: _Shape | Callable[[int], _Shape]
    # Whether --dump-dataset gives the Examples of the Dataset with its default state count.
    materialized: bool = True

    @property
    def takes_state_count(self) -> bool:
        return callable(self.shape)

    def build(self, state_count: int) -> _HandWrittenProgram:
        num_inputs, num_outputs = self.shape(state_count) if callable(self.shape) else self.shape
        builder = ProgramBuilder(num_inputs)
        return _HandWrittenProgram(num_inputs, num_outputs, *builder.program_lines(self.outputs(builder, state_count)))


def _raw_shape(state_count: int) -> _Shape:
    bits = _required_bits(state_count)
    return 9 * bits, bits


def _compressed_shape(state_count: int) -> _Shape:
    bits = _required_bits(state_count)
    return bits + 6, bits


def _life(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    neighbors = _raw_neighbor_count(builder, bits_per_state=1, cell_count=9, counted_state=1)
    return _life_outputs(builder, builder.input(0), neighbors)


def _life_compressed(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _life_outputs(builder, builder.input(6), _compressed_moore_count(builder))


def _maze(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    neighbors = _raw_neighbor_count(builder, bits_per_state=1, cell_count=9, counted_state=1)
    return _maze_outputs(builder, builder.input(0), neighbors)


def _maze_compressed(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _maze_outputs(builder, builder.input(6), _compressed_moore_count(builder))


def _brian(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    neighbors = _raw_neighbor_count(builder, bits_per_state=2, cell_count=9, counted_state=1)
    return _brian_outputs(builder, _input_bits(builder, 0, 2), neighbors)


def _brian_compressed(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _brian_outputs(builder, _input_bits(builder, 6, 2), _compressed_moore_count(builder))


def _fire(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    neighbors = _raw_neighbor_any(builder, bits_per_state=2, cell_count=5, counted_state=2)
    return _fire_outputs(builder, _input_bits(builder, 0, 2), neighbors)


def _fire_compressed(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _fire_outputs(builder, _input_bits(builder, 4, 2), _gt_zero(builder, _compressed_fire_count(builder)))


def _wire(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    neighbors = _raw_neighbor_count(builder, bits_per_state=2, cell_count=9, counted_state=2)
    return _wire_outputs(builder, _input_bits(builder, 0, 2), neighbors)


def _wire_compressed(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _wire_outputs(builder, _input_bits(builder, 6, 2), _compressed_moore_count(builder))


def _excitable(builder: ProgramBuilder, state_count: int) -> list[Source]:
    bits = _required_bits(state_count)
    return _excitable_outputs(
        builder,
        center_bits=_input_bits(builder, 0, bits),
        has_excited_neighbor=_raw_neighbor_any(builder, bits_per_state=bits, cell_count=9, counted_state=1),
        state_count=state_count,
    )


def _excitable_compressed(builder: ProgramBuilder, state_count: int) -> list[Source]:
    return _excitable_outputs(
        builder,
        center_bits=_input_bits(builder, 6, _required_bits(state_count)),
        has_excited_neighbor=_gt_zero(builder, _compressed_moore_count(builder)),
        state_count=state_count,
    )


def _cyclic(builder: ProgramBuilder, state_count: int) -> list[Source]:
    bits = _required_bits(state_count)
    has_successor = [
        _raw_neighbor_any(builder, bits_per_state=bits, cell_count=9, counted_state=(center + 1) % state_count)
        for center in range(state_count)
    ]
    return _cyclic_outputs(
        builder,
        center_bits=_input_bits(builder, 0, bits),
        successor_has_neighbor=has_successor,
        state_count=state_count,
    )


def _cyclic_compressed(builder: ProgramBuilder, state_count: int) -> list[Source]:
    return _cyclic_outputs(
        builder,
        center_bits=_input_bits(builder, 6, _required_bits(state_count)),
        successor_has_neighbor=_gt_zero(builder, _compressed_moore_count(builder)),
        state_count=state_count,
    )


def _fluid(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    # Each neighbor contributes the one particle that heads into the cell; inputs are four bits per neighbor.
    up, down, left, right = (builder.input(4 * cell + bit) for cell, bit in ((1, 0), (0, 1), (3, 2), (2, 3)))
    return _fluid_outputs(builder, up, down, left, right)


def _critters(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _critters_outputs(builder, _input_bits(builder, 0, 4))


def _traffic(builder: ProgramBuilder, _state_count: int) -> list[Source]:
    return _traffic_outputs(
        builder,
        builder.input(0),
        _input_bits(builder, 1, 2),
        _input_bits(builder, 3, 2),
        _input_bits(builder, 5, 2),
    )


# The cellular automaton datasets that have a hand-written Program. Every other Dataset gets an exact DNF.
_HAND_WRITTEN: dict[str, _HandWritten] = {
    "gol": _HandWritten(_life_compressed, (7, 1)),
    "life": _HandWritten(_life, (9, 1)),
    "life-compressed": _HandWritten(_life_compressed, (7, 1)),
    "maze": _HandWritten(_maze, (9, 1)),
    "maze-compressed": _HandWritten(_maze_compressed, (7, 1)),
    "brian": _HandWritten(_brian, (18, 2)),
    "brian-compressed": _HandWritten(_brian_compressed, (8, 2)),
    "fire": _HandWritten(_fire, (10, 2)),
    "fire-compressed": _HandWritten(_fire_compressed, (6, 2)),
    "wire": _HandWritten(_wire, (18, 2)),
    "wire-compressed": _HandWritten(_wire_compressed, (8, 2)),
    "excitable": _HandWritten(_excitable, _raw_shape, materialized=False),
    "excitable-compressed": _HandWritten(_excitable_compressed, _compressed_shape),
    "cyclic": _HandWritten(_cyclic, _raw_shape, materialized=False),
    "cyclic-compressed": _HandWritten(_cyclic_compressed, _compressed_shape),
    "fluid": _HandWritten(_fluid, (16, 4)),
    "critters": _HandWritten(_critters, (4, 4)),
    "traffic": _HandWritten(_traffic, (7, 2)),
}

# The Datasets whose hand-written Program depends on the number of states per cell, `<name>.states` in their JSON.
_STATE_COUNT_DATASETS = sorted(name for name, hand_written in _HAND_WRITTEN.items() if hand_written.takes_state_count)

# The Datasets too large for --dump-dataset, whose hand-written Programs are built without their Examples.
NOT_MATERIALIZED = frozenset(name for name, hand_written in _HAND_WRITTEN.items() if not hand_written.materialized)


def _default_state_count(dataset_name: str) -> int:
    return int(_load_dataset_json(dataset_name)["defaults"][dataset_name]["states"])


def _state_count(dataset_name: str, states: int | None) -> int:
    """`states`, or else the default number of states per cell of the Dataset.

    Raises ValueError with the error of the Dataset's JSON if the count breaks one of its constraints."""
    state_count = _default_state_count(dataset_name) if states is None else states
    for constraint in _load_dataset_json(dataset_name).get("constraints", []):
        minimum = re.fullmatch(r"state_count >= (\d+)", constraint["check"])
        if minimum is None:
            raise ValueError(f"cannot check the constraint {constraint['check']!r} of {dataset_name}")
        if state_count < int(minimum[1]):
            raise ValueError(constraint["error"])
    return state_count


_GATE_OPERATORS = {"AND": operator.and_, "OR": operator.or_, "XOR": operator.xor}


def _computes(lines: Sequence[str], by_input: dict[tuple[bool, ...], IOList]) -> bool:
    """Whether the program gets every Example right that has an Output value which is not a Don't-care.

    The program runs on all Examples at once: bit t of a word is the value on the t-th Example."""
    examples = list(by_input.items())

    def word(bits: Iterable[bool]) -> int:
        return int("".join("1" if bit else "0" for bit in bits)[::-1] or "0", 2)

    num_inputs = len(examples[0][0]) if examples else 0
    values = {"1": word(True for _ in examples)}
    values.update({f"I{idx}": word(inputs[idx] for inputs, _ in examples) for idx in range(num_inputs)})
    for line in lines:
        lhs, rhs = line.split(": ", 1)
        if lhs.startswith("OUT"):
            out_idx = int(lhs[3:])
            expected = word(outputs[out_idx] is True for _, outputs in examples)
            cares = word(outputs[out_idx] is not None for _, outputs in examples)
            if (values[rhs] ^ expected) & cares:
                return False
            continue
        op, operands = rhs.split("(", 1)
        left, right = operands.rstrip(")").split(", ")
        values[lhs] = _GATE_OPERATORS[op](values[left], values[right])
    return True


def _check_examples(examples: list[Example], num_inputs: int, num_outputs: int) -> dict[tuple[bool, ...], IOList]:
    by_input: dict[tuple[bool, ...], IOList] = {}
    for ex in examples:
        inputs = ex["inputs"]
        outputs = ex["outputs"]
        if len(inputs) != num_inputs or len(outputs) != num_outputs:
            raise ValueError("Example length does not match declared input/output sizes")
        if any(value is None for value in inputs):
            raise ValueError("Cannot build a reference program from examples with unset inputs")

        key = tuple(bool(value) for value in inputs)
        normalized_outputs: IOList = [None if value is None else bool(value) for value in outputs]
        previous = by_input.get(key)
        if previous is None:
            by_input[key] = normalized_outputs
            continue
        for out_idx, (old, new) in enumerate(zip(previous, normalized_outputs, strict=True)):
            if old is not None and new is not None and old != new:
                raise ValueError(f"Conflicting outputs for duplicate input {key} at OUT{out_idx}")
        # A duplicate can only fill in don't-cares.
        by_input[key] = [new if old is None else old for old, new in zip(previous, normalized_outputs, strict=True)]
    return by_input


class _ReferenceProgram(NamedTuple):
    lines: list[str]
    length: int
    # Why the circuit strategy built an exact DNF; None if it used the hand-written Program, or for the dnf strategy.
    fallback: str | None


def build_reference_program(
    examples: list[Example],
    num_inputs: int,
    num_outputs: int,
    *,
    dataset_name: str | None = None,
    strategy: str = "circuit",
    states: int | None = None,
) -> tuple[list[str], int]:
    """A Reference program for the Examples, as `--assume` lines, and its Length.

    With the circuit strategy, the program is the hand-written Program of `dataset_name` if that computes every
    Example, with `states` states per cell where the Dataset has a state count. Otherwise it is an exact DNF."""
    program = _build_reference_program(
        examples, num_inputs, num_outputs, dataset_name=dataset_name, strategy=strategy, states=states
    )
    return program.lines, program.length


def _build_reference_program(
    examples: list[Example],
    num_inputs: int,
    num_outputs: int,
    *,
    dataset_name: str | None,
    strategy: str,
    states: int | None,
) -> _ReferenceProgram:
    if strategy not in {"circuit", "dnf"}:
        raise ValueError(f"Unknown strategy: {strategy}")
    by_input = _check_examples(examples, num_inputs, num_outputs)
    fallback = None
    if strategy == "circuit":
        hand_written = _HAND_WRITTEN.get(dataset_name) if dataset_name is not None else None
        if dataset_name is None:
            fallback = "--dataset is not given"
        elif hand_written is None:
            fallback = f"{dataset_name} has no hand-written program"
        else:
            state_count = _state_count(dataset_name, states) if hand_written.takes_state_count else 0
            program = hand_written.build(state_count)
            described = f"the hand-written program of {dataset_name}"
            if hand_written.takes_state_count:
                described += f" with {state_count} states per cell"
            if (program.num_inputs, program.num_outputs) != (num_inputs, num_outputs):
                fallback = (
                    f"{described} has {program.num_inputs} inputs and {program.num_outputs} outputs, and the "
                    f"examples {num_inputs} and {num_outputs}"
                )
            elif not _computes(program.lines, by_input):
                fallback = f"{described} gets an example wrong"
            else:
                return _ReferenceProgram(program.lines, program.length, None)
            if hand_written.takes_state_count and states is None:
                fallback += "; give --states if the dump has another number of states per cell"

    builder = ProgramBuilder(num_inputs)
    minterm_cache: dict[tuple[bool, ...], Source] = {}

    def minterm(inputs: tuple[bool, ...]) -> Source:
        if inputs not in minterm_cache:
            minterm_cache[inputs] = builder.and_all(builder.literal(idx, value) for idx, value in enumerate(inputs))
        return minterm_cache[inputs]

    output_sources: list[Source] = []
    for out_idx in range(num_outputs):
        true_terms = [
            minterm(inputs)
            for inputs, outputs in sorted(by_input.items())
            if outputs[out_idx] is True
        ]
        output_sources.append(builder.or_all(true_terms))
    return _ReferenceProgram(*builder.program_lines(output_sources), fallback)


def _read_dump_argument(path: str) -> Dataset:
    if path == "-":
        return read_dump(sys.stdin)
    with Path(path).open("r", encoding="utf-8") as file:
        return read_dump(file)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "dump",
        nargs="?",
        default=None,
        help="JSON of sat_synth_cpp --dump-dataset, or - to read it from stdin; excitable and cyclic take none",
    )
    parser.add_argument(
        "--dataset",
        choices=available_dataset_names(),
        default=None,
        help="Dataset the dump comes from, which selects its hand-written program; without it, the program is an exact DNF",
    )
    parser.add_argument(
        "--states",
        type=int,
        default=None,
        help="States per cell of excitable, cyclic and their compressed variants (default: the dataset's)",
    )
    parser.add_argument("--instructions", type=int, default=None, help="Instruction budget to report in the header")
    parser.add_argument("--strategy", choices=["circuit", "dnf"], default="circuit", help="Use the hand-written program of --dataset when it computes every example, otherwise fall back to exact DNF")
    parser.add_argument("--output", type=str, default=None, help="Write the reference program to this file instead of stdout")
    parser.add_argument("--max-generated-instructions", type=int, default=20000, help="Abort if the length of the reference program exceeds this")
    args = parser.parse_args()

    if args.states is not None:
        if args.dataset not in _STATE_COUNT_DATASETS:
            parser.error(f"--states applies only to {', '.join(_STATE_COUNT_DATASETS)}")
        try:
            _state_count(args.dataset, args.states)
        except ValueError as error:
            parser.error(f"argument --states: {error}")
    if args.dump is None:
        if args.dataset not in NOT_MATERIALIZED:
            parser.error("give the JSON of sat_synth_cpp --dump-dataset, or - to read it from stdin")
        if args.strategy == "dnf":
            parser.error(f"{args.dataset} is not materialized, so there are no examples to build a DNF from")
        hand_written = _HAND_WRITTEN[args.dataset].build(_state_count(args.dataset, args.states))
        program = _ReferenceProgram(hand_written.lines, hand_written.length, None)
        num_inputs, num_outputs = hand_written.num_inputs, hand_written.num_outputs
        instruction_budget = int(_load_dataset_json(args.dataset)["instructions"])
        examples_note = "not checked, as the dataset is not materialized; sat_synth_cpp --assume checks them"
    else:
        dataset = _read_dump_argument(args.dump)
        program = _build_reference_program(
            dataset.examples,
            dataset.num_inputs,
            dataset.num_outputs,
            dataset_name=args.dataset,
            strategy=args.strategy,
            states=args.states,
        )
        num_inputs, num_outputs = dataset.num_inputs, dataset.num_outputs
        instruction_budget = dataset.instruction_budget
        examples_note = str(len(dataset.examples))
    lines, length = program.lines, program.length
    if args.instructions is not None:
        instruction_budget = args.instructions
    if length > args.max_generated_instructions:
        raise SystemExit(
            f"The reference program has length {length}, more than "
            f"--max-generated-instructions={args.max_generated_instructions}"
        )

    output_lines = [
        f"# dataset: {args.dataset or ('stdin' if args.dump == '-' else args.dump)}",
        f"# examples: {examples_note}",
        f"# inputs: {num_inputs}",
        f"# outputs: {num_outputs}",
        f"# strategy: {args.strategy}",
    ]
    if program.fallback is not None:
        output_lines.append(f"# fallback: exact DNF, as {program.fallback}")
    output_lines.append(f"# required-instructions: {length}")
    instructions = f"--instructions {length} " if instruction_budget != length else ""
    hand_written_used = args.strategy == "circuit" and program.fallback is None
    if hand_written_used and args.states is not None and args.states != _default_state_count(args.dataset):
        # --dataset selects the default state count, so the Dataset with this one needs a Dataset JSON of its own.
        selector = json.dumps({"type": args.dataset, args.dataset: {"states": args.states}})
        output_lines.append(
            f"# run with: --config DATASET.json {instructions}--assume <this-file>, where DATASET.json is {selector}"
        )
    else:
        output_lines.append(f"# run with: {instructions}--assume <this-file>")
    output_lines.extend(lines)

    output = "\n".join(output_lines) + "\n"
    if args.output:
        Path(args.output).write_text(output, encoding="utf-8")
    else:
        print(output, end="")


if __name__ == "__main__":
    main()
