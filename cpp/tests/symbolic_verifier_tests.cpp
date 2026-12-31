#include "datasets.hpp"
#include "program.hpp"
#include "quantified_specification.hpp"
#include "solver.hpp"
#include "symbolic_verifier.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>

#include <chrono>
#include <format>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace {

DatasetLoadOptions force_symbolic() {
    DatasetLoadOptions options;
    options.max_materialized_examples = 0;
    options.basis_size = 2;
    return options;
}

nlohmann::json xor_definition(int instruction_budget) {
    return nlohmann::json{
        {"budget", instruction_budget},
        {"num_inputs", 2},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({
                       nlohmann::json{{"var", "a"}, {"range", {0, 2}}},
                       nlohmann::json{{"var", "b"}, {"range", {0, 2}}},
                   })},
        {"inputs", {"bit(a)", "bit(b)"}},
        {"outputs", {"bit(a ^ b)"}},
    };
}

Program random_program(std::mt19937 &rng, int num_inputs, int num_outputs, int length) {
    Program program;
    for (int instr = 0; instr < length; ++instr) {
        const int sources = instruction_source(instr, num_inputs);
        std::uniform_int_distribution<int> source(0, sources - 1);
        program.instrs.push_back({std::uniform_int_distribution<int>(0, 2)(rng), source(rng), source(rng)});
    }
    std::uniform_int_distribution<int> output(0, instruction_source(length, num_inputs) - 1);
    for (int out_idx = 0; out_idx < num_outputs; ++out_idx) program.outputs.push_back(output(rng));
    return program;
}

}  // namespace

TEST_CASE("huge quantified domains are not unrolled") {
    const auto start = std::chrono::steady_clock::now();
    for (const char *name : {"excitable", "cyclic"}) {
        const Dataset dataset = build_dataset_from_json(default_dataset_selector(name));
        REQUIRE_FALSE(dataset.fully_materialized);
        REQUIRE(dataset.quantified != nullptr);
        REQUIRE(dataset.domain_size > kDefaultMaxMaterializedExamples);
        REQUIRE(dataset.examples.size() <= kDefaultBasisSize);
        REQUIRE_FALSE(dataset.examples.empty());
    }
    REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));

    const Dataset cyclic = build_dataset_from_json(default_dataset_selector("cyclic"));
    REQUIRE(cyclic.domain_size == 35184372088832ULL);  // 32^9
}

TEST_CASE("small quantified domains stay materialized") {
    const Dataset dataset = build_dataset_from_json(default_dataset_selector("life"));
    REQUIRE(dataset.fully_materialized);
    REQUIRE(dataset.examples.size() == 512);
    REQUIRE(dataset.domain_size == 512);
}

TEST_CASE("seeded basis is deterministic and consists of valid examples") {
    DatasetLoadOptions options;
    options.max_materialized_examples = 0;
    options.basis_size = 32;
    options.seed = 7;
    const Dataset first = build_dataset_from_json(default_dataset_selector("excitable"), options);
    const Dataset second = build_dataset_from_json(default_dataset_selector("excitable"), options);
    REQUIRE(first.examples.size() == 32);
    REQUIRE(first.examples.size() == second.examples.size());
    for (std::size_t idx = 0; idx < first.examples.size(); ++idx) {
        REQUIRE(first.examples[idx].inputs == second.examples[idx].inputs);
        REQUIRE(first.examples[idx].output_values == second.examples[idx].output_values);
    }
}

TEST_CASE("symbolic verifier agrees with native verification on random programs") {
    std::mt19937 rng(12345);
    for (const char *name : {"adder", "gol", "gol1", "gol2", "sloppy-adder", "sloppy-adder3", "life", "life-compressed",
                             "maze", "brian", "fire", "wire-compressed", "critters", "traffic"}) {
        INFO(name);
        const Dataset exact = build_dataset_from_json(default_dataset_selector(name));
        REQUIRE(exact.fully_materialized);
        SymbolicVerifier verifier(exact.quantified);
        for (int round = 0; round < 12; ++round) {
            const Program program = random_program(rng, exact.num_inputs, exact.num_outputs, 6);
            const bool wrong =
                !verify_program(program, exact.examples, exact.num_inputs, exact.num_outputs).empty();
            const std::vector<Example> counterexamples = verifier.find_counterexamples(program, 3);
            REQUIRE(wrong == !counterexamples.empty());
            REQUIRE(counterexamples.size() <= 3);
            for (const Example &example : counterexamples) {
                REQUIRE_FALSE(
                    verify_program(program, std::span<const Example>(&example, 1), exact.num_inputs, exact.num_outputs)
                        .empty());
            }
        }
    }
}

TEST_CASE("symbolic verifier handles the full excitable and wire domains") {
    for (const char *name : {"excitable", "wire", "cyclic"}) {
        INFO(name);
        const Dataset dataset = build_dataset_from_json(default_dataset_selector(name), force_symbolic());
        REQUIRE_FALSE(dataset.fully_materialized);
        SymbolicVerifier verifier(dataset.quantified);
        std::mt19937 rng(99);
        const Program program = random_program(rng, dataset.num_inputs, dataset.num_outputs, 4);
        const std::vector<Example> counterexamples = verifier.find_counterexamples(program, 2);
        REQUIRE_FALSE(counterexamples.empty());
        REQUIRE(counterexamples.front().input_count() == static_cast<std::size_t>(dataset.num_inputs));
    }
}

TEST_CASE("symbolic CEGIS solves a Quantified specification without unrolling it") {
    const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
    REQUIRE_FALSE(dataset.fully_materialized);
    REQUIRE(dataset.examples.size() <= 2);

    SolveOptions options;
    const SolveResult result = solve_dataset(dataset, options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.mismatch_count == 0);
    REQUIRE(result.program.has_value());

    SymbolicVerifier verifier(dataset.quantified);
    REQUIRE(verifier.find_counterexamples(*result.program).empty());
}

TEST_CASE("symbolic CEGIS reports unsatisfiable Quantified specifications") {
    const Dataset dataset = build_dataset_from_json(xor_definition(0), force_symbolic());
    const SolveResult result = solve_dataset(dataset, SolveOptions{});
    REQUIRE(result.status == SolveStatus::Unsat);
}

TEST_CASE("symbolic CEGIS honours null don't-care outputs") {
    nlohmann::json definition = {
        {"budget", 0},
        {"num_inputs", 2},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({
                       nlohmann::json{{"var", "a"}, {"range", {0, 2}}},
                       nlohmann::json{{"var", "b"}, {"range", {0, 2}}},
                   })},
        {"inputs", {"bit(a)", "bit(b)"}},
        {"outputs", {"a == 0 ? bit(b) : null"}},
    };
    const Dataset dataset = build_dataset_from_json(definition, force_symbolic());
    const SolveResult result = solve_dataset(dataset, SolveOptions{});
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.program->outputs.front() == input_source(1));
}

TEST_CASE("post-processing under a symbolic Quantified specification only returns proven programs") {
    const Dataset dataset = build_dataset_from_json(xor_definition(3), force_symbolic());
    SolveOptions options;
    options.postprocess.enabled = true;
    options.postprocess.beam_width = 2;
    const SolveResult result = solve_dataset(dataset, options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.program->instrs.size() == 1);

    SymbolicVerifier verifier(dataset.quantified);
    REQUIRE(verifier.find_counterexamples(*result.program).empty());
}

TEST_CASE("PackedMask push_back and PackedExamples append_example match full packing across word boundaries") {
    const Dataset exact = build_dataset_from_json(default_dataset_selector("life"));
    REQUIRE(exact.examples.size() == 512);
    const PackedExamples full = pack_examples(exact.examples, exact.num_inputs, exact.num_outputs);

    PackedExamples incremental =
        pack_examples(std::span<const Example>(exact.examples.begin(), 1), exact.num_inputs, exact.num_outputs);
    for (std::size_t idx = 1; idx < exact.examples.size(); ++idx) {
        incremental.append_example(exact.examples[idx]);
    }
    REQUIRE(incremental.width == full.width);
    REQUIRE(incremental.input_masks == full.input_masks);
    REQUIRE(incremental.output_values == full.output_values);
    REQUIRE(incremental.output_dont_care_masks == full.output_dont_care_masks);

    const PackedExamples aligned_slice = incremental.slice_words(64, 70);
    const PackedExamples expected_aligned =
        pack_examples(std::span<const Example>(exact.examples.begin() + 64, 70), exact.num_inputs, exact.num_outputs);
    REQUIRE(aligned_slice.input_masks == expected_aligned.input_masks);
    REQUIRE(aligned_slice.output_values == expected_aligned.output_values);

    const PackedExamples unaligned_slice = incremental.slice_words(13, 80);
    const PackedExamples expected_unaligned =
        pack_examples(std::span<const Example>(exact.examples.begin() + 13, 80), exact.num_inputs, exact.num_outputs);
    REQUIRE(unaligned_slice.input_masks == expected_unaligned.input_masks);
    REQUIRE(unaligned_slice.output_values == expected_unaligned.output_values);
}

TEST_CASE("end-to-end symbolic synthesis and post-processing match the materialized built-in datasets") {
    DatasetLoadOptions sym_opts;
    sym_opts.max_materialized_examples = 2;
    sym_opts.basis_size = 2;
    sym_opts.seed = 42;

    nlohmann::json adder = default_dataset_selector("adder");
    adder["budget"] = 6;  // slightly non-minimal to exercise post-processing

    nlohmann::json sloppy = default_dataset_selector("sloppy-adder");
    sloppy["budget"] = 8;

    nlohmann::json gol1 = default_dataset_selector("gol1");

    for (const nlohmann::json &definition : {adder, sloppy, gol1}) {
        const Dataset exact = build_dataset_from_json(definition);
        REQUIRE(exact.fully_materialized);

        const Dataset symbolic = build_dataset_from_json(definition, sym_opts);
        REQUIRE_FALSE(symbolic.fully_materialized);
        REQUIRE(symbolic.examples.size() == 2);

        SolveOptions options;
        options.postprocess.enabled = true;
        options.postprocess.beam_width = 2;
        const SolveResult result = solve_dataset(symbolic, options);
        REQUIRE(result.status == SolveStatus::Sat);
        REQUIRE(result.mismatch_count == 0);
        REQUIRE(result.program.has_value());
        REQUIRE(verify_program(*result.program, exact.examples, exact.num_inputs, exact.num_outputs).empty());
    }
}

TEST_CASE("local window SAT resynthesis refines against symbolic counterexamples") {
    // OUT0 = I0 ^ I1 ^ I2 (3-input parity)
    nlohmann::json definition = {
        {"budget", 4},
        {"num_inputs", 3},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({
                       nlohmann::json{{"var", "a"}, {"range", {0, 2}}},
                       nlohmann::json{{"var", "b"}, {"range", {0, 2}}},
                       nlohmann::json{{"var", "c"}, {"range", {0, 2}}},
                   })},
        {"inputs", {"bit(a)", "bit(b)", "bit(c)"}},
        {"outputs", {"bit(a ^ b ^ c)"}},
    };
    DatasetLoadOptions sym_opts;
    sym_opts.max_materialized_examples = 0;
    sym_opts.basis_size = 1;
    const Dataset symbolic = build_dataset_from_json(definition, sym_opts);
    const Dataset exact = build_dataset_from_json(definition);

    // Non-minimal 4-instruction program computing I0 ^ I1 ^ I2 with a redundant window:
    // T0 = XOR(I0, I1), T1 = XOR(T0, 1), T2 = XOR(T1, 1), T3 = XOR(T2, I2), OUT0 = T3
    Program bloated;
    bloated.instrs = {
        {kOpXor, input_source(0), input_source(1)},
        {kOpXor, instruction_source(0, 3), kSourceConstantOne},
        {kOpXor, instruction_source(1, 3), kSourceConstantOne},
        {kOpXor, instruction_source(2, 3), input_source(2)},
    };
    bloated.outputs = {instruction_source(3, 3)};

    SymbolicVerifier verifier(symbolic.quantified);
    PostProcessOptions pp_opts;
    pp_opts.enabled = true;
    pp_opts.resynthesis_max_instructions = 4;
    pp_opts.verifier = &verifier;

    const Program simplified =
        post_process_program(bloated, symbolic.examples, symbolic.num_inputs, symbolic.num_outputs, pp_opts);
    REQUIRE(simplified.instrs.size() == 2);
    REQUIRE(verify_program(simplified, exact.examples, exact.num_inputs, exact.num_outputs).empty());
}

TEST_CASE("symbolic datasets reject operations that need every example") {
    const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
    REQUIRE_THROWS(make_smt2(dataset, SolveOptions{}));
    REQUIRE_THROWS(make_dimacs(dataset, SolveOptions{}));
    SolveOptions do_all;
    do_all.do_all = true;
    REQUIRE_THROWS(solve_dataset(dataset, do_all));
    SolveOptions no_cegis;
    no_cegis.cegis = false;
    REQUIRE_THROWS(solve_dataset(dataset, no_cegis));
    SolveOptions batches;
    batches.batch_size = 1;
    REQUIRE_THROWS(solve_dataset(dataset, batches));
}

TEST_CASE("symbolic lowering matches native evaluation across all scalar and boolean operators") {
    // Exercises every BinaryOp, UnaryOp, Ternary, Popcount, Count, TupleIndex (static & dynamic),
    // Quantifier::Range, Quantifier::Values, Quantifier::Tuple, and where filtering in both
    // let_example (Lowering::to_int) and outputs (Lowering::to_bool / Lowering::emit).
    nlohmann::json definition = {
        {"budget", 6},
        {"let", {{"w", "required_bits(4)"}}},
        {"num_inputs", "2 + w + 6"},
        {"num_outputs", 18},
        {"forall",
         nlohmann::json::array({
             nlohmann::json{{"var", "a"}, {"range", {0, 4}}},
             nlohmann::json{{"var", "b"}, {"values", {0, 1, 2, 3}}},
             nlohmann::json{{"var", "cells"}, {"tuple", {{"size", 3}, {"range", {0, 4}}}}},
         })},
        {"let_example",
         {
             // Relational operators evaluated as integers via Lowering::to_int:
             {"r_eq", "a == b"},
             {"r_ne", "a != b"},
             {"r_lt", "a < b"},
             {"r_le", "a <= b"},
             {"r_gt", "a > b"},
             {"r_ge", "a >= b"},
             // Logical operators evaluated as integers via Lowering::to_int:
             {"r_and", "(a == 1) && (b == 2)"},
             {"r_or", "(a == 0) || (b == 3)"},
             {"r_not", "!(a == b)"},
             // Arithmetic, bitwise, shift, unary operators in Lowering::to_int:
             {"r_arith", "((a + b) * 3 - (a / (b + 1))) % (b + 2)"},
             {"r_neg", "(-a) + (~b)"},
             {"r_shift", "((a + 1) << (b & 1)) + ((a - 3) >> 1)"},
             {"r_bitops", "(a & b) ^ (a | b)"},
             // Functions and tuple operations in Lowering::to_int:
             {"r_pop", "popcount(a ^ b) + popcount(~a)"},
             {"r_cnt_all", "count(cells, a)"},
             {"r_cnt_tail", "count(cells, b, 1)"},
             {"r_dyn_cell", "cells[a % 3]"},
             {"r_tern", "r_eq ? (r_arith + r_dyn_cell) : (r_pop + r_cnt_all + r_cnt_tail)"},
             {"r_bit_fn", "bit(a == 2)"},
         }},
        {"where", "!(a == 3 && b == 3) && cells[0] <= 2"},
        {"inputs", {"bits(a, 2)", "bits(b, w)", "state_bits(cells, 2)"}},
        {"outputs",
         {
             "bit(r_eq)",
             "bit(r_ne)",
             "bit(r_lt)",
             "bit(r_le)",
             "bit(r_gt)",
             "bit(r_ge)",
             "bit(r_and)",
             "bit(r_or)",
             "bit(r_not)",
             "bits(r_arith, 2)",
             "bit((r_neg & 1) != 0)",
             "bit((r_shift & 1) != 0)",
             "bit((r_bitops & 1) != 0)",
             "bit((r_tern & 1) != 0)",
             "bit(r_bit_fn)",
             "a == 0 ? null : bit(cells[0] == cells[2])",
             "true ? bit(false || (a + b >= 3)) : bit(true)",
         }},
    };

    const Dataset exact = build_dataset_from_json(definition);
    REQUIRE(exact.fully_materialized);
    REQUIRE(exact.examples.size() == (4 * 4 - 1) * 3 * 4 * 4);

    SymbolicVerifier verifier(exact.quantified);
    std::mt19937 rng(20261017);
    for (int round = 0; round < 20; ++round) {
        const Program program = random_program(rng, exact.num_inputs, exact.num_outputs, 6);
        const bool has_mismatch =
            !verify_program(program, exact.examples, exact.num_inputs, exact.num_outputs).empty();
        const std::vector<Example> counterexamples = verifier.find_counterexamples(program, 4);
        REQUIRE(has_mismatch == !counterexamples.empty());
        REQUIRE(counterexamples.size() <= 4);
        for (const Example &cex : counterexamples) {
            REQUIRE_FALSE(
                verify_program(program, std::span<const Example>(&cex, 1), exact.num_inputs, exact.num_outputs)
                    .empty());
        }
    }
}

TEST_CASE("symbolic lowering has the integers of the native evaluator beyond 32 bits") {
    // With 32 bits, each of these is wrong for some x, and the third one even with 63 bits.
    for (const char *output : {
             "bit(x * x > 2147483647 && x < 46345)",
             "bit(x * 65536 > 0)",
             "bit((x << 48) < 0)",
             "bit((x << 20) >> 33)",
             "bit((x * 100003 * 100003) >> 40)",
             "bit(-(x * x) < 0 - 2147483648)",
         }) {
        INFO(output);
        const nlohmann::json definition = {
            {"budget", 1},
            {"num_inputs", 16},
            {"num_outputs", 1},
            {"forall", nlohmann::json::array({nlohmann::json{{"var", "x"}, {"range", {46000, 46600}}}})},
            {"inputs", {"bits(x, 16)"}},
            {"outputs", {output}},
        };
        const Dataset exact = build_dataset_from_json(definition);
        REQUIRE(exact.fully_materialized);
        SymbolicVerifier verifier(exact.quantified);
        // On a constant output a difference in a few values shows.
        for (const int constant : {17, kSourceConstantOne}) {
            const Program program{.instrs = {{kOpXor, 1, 1}}, .outputs = {constant}};
            const bool correct = verify_program(program, exact.examples, exact.num_inputs, exact.num_outputs).empty();
            REQUIRE(verifier.find_counterexamples(program).empty() == correct);
        }
    }
}

TEST_CASE("the solver does not accept a program that is only correct in 32 bits") {
    const nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 17},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "x"}, {"range", {0, 100000}}}})},
        {"inputs", {"bits(x, 17)"}},
        // 1 for 46341 to 46344, where x * x does not fit into 32 bits
        {"outputs", {"bit(x * x > 2147483647 && x < 46345)"}},
    };
    const Dataset dataset = build_dataset_from_json(definition);
    REQUIRE_FALSE(dataset.fully_materialized);
    REQUIRE(solve_dataset(dataset, SolveOptions{}).status == SolveStatus::Unsat);
}

TEST_CASE("symbolic verifier reports what fails when the examples are enumerated, and only that") {
    struct Case {
        const char *output;
        const char *where;
        const char *let;
        const char *error;  // nullptr: every example can be evaluated
    };
    // `x ^ 5` is 0 for x = 5 only.
    for (const Case &test : {
             Case{"bit(100 / (x ^ 5) > 1)", "true", "0", "Division by zero in dataset expression"},
             Case{"bit(100 % (x ^ 5) > 1)", "true", "0", "Modulo by zero in dataset expression"},
             Case{"bit(cells[x] > 0)", "true", "0", "Tuple index out of bounds"},
             Case{"bit(cells[1 - x] > 0)", "x < 3", "0", "Tuple index out of bounds"},
             Case{"bit(x == 5 && 1 / 0 == 0)", "true", "0", "Division by zero in dataset expression"},
             Case{"bit(x == 7 ? cells[2] : 0)", "true", "0", "Tuple index out of bounds"},
             Case{"bit(x == 7 ? cells[0 - 1] : 0)", "true", "0", "Tuple index out of bounds"},
             Case{"x == 5 ? bit(1 % 0) : bit(1)", "true", "0", "Modulo by zero in dataset expression"},
             Case{"bit(y)", "x != 5", "100 / (x ^ 5)", "Division by zero in dataset expression"},
             Case{"bit(1)", "100 / (x ^ 5) > 0", "0", "Division by zero in dataset expression"},
             Case{"bit(x < 5 || required_bits(1 % 0) > 0)", "true", "0", "Modulo by zero in dataset expression"},
             Case{"bit(x < 5 || count(cells, 1, 1 / 0) > 0)", "true", "0", "Division by zero in dataset expression"},
             Case{"bit(1 == 1 && x < 5 || cells[2] > 0)", "true", "0", "Tuple index out of bounds"},
             // The same operations, where they are not evaluated:
             Case{"bit(100 / (x ^ 5) > 1)", "x != 5", "0", nullptr},
             Case{"bit(x != 5 && 100 / (x ^ 5) > 1)", "true", "0", nullptr},
             Case{"bit(x == 5 || 100 % (x ^ 5) > 1)", "true", "0", nullptr},
             Case{"bit(x == 5 ? 0 : 100 / (x ^ 5))", "true", "0", nullptr},
             Case{"x < 2 ? bit(cells[x]) : null", "true", "0", nullptr},
             Case{"x == 5 ? null : bit(100 / (x ^ 5) > 1)", "true", "0", nullptr},
             Case{"bit(x < 2 && cells[x] == 1)", "true", "0", nullptr},
             Case{"bit(x == 8 && cells[0 - 1] == 0)", "true", "0", nullptr},
             Case{"bit(x == 8 && 1 / 0 == 0)", "true", "0", nullptr},
             Case{"bit(x < 8 || required_bits(1 % 0) > 0)", "true", "0", nullptr},
             Case{"bit(x < 8 || count(cells, 1, 1 / 0) > 0)", "true", "0", nullptr},
             Case{"false ? bit(1 / 0) : bit(x)", "true", "0", nullptr},
             // The verifier cannot lower `required_bits(x)`, so it must not try.
             Case{"bit(1 == 1 || required_bits(x) > 1)", "true", "0", nullptr},
             Case{"bit(1 == 0 && required_bits(x) > 1)", "true", "0", nullptr},
             // Here the right operand decides, and the output is always 1.
             Case{"bit(1 == 0 || x < 8)", "true", "0", nullptr},
             Case{"bit(!(1 == 1 && x > 8))", "true", "0", nullptr},
             Case{"bit(y)", "true", "x == 5 ? 0 : 100 / (x ^ 5)", nullptr},
         }) {
        INFO(test.output << " where " << test.where << " let y = " << test.let);
        const nlohmann::json definition = {
            {"budget", 1},
            {"num_inputs", 5},
            {"num_outputs", 1},
            {"forall", nlohmann::json::array({
                           nlohmann::json{{"var", "x"}, {"range", {0, 8}}},
                           nlohmann::json{{"var", "cells"}, {"tuple", {{"size", 2}, {"range", {0, 2}}}}},
                       })},
            {"let_example", {{"y", test.let}}},
            {"where", test.where},
            {"inputs", {"bits(x, 3)", "state_bits(cells, 1)"}},
            {"outputs", {test.output}},
        };
        // The basis has one example, for x = 0, so that the failure for another x is left to the verifier.
        DatasetLoadOptions symbolic;
        symbolic.max_materialized_examples = 0;
        symbolic.basis_size = 1;
        if (test.error == nullptr) {
            const Dataset exact = build_dataset_from_json(definition);
            SymbolicVerifier verifier(exact.quantified);
            for (const int source : {kSourceConstantOne, 1}) {
                const Program program{.instrs = {}, .outputs = {source}};
                const bool correct =
                    verify_program(program, exact.examples, exact.num_inputs, exact.num_outputs).empty();
                REQUIRE(verifier.find_counterexamples(program).empty() == correct);
            }
        } else {
            REQUIRE_THROWS_WITH(build_dataset_from_json(definition), test.error);
            const auto symbolic_error = [&] {
                const Dataset dataset = build_dataset_from_json(definition, symbolic);
                SymbolicVerifier(dataset.quantified).prove_defined();
            };
            REQUIRE_THROWS_WITH(symbolic_error(), test.error);
        }
    }
}

TEST_CASE("symbolic lowering handles an empty tuple and bits beyond the 64th") {
    const nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 3},
        {"num_outputs", 71},
        {"forall", nlohmann::json::array({
                       nlohmann::json{{"var", "x"}, {"range", {1, 8}}},
                       nlohmann::json{{"var", "none"}, {"tuple", {{"size", 0}, {"range", {0, 2}}}}},
                   })},
        {"inputs", {"bits(x, 3)", "state_bits(none, 1)"}},
        // All 1: the index is never evaluated, and the other bits are those of -1.
        {"outputs", {"bit(x > 8 ? none[x] : 1)", "bits((0 - x) >> 63, 70)"}},
    };
    SymbolicVerifier verifier(build_dataset_from_json(definition, force_symbolic()).quantified);
    const Program ones{.instrs = {{kOpXor, 1, 1}}, .outputs = std::vector<int>(71, kSourceConstantOne)};
    REQUIRE(verify_program(ones, build_dataset_from_json(definition).examples, 3, 71).empty());
    REQUIRE(verifier.find_counterexamples(ones).empty());
    for (const std::size_t output : {0, 1, 64, 65, 70}) {
        Program wrong = ones;
        wrong.outputs[output] = 4;  // T0, which is 0
        REQUIRE_FALSE(verifier.find_counterexamples(wrong).empty());
    }
}

TEST_CASE("symbolic verifier loads long tables of conditionals quickly") {
    // Every entry has two constant indices and a constant divisor, below a path condition that grows with the table.
    nlohmann::json tables;
    for (int table = 0; table < 12; ++table) {
        std::string text = "0";
        for (int entry = 0; entry < 500; ++entry) {
            text = std::format("cells[0] == {} && cells[1] == {} ? (cells[0] + {}) / 2 : {}", entry / 40, entry % 40,
                               (entry + table) % 7, text);
        }
        tables[std::format("y{}", table)] = text;
    }
    const nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 12},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array(
                       {nlohmann::json{{"var", "cells"}, {"tuple", {{"size", 2}, {"range", {0, 40}}}}}})},
        {"let_example", tables},
        {"inputs", {"state_bits(cells, 6)"}},
        {"outputs", {"bit(y0 == 3)"}},
    };
    const Dataset dataset = build_dataset_from_json(definition, force_symbolic());
    const auto start = std::chrono::steady_clock::now();
    SymbolicVerifier verifier(dataset.quantified);
    REQUIRE(verifier.prove_defined());
    // It takes a tenth of a second, and most of a minute if every entry walks through the path condition.
    REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
}

TEST_CASE("symbolic verifier is right after a query that ran out of time") {
    const Dataset dataset = build_dataset_from_json(default_dataset_selector("maze"), force_symbolic());
    const Dataset examples = build_dataset_from_json(default_dataset_selector("maze"));
    SymbolicVerifier verifier(dataset.quantified);
    std::mt19937 rng(11);
    for (int round = 0; round < 60; ++round) {
        const Program program = random_program(rng, dataset.num_inputs, dataset.num_outputs, 40);
        bool gave_up = false;
        static_cast<void>(verifier.find_counterexamples(program, 1, 1 + round % 4, nullptr, &gave_up));
        const bool correct =
            verify_program(program, examples.examples, dataset.num_inputs, dataset.num_outputs).empty();
        REQUIRE(verifier.find_counterexamples(program).empty() == correct);
    }
}

TEST_CASE("symbolic verifier reports an input that is null for some assignment") {
    nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 4},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "x"}, {"range", {0, 8}}}})},
        {"inputs", {"bits(x, 3)", "x == 5 ? null : bit(x)"}},
        {"outputs", {"bit(x & 1)"}},
    };
    DatasetLoadOptions symbolic;
    symbolic.max_materialized_examples = 0;
    symbolic.basis_size = 1;
    const auto make_verifier = [&] {
        return std::make_unique<SymbolicVerifier>(build_dataset_from_json(definition, symbolic).quantified);
    };
    const Program program{.instrs = {}, .outputs = {1}};  // correct wherever there is an Example
    REQUIRE_THROWS_WITH(build_dataset_from_json(definition), "input values cannot be null");
    REQUIRE_THROWS_WITH(make_verifier()->prove_defined(), "input values cannot be null");
    REQUIRE_THROWS_WITH(make_verifier()->find_counterexamples(program), "input values cannot be null");
    definition["where"] = "x != 5";
    REQUIRE(make_verifier()->prove_defined());
    REQUIRE(make_verifier()->find_counterexamples(program).empty());
}

TEST_CASE("the solver reports an example that cannot be evaluated even if a few others rule out every program") {
    const nlohmann::json definition = {
        {"budget", 0},
        {"num_inputs", 20},
        {"num_outputs", 2},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "x"}, {"range", {0, 1048576}}}})},
        {"inputs", {"bits(x, 20)"}},
        // The first output is the complement of an input, which takes an instruction.
        {"outputs", {"bit(x % 2 == 0)", "bit(1 / (x ^ 777777) > 0)"}},
    };
    const Dataset dataset = build_dataset_from_json(definition);
    REQUIRE_FALSE(dataset.fully_materialized);
    REQUIRE_THROWS_WITH(solve_dataset(dataset, SolveOptions{}), "Division by zero in dataset expression");
}

TEST_CASE("the proof that every example can be evaluated has the time limit of the search") {
    const nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 1},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({
                       nlohmann::json{{"var", "x"}, {"range", {2, 1000000000}}},
                       nlohmann::json{{"var", "y"}, {"range", {2, 1000000000}}},
                   })},
        // The divisor is never 0, because 2^59 - 55 is a prime, but a solver does not find that out soon.
        {"inputs", {"bit(1 / (x * y - 576460752303423433) > 0)"}},
        {"outputs", {"bit(0)"}},
    };
    const Dataset dataset = build_dataset_from_json(definition);
    REQUIRE_FALSE(dataset.fully_materialized);
    SymbolicVerifier verifier(dataset.quantified);
    REQUIRE_FALSE(verifier.prove_defined(0));
    REQUIRE_FALSE(verifier.prove_defined(100));
    const Program program{.instrs = {}, .outputs = {1}};
    bool timed_out = false;
    REQUIRE(verifier.find_counterexamples(program, 1, 100, nullptr, &timed_out).empty());
    REQUIRE(timed_out);
    REQUIRE_THROWS_WITH(verifier.find_counterexamples(program, 1, 100), "symbolic verification returned unknown");

    SolveOptions options;
    options.timeout_seconds = 0.1;
    const SolveResult result = solve_dataset(dataset, options);
    REQUIRE(result.status == SolveStatus::Unknown);
    REQUIRE_FALSE(result.program.has_value());
}

TEST_CASE("symbolic verifier handles empty quantifier domains") {
    {
        const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
        auto empty_range = std::const_pointer_cast<QuantifiedSpecification>(dataset.quantified);
        empty_range->quantifiers[0].domain = Quantifier::Range{.slot = 0, .start = 3, .end = 3};
        SymbolicVerifier range_verifier(empty_range);
        Program p{.instrs = {}, .outputs = {kSourceConstantOne}};
        REQUIRE(range_verifier.find_counterexamples(p).empty());
    }
    {
        const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
        auto empty_values = std::const_pointer_cast<QuantifiedSpecification>(dataset.quantified);
        empty_values->quantifiers[0].domain = Quantifier::Values{.slot = 0, .values = {}};
        SymbolicVerifier values_verifier(empty_values);
        Program p{.instrs = {}, .outputs = {kSourceConstantOne}};
        REQUIRE(values_verifier.find_counterexamples(p).empty());
    }
}

TEST_CASE("symbolic verifier rejects out-of-range and invalid specifications") {
    REQUIRE_THROWS_AS(SymbolicVerifier(nullptr), std::invalid_argument);

    {
        const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
        auto neg_range = std::const_pointer_cast<QuantifiedSpecification>(dataset.quantified);
        neg_range->quantifiers[0].domain = Quantifier::Range{.slot = 0, .start = -1, .end = 2};
        REQUIRE_THROWS(SymbolicVerifier(neg_range));
    }
    {
        const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
        auto huge_range = std::const_pointer_cast<QuantifiedSpecification>(dataset.quantified);
        huge_range->quantifiers[0].domain =
            Quantifier::Range{.slot = 0, .start = 0, .end = (std::int64_t{1} << 30) + 1};
        REQUIRE_THROWS(SymbolicVerifier(huge_range));
    }
    {
        const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
        auto neg_values = std::const_pointer_cast<QuantifiedSpecification>(dataset.quantified);
        neg_values->quantifiers[0].domain = Quantifier::Values{.slot = 0, .values = {0, -1}};
        REQUIRE_THROWS(SymbolicVerifier(neg_values));
    }
    const Dataset base = build_dataset_from_json(xor_definition(1), force_symbolic());

    // Dynamic required_bits() must be rejected by SymbolicVerifier
    {
        nlohmann::json bad_req_bits = {
            {"budget", 1},
            {"num_inputs", 1},
            {"num_outputs", 1},
            {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {1, 3}}}})},
            {"inputs", {"bit(a)"}},
            {"outputs", {"bit(required_bits(a))"}},
        };
        const Dataset dataset = build_dataset_from_json(bad_req_bits, force_symbolic());
        REQUIRE_THROWS(SymbolicVerifier(dataset.quantified));
    }

    // Dynamic count() start index must be rejected by SymbolicVerifier
    {
        nlohmann::json bad_count_start = {
            {"budget", 1},
            {"num_inputs", 2},
            {"num_outputs", 1},
            {"forall",
             nlohmann::json::array({
                 nlohmann::json{{"var", "a"}, {"range", {0, 2}}},
                 nlohmann::json{{"var", "cells"}, {"tuple", {{"size", 2}, {"range", {0, 2}}}}},
             })},
            {"inputs", {"state_bits(cells, 1)"}},
            {"outputs", {"bit(count(cells, 1, a))"}},
        };
        const Dataset dataset = build_dataset_from_json(bad_count_start, force_symbolic());
        REQUIRE_THROWS(SymbolicVerifier(dataset.quantified));
    }

    // Dynamic bits() width must be rejected by SymbolicVerifier
    {
        nlohmann::json bad_bits_width = {
            {"budget", 1},
            {"num_inputs", 1},
            {"num_outputs", 1},
            {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {1, 2}}}})},
            {"inputs", {"bit(a)"}},
            {"outputs", {"bits(a, a)"}},
        };
        const Dataset dataset = build_dataset_from_json(bad_bits_width, force_symbolic());
        REQUIRE_THROWS(SymbolicVerifier(dataset.quantified));
    }

    // Mismatched ternary emitter branch widths must be rejected by SymbolicVerifier
    {
        nlohmann::json bad_ternary_emit = {
            {"budget", 1},
            {"num_inputs", 1},
            {"num_outputs", 1},
            {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {0, 2}}}})},
            {"inputs", {"bit(a)"}},
            {"outputs", {"a == 0 ? bits(a, 1) : bits(a, 2)"}},
        };
        // force_symbolic with basis_size=1 where corner a=0 has width 1
        DatasetLoadOptions opts;
        opts.max_materialized_examples = 0;
        opts.basis_size = 1;
        const Dataset dataset = build_dataset_from_json(bad_ternary_emit, opts);
        REQUIRE_THROWS(SymbolicVerifier(dataset.quantified));
    }

    SymbolicVerifier verifier(base.quantified);
    // Wrong output count
    REQUIRE_THROWS_AS(verifier.find_counterexamples(Program{.instrs = {}, .outputs = {}}), std::invalid_argument);
    // Out-of-bounds source wire
    REQUIRE_THROWS_AS(verifier.find_counterexamples(Program{.instrs = {}, .outputs = {99}}), std::invalid_argument);
    // Unknown opcode
    REQUIRE_THROWS_AS(
        verifier.find_counterexamples(Program{.instrs = {{99, 1, 2}}, .outputs = {3}}), std::invalid_argument);
}

TEST_CASE("VerificationOracle caches verified keys, tracks basis generation, and handles timeouts") {
    const Dataset dataset = build_dataset_from_json(xor_definition(1), force_symbolic());
    SymbolicVerifier verifier(dataset.quantified);
    ProfileData profile;

    std::vector<Example> init_basis = {dataset.examples.front()};
    VerificationOracle oracle(init_basis, dataset.num_inputs, dataset.num_outputs, &verifier, &profile);
    REQUIRE(oracle.basis_generation() == 0);
    REQUIRE(oracle.examples().size() == 1);

    // Wrong program: OUT0 = I0 (matches (0,0)->0 but fails on (0,1)->1)
    const Program wrong_prog{.instrs = {}, .outputs = {input_source(0)}};
    REQUIRE_FALSE(oracle.verify_candidate(wrong_prog, "wrong_key", std::nullopt, 2));
    REQUIRE(oracle.basis_generation() == 1);
    REQUIRE(oracle.examples().size() > 1);
    REQUIRE(profile.symbolic_verifier_checks == 1);

    // Correct program: T0 = XOR(I0, I1), OUT0 = T0
    const Program right_prog{.instrs = {{kOpXor, input_source(0), input_source(1)}},
                             .outputs = {instruction_source(0, 2)}};
    // Timeout <= 0 before verification causes conservative rejection without a Z3 check
    bool timed_out = false;
    REQUIRE(verifier.find_counterexamples(right_prog, 1, 0, &profile, &timed_out).empty());
    REQUIRE(timed_out);
    REQUIRE_FALSE(oracle.verify_candidate(right_prog, "right_key", 0, 1));
    REQUIRE(profile.symbolic_verifier_checks == 1);

    // Normal verification succeeds and caches "right_key"
    REQUIRE(oracle.verify_candidate(right_prog, "right_key", std::nullopt, 1));
    REQUIRE(profile.symbolic_verifier_checks == 2);

    // Second call with the same canonical key hits the cache without running Z3
    REQUIRE(oracle.verify_candidate(right_prog, "right_key", std::nullopt, 1));
    REQUIRE(profile.symbolic_verifier_checks == 2);

    // Pre-marking a key also skips Z3 verification
    oracle.mark_verified("pre_marked_key");
    REQUIRE(oracle.verify_candidate(right_prog, "pre_marked_key", std::nullopt, 1));
    REQUIRE(profile.symbolic_verifier_checks == 2);
}
