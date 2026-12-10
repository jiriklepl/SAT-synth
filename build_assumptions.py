#!/usr/bin/env python3

from __future__ import annotations

import argparse
import functools
import json
import operator
import os
import random
from collections.abc import Callable, Iterable, Sequence
from copy import deepcopy
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, NamedTuple

IOList = list[bool | None]
Example = dict[str, IOList]

DEFAULT_PROGRAM_LENGTH = 16
DEFAULT_MAX_MATERIALIZED_EXAMPLES = 65536
DEFAULT_BASIS_SIZE = 64


class Dataset(NamedTuple):
    examples: list[Example]
    num_inputs: int
    num_outputs: int
    instructions: int
    # False if `examples` is only a sampled basis of a domain too large to enumerate.
    fully_materialized: bool
    domain_size: int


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


def load_dataset_spec(name: str) -> dict[str, Any]:
    if not name or "/" in name or "\\" in name or ".." in name:
        raise KeyError(f"unknown dataset: {name}")
    path = _datasets_directory() / f"{name}.json"
    if not path.is_file():
        raise KeyError(f"unknown dataset: {name}")
    with path.open("r", encoding="utf-8") as file:
        return json.load(file)


def default_dataset_config(name: str) -> dict[str, Any]:
    spec = load_dataset_spec(name)
    cfg = deepcopy(spec.get("defaults", {}))
    cfg["type"] = name
    cfg["instructions"] = spec.get("instructions", DEFAULT_PROGRAM_LENGTH)
    return cfg


def _required_bits(state_count: int) -> int:
    return max(1, max(0, state_count - 1).bit_length())


def _c_div(lhs: int, rhs: int) -> int:
    if rhs == 0:
        raise ValueError("Division by zero in dataset expression")
    quotient = abs(lhs) // abs(rhs)
    return -quotient if (lhs < 0) ^ (rhs < 0) else quotient


def _c_mod(lhs: int, rhs: int) -> int:
    if rhs == 0:
        raise ValueError("Modulo by zero in dataset expression")
    return lhs - _c_div(lhs, rhs) * rhs


@dataclass
class _EvalEnv:
    scalars: dict[str, int] = field(default_factory=dict)
    tuples: dict[str, list[int]] = field(default_factory=dict)

    def copy(self) -> _EvalEnv:
        return _EvalEnv(
            scalars=dict(self.scalars),
            tuples={name: list(values) for name, values in self.tuples.items()},
        )


class _ExprNode:
    def eval_scalar(self, env: _EvalEnv) -> int:
        raise TypeError("Bit-list expression cannot be evaluated as a scalar")

    def emit_bits(self, env: _EvalEnv, out: IOList) -> None:
        out.append(self.eval_scalar(env) != 0)


@dataclass(frozen=True)
class _LiteralExpr(_ExprNode):
    value: int

    def eval_scalar(self, env: _EvalEnv) -> int:
        return self.value


class _NullExpr(_ExprNode):
    def eval_scalar(self, env: _EvalEnv) -> int:
        raise ValueError("null cannot be evaluated as a scalar")

    def emit_bits(self, env: _EvalEnv, out: IOList) -> None:
        out.append(None)


@dataclass(frozen=True)
class _ScalarVarExpr(_ExprNode):
    name: str

    def eval_scalar(self, env: _EvalEnv) -> int:
        return env.scalars[self.name]


@dataclass(frozen=True)
class _TupleIndexExpr(_ExprNode):
    tuple_name: str
    index: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        idx = self.index.eval_scalar(env)
        tup = env.tuples[self.tuple_name]
        if idx < 0 or idx >= len(tup):
            raise IndexError("Tuple index out of bounds")
        return tup[idx]


_UNARY_OPERATORS: dict[str, Callable[[int], int]] = {
    "!": lambda val: int(val == 0),
    "-": operator.neg,
    "~": operator.invert,
}

# `&&` and `||` are not in the table: they evaluate their right operand only when it decides the result.
_BINARY_OPERATORS: dict[str, Callable[[int, int], int]] = {
    "+": operator.add,
    "-": operator.sub,
    "*": operator.mul,
    "/": _c_div,
    "%": _c_mod,
    "<<": operator.lshift,
    ">>": operator.rshift,
    "<": lambda lhs, rhs: int(lhs < rhs),
    "<=": lambda lhs, rhs: int(lhs <= rhs),
    ">": lambda lhs, rhs: int(lhs > rhs),
    ">=": lambda lhs, rhs: int(lhs >= rhs),
    "==": lambda lhs, rhs: int(lhs == rhs),
    "!=": lambda lhs, rhs: int(lhs != rhs),
    "&": operator.and_,
    "^": operator.xor,
    "|": operator.or_,
}


@dataclass(frozen=True)
class _UnaryExpr(_ExprNode):
    op: str
    operand: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        return _UNARY_OPERATORS[self.op](self.operand.eval_scalar(env))


@dataclass(frozen=True)
class _BinaryExpr(_ExprNode):
    op: str
    left: _ExprNode
    right: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        if self.op == "&&":
            return int(self.left.eval_scalar(env) != 0 and self.right.eval_scalar(env) != 0)
        if self.op == "||":
            return int(self.left.eval_scalar(env) != 0 or self.right.eval_scalar(env) != 0)
        return _BINARY_OPERATORS[self.op](self.left.eval_scalar(env), self.right.eval_scalar(env))


@dataclass(frozen=True)
class _TernaryExpr(_ExprNode):
    cond: _ExprNode
    then_expr: _ExprNode
    else_expr: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        return self.then_expr.eval_scalar(env) if self.cond.eval_scalar(env) != 0 else self.else_expr.eval_scalar(env)

    def emit_bits(self, env: _EvalEnv, out: IOList) -> None:
        if self.cond.eval_scalar(env) != 0:
            self.then_expr.emit_bits(env, out)
        else:
            self.else_expr.emit_bits(env, out)


@dataclass(frozen=True)
class _RequiredBitsExpr(_ExprNode):
    arg: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        return _required_bits(self.arg.eval_scalar(env))


@dataclass(frozen=True)
class _PopcountExpr(_ExprNode):
    arg: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        val = self.arg.eval_scalar(env) & 0xFFFFFFFFFFFFFFFF
        return val.bit_count()


@dataclass(frozen=True)
class _CountExpr(_ExprNode):
    tuple_name: str
    target: _ExprNode
    start_index: _ExprNode | None = None

    def eval_scalar(self, env: _EvalEnv) -> int:
        tup = env.tuples[self.tuple_name]
        target_val = self.target.eval_scalar(env)
        start = max(0, self.start_index.eval_scalar(env)) if self.start_index is not None else 0
        return sum(1 for item in tup[start:] if item == target_val)


@dataclass(frozen=True)
class _BitExpr(_ExprNode):
    arg: _ExprNode

    def eval_scalar(self, env: _EvalEnv) -> int:
        return int(self.arg.eval_scalar(env) != 0)

    def emit_bits(self, env: _EvalEnv, out: IOList) -> None:
        out.append(self.arg.eval_scalar(env) != 0)


def _push_bits(out: IOList, value: int, width: int) -> None:
    if width < 0:
        raise ValueError("bits() width must be non-negative")
    for bit in range(width):
        out.append(((value >> bit) & 1) != 0)


@dataclass(frozen=True)
class _BitsExpr(_ExprNode):
    value: _ExprNode
    width: _ExprNode

    def emit_bits(self, env: _EvalEnv, out: IOList) -> None:
        _push_bits(out, self.value.eval_scalar(env), self.width.eval_scalar(env))


@dataclass(frozen=True)
class _StateBitsExpr(_ExprNode):
    tuple_name: str
    width: _ExprNode

    def emit_bits(self, env: _EvalEnv, out: IOList) -> None:
        w = self.width.eval_scalar(env)
        for state in env.tuples[self.tuple_name]:
            _push_bits(out, state, w)


# The binary operators with the precedence of C, from the loosest level to the tightest, as `kBinaryTokens` in
# cpp/datasets.cpp. Each operator comes with a longer token that must not match it (`|` is not the start of `||`).
_BINARY_LEVELS: list[list[tuple[str, str]]] = [
    [("||", "")],
    [("&&", "")],
    [("|", "||")],
    [("^", "")],
    [("&", "&&")],
    [("==", ""), ("!=", "")],
    [("<=", ""), (">=", ""), ("<", "<<"), (">", ">>")],
    [("<<", ""), (">>", "")],
    [("+", ""), ("-", "")],
    [("*", ""), ("/", ""), ("%", "")],
]

# The built-in functions of one scalar argument.
_SCALAR_FUNCTIONS: dict[str, Callable[[_ExprNode], _ExprNode]] = {
    "required_bits": _RequiredBitsExpr,
    "popcount": _PopcountExpr,
    "bit": _BitExpr,
}


class _ExprParser:
    def __init__(
        self,
        source: str,
        resolve_var: Callable[[str], str],
        resolve_tuple: Callable[[str], str],
    ) -> None:
        self._source = source
        self._pos = 0
        self._resolve_var = resolve_var
        self._resolve_tuple = resolve_tuple

    def parse(self) -> _ExprNode:
        result = self._parse_ternary()
        self._skip_ws()
        if self._pos != len(self._source):
            raise ValueError(f"Unexpected trailing characters in expression: {self._source}")
        return result

    def _skip_ws(self) -> None:
        while self._pos < len(self._source) and self._source[self._pos].isspace():
            self._pos += 1

    def _match(self, token: str, longer: str = "") -> bool:
        self._skip_ws()
        if longer and self._source.startswith(longer, self._pos):
            return False
        if self._source.startswith(token, self._pos):
            self._pos += len(token)
            return True
        return False

    def _expect(self, token: str) -> None:
        if not self._match(token):
            raise ValueError(f"Expected '{token}' in expression: {self._source}")

    def _parse_identifier(self) -> str:
        self._skip_ws()
        start = self._pos
        while self._pos < len(self._source) and (
            self._source[self._pos].isalnum() or self._source[self._pos] == "_"
        ):
            self._pos += 1
        if self._pos == start:
            raise ValueError(f"Expected identifier in expression: {self._source}")
        return self._source[start : self._pos]

    def _parse_ternary(self) -> _ExprNode:
        expr = self._parse_binary(0)
        if self._match("?"):
            then_expr = self._parse_ternary()
            self._expect(":")
            else_expr = self._parse_ternary()
            return _TernaryExpr(expr, then_expr, else_expr)
        return expr

    def _match_binary(self, level: int) -> str | None:
        return next((op for op, longer in _BINARY_LEVELS[level] if self._match(op, longer)), None)

    # A left-associative chain of the binary operators of `level` over operands of the tighter levels.
    def _parse_binary(self, level: int) -> _ExprNode:
        if level == len(_BINARY_LEVELS):
            return self._parse_unary()
        lhs = self._parse_binary(level + 1)
        while (op := self._match_binary(level)) is not None:
            lhs = _BinaryExpr(op, lhs, self._parse_binary(level + 1))
        return lhs

    def _parse_unary(self) -> _ExprNode:
        if self._match("!", "!="):
            return _UnaryExpr("!", self._parse_unary())
        if self._match("-"):
            return _UnaryExpr("-", self._parse_unary())
        if self._match("+"):
            return self._parse_unary()
        if self._match("~"):
            return _UnaryExpr("~", self._parse_unary())
        return self._parse_primary()

    def _parse_primary(self) -> _ExprNode:
        self._skip_ws()
        if self._match("("):
            inner = self._parse_ternary()
            self._expect(")")
            return inner
        if self._pos < len(self._source) and self._source[self._pos].isdigit():
            start = self._pos
            while self._pos < len(self._source) and self._source[self._pos].isdigit():
                self._pos += 1
            return _LiteralExpr(int(self._source[start : self._pos]))

        ident = self._parse_identifier()
        if ident == "true":
            return _LiteralExpr(1)
        if ident == "false":
            return _LiteralExpr(0)
        if ident == "null":
            return _NullExpr()

        if self._match("("):
            if ident in _SCALAR_FUNCTIONS:
                arg = self._parse_ternary()
                self._expect(")")
                return _SCALAR_FUNCTIONS[ident](arg)
            if ident == "bits":
                val = self._parse_ternary()
                self._expect(",")
                width = self._parse_ternary()
                self._expect(")")
                return _BitsExpr(val, width)
            if ident == "state_bits":
                tuple_name = self._parse_identifier()
                self._expect(",")
                width = self._parse_ternary()
                self._expect(")")
                return _StateBitsExpr(self._resolve_tuple(tuple_name), width)
            if ident == "count":
                tuple_name = self._parse_identifier()
                self._expect(",")
                target = self._parse_ternary()
                start_index: _ExprNode | None = None
                if self._match(","):
                    start_index = self._parse_ternary()
                self._expect(")")
                return _CountExpr(self._resolve_tuple(tuple_name), target, start_index)
            raise ValueError(f"Unknown function '{ident}' in dataset expression")

        if self._match("["):
            idx = self._parse_ternary()
            self._expect("]")
            return _TupleIndexExpr(self._resolve_tuple(ident), idx)

        return _ScalarVarExpr(self._resolve_var(ident))


def _lookup_dotted_path(cfg: dict[str, Any], dotted_path: str) -> Any:
    curr: Any = cfg
    for key in dotted_path.split("."):
        if not isinstance(curr, dict) or key not in curr or curr[key] is None:
            return None
        curr = curr[key]
    return curr


def _read_param_value(runtime_cfg: dict[str, Any], param_def: dict[str, Any]) -> int:
    default_val = param_def["default"]
    found = None
    path_spec = param_def.get("path")
    if isinstance(path_spec, str):
        found = _lookup_dotted_path(runtime_cfg, path_spec)
    elif isinstance(path_spec, list):
        for candidate in path_spec:
            found = _lookup_dotted_path(runtime_cfg, str(candidate))
            if found is not None:
                break
    target = default_val if found is None else found
    if isinstance(default_val, bool):
        return 1 if bool(target) else 0
    return int(target)


@dataclass(frozen=True)
class _RangeQuantifier:
    var: str
    start: int
    end: int


@dataclass(frozen=True)
class _ValuesQuantifier:
    var: str
    values: list[int]


@dataclass(frozen=True)
class _TupleQuantifier:
    var: str
    size: int
    start: int
    end: int


_Quantifier = _RangeQuantifier | _ValuesQuantifier | _TupleQuantifier


@dataclass
class _CompiledDatasetSpec:
    env: _EvalEnv
    num_inputs: int
    num_outputs: int
    instructions: int
    domain_size: int
    quantifiers: list[_Quantifier]
    row_lets: list[tuple[str, _ExprNode]]
    where: _ExprNode | None
    inputs: list[_ExprNode]
    outputs: list[_ExprNode]

    def evaluate_point(self, scratch: _EvalEnv) -> Example | None:
        for name, ast in self.row_lets:
            scratch.scalars[name] = ast.eval_scalar(scratch)
        if self.where is not None and self.where.eval_scalar(scratch) == 0:
            return None
        in_bits: IOList = []
        for ast in self.inputs:
            ast.emit_bits(scratch, in_bits)
        out_bits: IOList = []
        for ast in self.outputs:
            ast.emit_bits(scratch, out_bits)
        if len(in_bits) != self.num_inputs or len(out_bits) != self.num_outputs:
            raise ValueError("Example length does not match declared input/output sizes")
        if any(bit is None for bit in in_bits):
            raise ValueError("input values cannot be null")
        return {
            "inputs": [bool(bit) for bit in in_bits],
            "outputs": [None if bit is None else bool(bit) for bit in out_bits],
        }


def _compile_dataset_spec(spec: dict[str, Any], runtime_cfg: dict[str, Any]) -> _CompiledDatasetSpec:
    env = _EvalEnv()
    for name, param_def in spec.get("params", {}).items():
        env.scalars[name] = _read_param_value(runtime_cfg, param_def)

    raw_static_lets: dict[str, str] = {
        name: expr if isinstance(expr, str) else json.dumps(expr)
        for name, expr in spec.get("let", {}).items()
    }
    compiling_static: set[str] = set()

    def disallow_tuple(t: str) -> str:
        raise ValueError(f"Tuple variable '{t}' is not available in static context")

    def resolve_static_var(name: str) -> str:
        if name in env.scalars:
            return name
        if name in raw_static_lets:
            if name in compiling_static:
                raise ValueError(f"Cyclic let definition for variable: {name}")
            compiling_static.add(name)
            ast = _ExprParser(raw_static_lets[name], resolve_static_var, disallow_tuple).parse()
            env.scalars[name] = ast.eval_scalar(env)
            compiling_static.remove(name)
            return name
        raise ValueError(f"Unknown variable in static dataset expression: {name}")

    for name in raw_static_lets:
        resolve_static_var(name)

    def eval_static_expr(node: Any) -> int:
        if isinstance(node, bool):
            return 1 if node else 0
        if isinstance(node, int):
            return node
        if isinstance(node, str):
            return _ExprParser(node, resolve_static_var, disallow_tuple).parse().eval_scalar(env)
        raise ValueError("Expected integer, boolean, or expression string in dataset config")

    for constraint in spec.get("constraints", []):
        if eval_static_expr(constraint["check"]) == 0:
            raise ValueError(str(constraint["error"]))

    num_inputs = eval_static_expr(spec["num_inputs"])
    num_outputs = eval_static_expr(spec["num_outputs"])
    default_instructions = (
        eval_static_expr(spec["instructions"]) if "instructions" in spec else DEFAULT_PROGRAM_LENGTH
    )
    instructions = (
        eval_static_expr(runtime_cfg["instructions"])
        if "instructions" in runtime_cfg and runtime_cfg["instructions"] is not None
        else default_instructions
    )

    quantifiers: list[_Quantifier] = []
    domain_size = 1
    for q_json in spec.get("forall", []):
        var_name = str(q_json["var"])
        if "range" in q_json:
            start = eval_static_expr(q_json["range"][0])
            end = eval_static_expr(q_json["range"][1])
            env.scalars[var_name] = start
            quantifiers.append(_RangeQuantifier(var_name, start, end))
            domain_size *= max(0, end - start)
        elif "values" in q_json:
            values = [eval_static_expr(v) for v in q_json["values"]]
            env.scalars[var_name] = values[0] if values else 0
            quantifiers.append(_ValuesQuantifier(var_name, values))
            domain_size *= len(values)
        elif "tuple" in q_json:
            tuple_spec = q_json["tuple"]
            size = eval_static_expr(tuple_spec["size"])
            start = eval_static_expr(tuple_spec["range"][0])
            end = eval_static_expr(tuple_spec["range"][1])
            env.tuples[var_name] = [start] * size
            quantifiers.append(_TupleQuantifier(var_name, size, start, end))
            domain_size *= max(0, end - start) ** size
        else:
            raise ValueError(f"Unsupported quantifier specification for variable: {var_name}")

    if "sample_section" in spec:
        section = str(spec["sample_section"])
        section_cfg = runtime_cfg.get(section)
        if isinstance(section_cfg, dict) and "max_examples" in section_cfg and section_cfg["max_examples"] is not None:
            max_examples = int(section_cfg["max_examples"])
            if max_examples < domain_size:
                if max_examples <= 0:
                    raise ValueError(f"{section}.max_examples must be positive")
                raise ValueError(f"{section}.max_examples sampling is not supported")

    raw_row_lets: dict[str, str] = {
        name: expr if isinstance(expr, str) else json.dumps(expr)
        for name, expr in spec.get("let_row", {}).items()
    }
    compiling_row: set[str] = set()
    row_lets: list[tuple[str, _ExprNode]] = []

    def resolve_tuple_var(name: str) -> str:
        if name in env.tuples:
            return name
        raise ValueError(f"Unknown tuple variable in dataset expression: {name}")

    def resolve_row_var(name: str) -> str:
        if name in env.scalars:
            return name
        if name in raw_row_lets:
            if name in compiling_row:
                raise ValueError(f"Cyclic let_row definition for variable: {name}")
            compiling_row.add(name)
            ast = _ExprParser(raw_row_lets[name], resolve_row_var, resolve_tuple_var).parse()
            env.scalars[name] = 0
            row_lets.append((name, ast))
            compiling_row.remove(name)
            return name
        raise ValueError(f"Unknown variable in dataset expression: {name}")

    for name in raw_row_lets:
        resolve_row_var(name)

    def compile_row_expr(node: Any) -> _ExprNode:
        text = node if isinstance(node, str) else json.dumps(node)
        return _ExprParser(text, resolve_row_var, resolve_tuple_var).parse()

    where_expr = compile_row_expr(spec["where"]) if "where" in spec else None
    input_exprs = [compile_row_expr(item) for item in spec["inputs"]]
    output_exprs = [compile_row_expr(item) for item in spec["outputs"]]

    return _CompiledDatasetSpec(
        env=env,
        num_inputs=num_inputs,
        num_outputs=num_outputs,
        instructions=instructions,
        domain_size=domain_size,
        quantifiers=quantifiers,
        row_lets=row_lets,
        where=where_expr,
        inputs=input_exprs,
        outputs=output_exprs,
    )


def _for_each_point(spec: _CompiledDatasetSpec, scratch: _EvalEnv, visit: Callable[[_EvalEnv], None]) -> None:
    def run(q_idx: int) -> None:
        if q_idx == len(spec.quantifiers):
            visit(scratch)
            return
        q = spec.quantifiers[q_idx]
        if isinstance(q, _RangeQuantifier):
            for val in range(q.start, q.end):
                scratch.scalars[q.var] = val
                run(q_idx + 1)
        elif isinstance(q, _ValuesQuantifier):
            for val in q.values:
                scratch.scalars[q.var] = val
                run(q_idx + 1)
        else:
            tup = scratch.tuples[q.var]

            def fill(cell: int) -> None:
                if cell == q.size:
                    run(q_idx + 1)
                    return
                for val in range(q.start, q.end):
                    tup[cell] = val
                    fill(cell + 1)

            fill(0)

    run(0)


def _assign_corner(spec: _CompiledDatasetSpec, env: _EvalEnv, high: bool) -> None:
    for q in spec.quantifiers:
        if isinstance(q, _RangeQuantifier):
            env.scalars[q.var] = max(q.start, q.end - 1) if high else q.start
        elif isinstance(q, _ValuesQuantifier):
            if q.values:
                env.scalars[q.var] = q.values[-1] if high else q.values[0]
        else:
            val = max(q.start, q.end - 1) if high else q.start
            env.tuples[q.var] = [val] * q.size


def _seed_basis(spec: _CompiledDatasetSpec, count: int = DEFAULT_BASIS_SIZE, seed: int = 0) -> list[Example]:
    basis: list[Example] = []
    seen: set[tuple[bool | None, ...]] = set()
    env = spec.env.copy()
    target_count = max(1, count)

    def add_current() -> None:
        if len(basis) >= target_count:
            return
        ex = spec.evaluate_point(env)
        if ex is None:
            return
        key = tuple(ex["inputs"])
        if key not in seen:
            seen.add(key)
            basis.append(ex)

    for high in (False, True):
        _assign_corner(spec, env, high)
        add_current()

    for q in spec.quantifiers:
        if isinstance(q, _RangeQuantifier):
            low = q.start
            high_val = max(q.start, q.end - 1)
            for base_high in (False, True):
                _assign_corner(spec, env, base_high)
                env.scalars[q.var] = low if base_high else high_val
                add_current()
        elif isinstance(q, _ValuesQuantifier):
            if q.values:
                for base_high in (False, True):
                    _assign_corner(spec, env, base_high)
                    env.scalars[q.var] = q.values[0] if base_high else q.values[-1]
                    add_current()
        else:
            low = q.start
            high_val = max(q.start, q.end - 1)
            for base_high in (False, True):
                for cell in range(q.size):
                    _assign_corner(spec, env, base_high)
                    env.tuples[q.var][cell] = low if base_high else high_val
                    add_current()

    rng = random.Random(seed)
    max_attempts = target_count * 64 + 256
    for _ in range(max_attempts):
        if len(basis) >= target_count:
            break
        for q in spec.quantifiers:
            if isinstance(q, _RangeQuantifier):
                env.scalars[q.var] = rng.randint(q.start, max(q.start, q.end - 1))
            elif isinstance(q, _ValuesQuantifier):
                if q.values:
                    env.scalars[q.var] = q.values[rng.randrange(len(q.values))]
            else:
                hi = max(q.start, q.end - 1)
                env.tuples[q.var] = [rng.randint(q.start, hi) for _ in range(q.size)]
        add_current()

    return basis


def build_dataset_from_config(
    cfg: dict[str, Any],
    *,
    max_materialized_examples: int = DEFAULT_MAX_MATERIALIZED_EXAMPLES,
    basis_size: int = DEFAULT_BASIS_SIZE,
    seed: int = 0,
) -> Dataset:
    if "examples" in cfg:
        raw_examples = cfg["examples"]
        if not raw_examples:
            raise ValueError("Dataset contains no examples")
        num_inputs = int(cfg["num_inputs"])
        num_outputs = int(cfg["num_outputs"])
        instructions = int(cfg.get("instructions", DEFAULT_PROGRAM_LENGTH))
        examples: list[Example] = []
        for ex in raw_examples:
            inputs = ex["inputs"]
            outputs = ex["outputs"]
            if len(inputs) != num_inputs or len(outputs) != num_outputs:
                raise ValueError("Example length does not match declared input/output sizes")
            if any(v is None for v in inputs):
                raise ValueError("Cannot generate assumptions for examples with input don't-cares")
            examples.append(
                {
                    "inputs": [bool(v) for v in inputs],
                    "outputs": [None if v is None else bool(v) for v in outputs],
                }
            )
        return Dataset(examples, num_inputs, num_outputs, instructions, True, len(examples))

    if "forall" in cfg:
        spec_json = cfg
    else:
        if "type" not in cfg:
            raise ValueError("dataset config without examples must contain a type")
        spec_json = load_dataset_spec(str(cfg["type"]))

    compiled = _compile_dataset_spec(spec_json, cfg)
    if compiled.domain_size <= max_materialized_examples:
        examples = []
        scratch = compiled.env.copy()

        def collect(point: _EvalEnv) -> None:
            ex = compiled.evaluate_point(point)
            if ex is not None:
                examples.append(ex)

        _for_each_point(compiled, scratch, collect)
        fully_materialized = True
    else:
        examples = _seed_basis(compiled, basis_size, seed)
        fully_materialized = False

    if not examples:
        raise ValueError("Dataset contains no examples")
    return Dataset(
        examples,
        compiled.num_inputs,
        compiled.num_outputs,
        compiled.instructions,
        fully_materialized,
        compiled.domain_size,
    )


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
        # All supported operations are commutative. Keep operands in source-index order
        # so the generated assumptions satisfy structural constraints.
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
    # A state is two bits, one per kind of car, and never both: the dataset has no row with such a state.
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


def _build_ca_circuit(dataset_name: str, num_inputs: int, num_outputs: int) -> tuple[list[str], int] | None:
    """A gate network for a cellular automaton dataset of the given shape, or None if there is none."""
    builder = ProgramBuilder(num_inputs)
    outputs: list[Source] | None = None
    shape = (num_inputs, num_outputs)

    if dataset_name == "gol":
        dataset_name = "life-compressed"

    if dataset_name == "life" and shape == (9, 1):
        neighbors = _raw_neighbor_count(builder, bits_per_state=1, cell_count=9, counted_state=1)
        outputs = _life_outputs(builder, builder.input(0), neighbors)
    elif dataset_name == "life-compressed" and shape == (7, 1):
        outputs = _life_outputs(builder, builder.input(6), _compressed_moore_count(builder))
    elif dataset_name == "maze" and shape == (9, 1):
        neighbors = _raw_neighbor_count(builder, bits_per_state=1, cell_count=9, counted_state=1)
        outputs = _maze_outputs(builder, builder.input(0), neighbors)
    elif dataset_name == "maze-compressed" and shape == (7, 1):
        outputs = _maze_outputs(builder, builder.input(6), _compressed_moore_count(builder))
    elif dataset_name == "brian" and shape == (18, 2):
        neighbors = _raw_neighbor_count(builder, bits_per_state=2, cell_count=9, counted_state=1)
        outputs = _brian_outputs(builder, _input_bits(builder, 0, 2), neighbors)
    elif dataset_name == "brian-compressed" and shape == (8, 2):
        outputs = _brian_outputs(builder, _input_bits(builder, 6, 2), _compressed_moore_count(builder))
    elif dataset_name == "fire" and shape == (10, 2):
        neighbors = _raw_neighbor_any(builder, bits_per_state=2, cell_count=5, counted_state=2)
        outputs = _fire_outputs(builder, _input_bits(builder, 0, 2), neighbors)
    elif dataset_name == "fire-compressed" and shape == (6, 2):
        outputs = _fire_outputs(builder, _input_bits(builder, 4, 2), _gt_zero(builder, _compressed_fire_count(builder)))
    elif dataset_name == "wire" and shape == (18, 2):
        neighbors = _raw_neighbor_count(builder, bits_per_state=2, cell_count=9, counted_state=2)
        outputs = _wire_outputs(builder, _input_bits(builder, 0, 2), neighbors)
    elif dataset_name == "wire-compressed" and shape == (8, 2):
        outputs = _wire_outputs(builder, _input_bits(builder, 6, 2), _compressed_moore_count(builder))
    elif dataset_name == "excitable" and shape == (27, 3):
        outputs = _excitable_outputs(
            builder,
            center_bits=_input_bits(builder, 0, 3),
            has_excited_neighbor=_raw_neighbor_any(builder, bits_per_state=3, cell_count=9, counted_state=1),
            state_count=8,
        )
    elif dataset_name == "excitable-compressed" and shape == (9, 3):
        outputs = _excitable_outputs(
            builder,
            center_bits=_input_bits(builder, 6, 3),
            has_excited_neighbor=_gt_zero(builder, _compressed_moore_count(builder)),
            state_count=8,
        )
    elif dataset_name == "cyclic" and shape == (45, 5):
        has_successor = [
            _raw_neighbor_any(builder, bits_per_state=5, cell_count=9, counted_state=(center + 1) % 32)
            for center in range(32)
        ]
        outputs = _cyclic_outputs(
            builder,
            center_bits=_input_bits(builder, 0, 5),
            successor_has_neighbor=has_successor,
            state_count=32,
        )
    elif dataset_name == "cyclic-compressed" and shape == (11, 5):
        outputs = _cyclic_outputs(
            builder,
            center_bits=_input_bits(builder, 6, 5),
            successor_has_neighbor=_gt_zero(builder, _compressed_moore_count(builder)),
            state_count=32,
        )
    elif dataset_name == "fluid" and shape == (16, 4):
        # Each neighbor contributes the one particle that heads into the cell; inputs are four bits per neighbor.
        up, down, left, right = (builder.input(4 * cell + bit) for cell, bit in ((1, 0), (0, 1), (3, 2), (2, 3)))
        outputs = _fluid_outputs(builder, up, down, left, right)
    elif dataset_name == "critters" and shape == (4, 4):
        outputs = _critters_outputs(builder, _input_bits(builder, 0, 4))
    elif dataset_name == "traffic" and shape == (7, 2):
        outputs = _traffic_outputs(
            builder,
            builder.input(0),
            _input_bits(builder, 1, 2),
            _input_bits(builder, 3, 2),
            _input_bits(builder, 5, 2),
        )

    if outputs is None:
        return None
    return builder.program_lines(outputs)


def _eval_assumption_lines(lines: Sequence[str], inputs: Sequence[bool], num_outputs: int) -> list[bool]:
    values: dict[str, bool] = {"1": True}
    values.update({f"I{idx}": bool(value) for idx, value in enumerate(inputs)})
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
            raise ValueError(f"Unexpected operator in generated assumptions: {op}")

    if any(output is None for output in outputs):
        raise ValueError("Generated assumptions did not assign every output")
    return [bool(output) for output in outputs]


def _maybe_circuit_assumptions(
    dataset_name: str,
    examples: list[Example],
    num_inputs: int,
    num_outputs: int,
) -> tuple[list[str], int] | None:
    circuit = _build_ca_circuit(dataset_name, num_inputs, num_outputs)
    if circuit is None:
        return None
    lines, _ = circuit

    for ex in examples:
        inputs = ex["inputs"]
        outputs = ex["outputs"]
        if any(value is None for value in inputs):
            return None
        generated = _eval_assumption_lines(lines, [bool(value) for value in inputs], num_outputs)
        for out_idx, expected in enumerate(outputs):
            if expected is not None and generated[out_idx] != bool(expected):
                return None
    return circuit


def _load_dataset(args: argparse.Namespace) -> Dataset:
    if args.config:
        with Path(args.config).open("r", encoding="utf-8") as file:
            cfg = json.load(file)
    else:
        cfg = default_dataset_config(args.dataset)

    dataset = build_dataset_from_config(cfg, max_materialized_examples=args.max_materialized_examples)
    if args.instructions is not None:
        dataset = dataset._replace(instructions=args.instructions)
    return dataset


def _check_examples(examples: list[Example], num_inputs: int, num_outputs: int) -> dict[tuple[bool, ...], IOList]:
    by_input: dict[tuple[bool, ...], IOList] = {}
    for ex in examples:
        inputs = ex["inputs"]
        outputs = ex["outputs"]
        if len(inputs) != num_inputs or len(outputs) != num_outputs:
            raise ValueError("Example length does not match declared input/output sizes")
        if any(value is None for value in inputs):
            raise ValueError("Cannot generate assumptions for examples with input don't-cares")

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


def build_assumption_lines(
    examples: list[Example],
    num_inputs: int,
    num_outputs: int,
    *,
    dataset_name: str | None = None,
    strategy: str = "circuit",
    fully_materialized: bool = True,
) -> tuple[list[str], int]:
    if strategy not in {"circuit", "dnf"}:
        raise ValueError(f"Unknown assumption strategy: {strategy}")
    if strategy == "circuit" and dataset_name is not None:
        circuit = _maybe_circuit_assumptions(dataset_name, examples, num_inputs, num_outputs)
        if circuit is not None:
            return circuit
    if not fully_materialized:
        raise ValueError(
            "Cannot synthesize exact DNF assumptions for an unmaterialized dataset; "
            "use --strategy circuit or increase --max-materialized-examples"
        )

    by_input = _check_examples(examples, num_inputs, num_outputs)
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
    return builder.program_lines(output_sources)


def main() -> None:
    parser = argparse.ArgumentParser(description="Build an assumption file from a declarative dataset specification")
    parser.add_argument("--dataset", choices=available_dataset_names(), default="life-compressed", help="Built-in dataset specification to encode")
    parser.add_argument("--config", type=str, default=None, help="Path to a custom JSON config")
    parser.add_argument("--instructions", type=int, default=None, help="Instruction budget to report in the header")
    parser.add_argument("--strategy", choices=["circuit", "dnf"], default="circuit", help="Use a cellular automata circuit when available, otherwise fall back to exact DNF")
    parser.add_argument("--output", type=str, default=None, help="Write assumptions to this file instead of stdout")
    parser.add_argument("--max-generated-instructions", type=int, default=20000, help="Abort if the generated assumption program exceeds this size")
    parser.add_argument(
        "--max-materialized-examples",
        type=int,
        default=DEFAULT_MAX_MATERIALIZED_EXAMPLES,
        help="Largest quantified dataset domain to unroll into explicit examples",
    )
    args = parser.parse_args()

    dataset = _load_dataset(args)
    lines, required_instructions = build_assumption_lines(
        dataset.examples,
        dataset.num_inputs,
        dataset.num_outputs,
        dataset_name=None if args.config else args.dataset,
        strategy=args.strategy,
        fully_materialized=dataset.fully_materialized,
    )
    if required_instructions > args.max_generated_instructions:
        raise SystemExit(
            f"Generated {required_instructions} instructions, exceeding --max-generated-instructions={args.max_generated_instructions}"
        )

    examples = str(len(dataset.examples))
    if not dataset.fully_materialized:
        examples += f" (sampled basis of {dataset.domain_size})"
    output_lines = [
        f"# dataset: {args.config or args.dataset}",
        f"# examples: {examples}",
        f"# inputs: {dataset.num_inputs}",
        f"# outputs: {dataset.num_outputs}",
        f"# strategy: {args.strategy}",
        f"# required-instructions: {required_instructions}",
    ]
    if dataset.instructions != required_instructions:
        output_lines.append(f"# run with: --instructions {required_instructions} --assume <this-file>")
    else:
        output_lines.append("# run with: --assume <this-file>")
    output_lines.extend(lines)

    output = "\n".join(output_lines) + "\n"
    if args.output:
        Path(args.output).write_text(output, encoding="utf-8")
    else:
        print(output, end="")


if __name__ == "__main__":
    main()
