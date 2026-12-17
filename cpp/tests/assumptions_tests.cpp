#include "assumptions.hpp"
#include "encoding.hpp"

#include <catch2/catch_test_macros.hpp>

#include <exception>
#include <sstream>
#include <string>

namespace {

Assumptions parse_text(const std::string &text, const ProgramShape &shape) {
    std::istringstream input(text);
    return parse_assumptions(input, shape);
}

std::string parse_error(const std::string &text, const ProgramShape &shape) {
    try {
        (void)parse_text(text, shape);
    } catch (const std::exception &error) {
        return error.what();
    }
    return "";
}

}  // namespace

TEST_CASE("assumption parser accepts instructions outputs comments and blanks") {
    ProgramShape shape{2, 1, 1};
    Assumptions assumptions = parse_text("# fixed xor\n"
                                         "\n"
                                         "T0: XOR(I0, I1)\n"
                                         "OUT0: T0\n",
                                         shape);

    REQUIRE(assumptions.instructions.size() == 1);
    REQUIRE(assumptions.instructions[0].instr_idx == 0);
    REQUIRE(assumptions.instructions[0].instr.op == kOpXor);
    REQUIRE(assumptions.instructions[0].instr.s1 == 1);
    REQUIRE(assumptions.instructions[0].instr.s2 == 2);
    REQUIRE(assumptions.outputs.size() == 1);
    REQUIRE(assumptions.outputs[0].out_idx == 0);
    REQUIRE(assumptions.outputs[0].source == 3);
}

TEST_CASE("assumption parser rejects malformed assumptions") {
    ProgramShape shape{2, 1, 1};
    REQUIRE_THROWS(parse_text("T0 XOR(I0, I1)\n", shape));
    REQUIRE_THROWS(parse_text("X0: I0\n", shape));
    REQUIRE_THROWS(parse_text("T0: NAND(I0, I1)\n", shape));
    REQUIRE_THROWS(parse_text("T0: XOR(I9, I1)\n", shape));
    REQUIRE_THROWS(parse_text("T9: XOR(I0, I1)\n", shape));
    REQUIRE_THROWS(parse_text("OUT9: T0\n", shape));
    REQUIRE_THROWS(parse_text("OUT0: BAD\n", shape));
    REQUIRE_THROWS(parse_text("T0: XOR(I0)\n", shape));
}

TEST_CASE("assumption parser names the kind of index it rejects") {
    const ProgramShape shape{2, 1, 1};
    REQUIRE(parse_error("T9: XOR(I0, I1)\n", shape) == "Instruction index out of range in assumption: T9");
    REQUIRE(parse_error("Tx: XOR(I0, I1)\n", shape) == "Invalid instruction index in assumption: Tx");
    REQUIRE(parse_error("OUTx: T0\n", shape) == "Invalid output index in assumption: OUTx");
}

TEST_CASE("assumption constraints can make a candidate SAT or UNSAT") {
    ProgramShape shape{2, 1, 1};
    z3::context ctx;

    {
        z3::solver solver(ctx);
        add_exprs(solver, build_program(ctx, shape, EncodingOptions{}));
        add_exprs(solver, build_assumption_constraints(ctx, shape, parse_text("T0: XOR(I0, I1)\nOUT0: T0\n", shape)));
        REQUIRE(solver.check() == z3::sat);
    }

    {
        z3::solver solver(ctx);
        add_exprs(solver, build_program(ctx, shape, EncodingOptions{}));
        add_exprs(solver, build_assumption_constraints(ctx, shape, parse_text("T0: AND(I0, I0)\n", shape)));
        REQUIRE(solver.check() == z3::unsat);
    }
}
