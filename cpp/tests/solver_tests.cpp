#include "datasets.hpp"
#include "logging.hpp"
#include "solver.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>

#include <algorithm>
#include <chrono>
#include <ostream>
#include <streambuf>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

// The assumptions that spell out all of `program`.
Assumptions assume_all(const Program &program) {
    Assumptions assumptions;
    for (std::size_t idx = 0; idx < program.instrs.size(); ++idx) {
        assumptions.instructions.push_back({static_cast<int>(idx), program.instrs[idx]});
    }
    for (std::size_t idx = 0; idx < program.outputs.size(); ++idx) {
        assumptions.outputs.push_back({static_cast<int>(idx), program.outputs[idx]});
    }
    return assumptions;
}

// The buffer of a log that waits when it gets a message that contains `text`.
class PauseAt : public std::streambuf {
public:
    PauseAt(std::string text, std::chrono::milliseconds pause) : text_(std::move(text)), pause_(pause) {}

    int count() const {
        return count_;
    }

protected:
    std::streamsize xsputn(const char *message, std::streamsize size) override {
        if (std::string_view(message, static_cast<std::size_t>(size)).contains(text_)) {
            ++count_;
            std::this_thread::sleep_for(pause_);
        }
        return size;
    }

private:
    std::string text_;
    std::chrono::milliseconds pause_;
    int count_ = 0;
};

Dataset xor_dataset(int instruction_budget) {
    Dataset dataset;
    dataset.num_inputs = 2;
    dataset.num_outputs = 1;
    dataset.instruction_budget = instruction_budget;
    dataset.examples = {
        make_example("00", "0"),
        make_example("01", "1"),
        make_example("10", "1"),
        make_example("11", "0"),
    };
    return dataset;
}

Dataset wide_identity_dataset() {
    Dataset dataset;
    dataset.num_inputs = 1;
    dataset.num_outputs = 1;
    dataset.instruction_budget = 0;
    for (std::size_t idx = 0; idx < 130; ++idx) {
        const bool bit = (idx % 2) != 0;
        dataset.examples.push_back(make_example({bit}, {bit}));
    }
    return dataset;
}

}  // namespace

TEST_CASE("solver reports SAT for CEGIS and batched solving") {
    SolveOptions cegis;
    cegis.cegis = true;
    cegis.cegis_initial_size = 1;
    cegis.cegis_counterexamples = 1;
    const SolveResult cegis_result = solve_dataset(xor_dataset(1), cegis);
    REQUIRE(cegis_result.status == SolveStatus::Sat);
    REQUIRE(cegis_result.program.has_value());
    REQUIRE(cegis_result.mismatch_count == 0);
    REQUIRE(cegis_result.elapsed_seconds >= 0.0);

    SolveOptions batched;
    batched.batch_size = 2;
    const SolveResult batched_result = solve_dataset(xor_dataset(1), batched);
    REQUIRE(batched_result.status == SolveStatus::Sat);
    REQUIRE(batched_result.program.has_value());
    REQUIRE(batched_result.mismatch_count == 0);
}

TEST_CASE("solver reports UNSAT without a program") {
    const SolveResult unsat = solve_dataset(xor_dataset(0), SolveOptions{});
    REQUIRE(unsat.status == SolveStatus::Unsat);
    REQUIRE_FALSE(unsat.program.has_value());
    REQUIRE(unsat.mismatch_count == 0);
}

TEST_CASE("solver propagates unsupported solver errors") {
    SolveOptions options;
    options.solver = "missing-solver";
    REQUIRE_THROWS(solve_dataset(xor_dataset(1), options));
}

TEST_CASE("solver supports alternate encoding flags") {
    SolveOptions options;
    options.encoding.encode_boolean = true;
    options.encoding.balanced_select = true;
    options.encoding.force_useful = true;
    const SolveResult result = solve_dataset(xor_dataset(1), options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.program.has_value());
    REQUIRE(result.mismatch_count == 0);
}

TEST_CASE("solver encodes batches wider than one mask word") {
    ProfileData profile;
    SolveOptions options;
    options.do_all = true;
    options.profile = &profile;
    const SolveResult result = solve_dataset(wide_identity_dataset(), options);
    REQUIRE(profile.packed_examples == 130);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.program.has_value());
    REQUIRE(result.program->outputs == std::vector<int>{1});
    REQUIRE(result.mismatch_count == 0);
}

TEST_CASE("solver records profiling counters and phase timings") {
    ProfileData profile;
    SolveOptions options;
    options.batch_size = 2;
    options.profile = &profile;
    const SolveResult result = solve_dataset(xor_dataset(1), options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(profile.structure_constraints > 0);
    REQUIRE(profile.example_constraints > 0);
    REQUIRE(profile.example_batches == 2);
    REQUIRE(profile.packed_examples == 4);
    REQUIRE(profile.solver_checks >= 1);
    REQUIRE(profile.model_extractions == 1);
    REQUIRE(profile.verification_examples == 4);
    REQUIRE(profile.structure_encoding_seconds >= 0.0);
    REQUIRE(profile.example_packing_seconds >= 0.0);
    REQUIRE(profile.example_encoding_seconds >= 0.0);
    REQUIRE(profile.z3_solve_seconds >= 0.0);
    REQUIRE(profile.model_extraction_seconds >= 0.0);
    REQUIRE(profile.post_processing_seconds >= 0.0);
    REQUIRE(profile.post_processing_runs == 0);
    REQUIRE(profile.packed_verification_seconds >= 0.0);
    REQUIRE(profile.bv_cache_hits > 0);
    REQUIRE(profile.bv_cache_misses > 0);
}

TEST_CASE("solver profiles post-processing when enabled") {
    Dataset dataset;
    dataset.num_inputs = 2;
    dataset.num_outputs = 1;
    dataset.instruction_budget = 2;
    dataset.examples = {
        make_example("00", "0"),
        make_example("01", "1"),
        make_example("10", "1"),
        make_example("11", "0"),
    };

    ProfileData profile;
    SolveOptions options;
    options.profile = &profile;
    options.assumptions.instructions = {
        InstructionAssumption{0, {kOpXor, 1, 2}},
        InstructionAssumption{1, {kOpAnd, kSourceConstantOne, 3}},
    };
    options.assumptions.outputs = {OutputAssumption{0, 4}};
    options.postprocess.enabled = true;

    const SolveResult result = solve_dataset(dataset, options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(profile.post_processing_runs == 1);
    REQUIRE(profile.post_processing_input_length == 2);
    REQUIRE(profile.post_processing_output_length < profile.post_processing_input_length);
    REQUIRE(profile.post_processing_seconds >= 0.0);
}

TEST_CASE("solver applies assumptions before solving") {
    SolveOptions options;
    options.assumptions.instructions.push_back({0, {kOpXor, 1, 2}});
    options.assumptions.outputs.push_back({0, 3});
    const SolveResult result = solve_dataset(xor_dataset(1), options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.program.has_value());
    REQUIRE(result.program->instrs[0].op == kOpXor);
    REQUIRE(result.program->outputs[0] == 3);

    SolveOptions contradictory;
    contradictory.assumptions.instructions.push_back({0, {kOpAnd, 1, 1}});
    const SolveResult unsat = solve_dataset(xor_dataset(1), contradictory);
    REQUIRE(unsat.status == SolveStatus::Unsat);
}

TEST_CASE("solver checks a completely assumed program without the solver") {
    ProfileData profile;
    SolveOptions options;
    options.profile = &profile;
    // Operands are deliberately not in encoding order.
    options.assumptions.instructions = {{0, {kOpXor, 2, 1}}, {1, {kOpAnd, 3, kSourceConstantOne}}};
    options.assumptions.outputs = {{0, 4}};
    const SolveResult result = solve_dataset(xor_dataset(2), options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(result.program.has_value());
    REQUIRE(profile.solver_checks == 0);
    REQUIRE(profile.structure_constraints == 0);
    REQUIRE(verify_program(*result.program, xor_dataset(2).examples, 2, 1).empty());

    SECTION("a wrong program is unsatisfiable") {
        options.assumptions.instructions[0].instr.op = kOpAnd;
        REQUIRE(solve_dataset(xor_dataset(2), options).status == SolveStatus::Unsat);
        REQUIRE(profile.solver_checks == 0);
    }
    SECTION("a program with a forward reference is unsatisfiable") {
        options.assumptions.instructions = {{0, {kOpXor, 1, 4}}, {1, {kOpAnd, kSourceConstantOne, 3}}};
        REQUIRE(solve_dataset(xor_dataset(2), options).status == SolveStatus::Unsat);
        REQUIRE(profile.solver_checks == 0);
    }
    SECTION("the constraints on order and use do not apply to it") {
        // The first instruction is read by nothing, and the second one should come before it.
        options.assumptions.instructions = {{0, {kOpAnd, 1, 2}}, {1, {kOpXor, 1, 2}}};
        options.encoding.force_ordered = true;
        options.encoding.force_useful = true;
        REQUIRE(solve_dataset(xor_dataset(2), options).status == SolveStatus::Sat);
        REQUIRE(profile.solver_checks == 0);
    }
    SECTION("duplicate assumptions are left to the solver") {
        options.assumptions.instructions = {{0, {kOpXor, 1, 2}}, {0, {kOpAnd, 1, 2}}};
        REQUIRE(solve_dataset(xor_dataset(2), options).status == SolveStatus::Unsat);
        REQUIRE(profile.solver_checks > 0);
    }
}

TEST_CASE("solver accepts partial assumptions with operands in either order") {
    ProfileData profile;
    SolveOptions options;
    options.profile = &profile;
    options.assumptions.instructions.push_back({0, {kOpXor, 2, 1}});
    const SolveResult result = solve_dataset(xor_dataset(1), options);
    REQUIRE(result.status == SolveStatus::Sat);
    REQUIRE(profile.solver_checks > 0);
    REQUIRE(result.program->instrs[0].op == kOpXor);
}

TEST_CASE("an assumed gate may read one source twice") {
    // Not expressible in the encoding, but it computes the same as a gate that is.
    Dataset dataset;
    dataset.num_inputs = 2;
    dataset.num_outputs = 1;
    for (unsigned row = 0; row < 4; ++row) {
        Example example;
        for (unsigned input = 0; input < 2; ++input) example.push_input(((row >> input) & 1U) != 0);
        dataset.examples.push_back(std::move(example));
    }
    const std::vector<int> sources = {kSourceConstantOne, 1, 2};
    for (const int op : {kOpAnd, kOpOr, kOpXor}) {
        for (const int source : sources) {
            for (const int wanted : sources) {
                for (const bool complete : {true, false}) {
                    for (const bool lut3 : {false, true}) {
                        INFO("operator " << op << " reads source " << source << " twice, the output is source "
                                         << wanted << (complete ? ", complete" : ", partial")
                                         << (lut3 ? ", tables" : ""));
                        for (unsigned row = 0; row < 4; ++row) {
                            Example &example = dataset.examples[row];
                            example.output_values.clear();
                            example.output_dont_care.clear();
                            example.push_output(wanted == kSourceConstantOne || ((row >> (wanted - 1)) & 1U) != 0);
                        }
                        dataset.instruction_budget = complete ? 1 : 2;
                        SolveOptions options;
                        options.lut3 = lut3;
                        options.assumptions.instructions = {{0, {op, source, source}}};
                        options.assumptions.outputs = {{0, 3}};  // T0
                        const SolveResult result = solve_dataset(dataset, options);
                        REQUIRE((result.status == SolveStatus::Sat) == (op != kOpXor && source == wanted));
                        if (result.program.has_value()) {
                            REQUIRE(verify_program(*result.program, dataset.examples, 2, 1).empty());
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("solver finds a program with assumed instructions that are out of order or unread") {
    // (I0 & I1) | (I2 & I3), whose canonical order starts with I0 & I1
    Dataset dataset;
    dataset.num_inputs = 4;
    dataset.num_outputs = 1;
    dataset.instruction_budget = 3;
    for (unsigned row = 0; row < 16; ++row) {
        Example example;
        for (unsigned input = 0; input < 4; ++input) example.push_input(((row >> input) & 1U) != 0);
        example.push_output((row & 3U) == 3U || (row & 12U) == 12U);
        dataset.examples.push_back(std::move(example));
    }
    SolveOptions options;
    options.encoding.force_ordered = true;
    options.encoding.force_useful = true;
    REQUIRE(solve_dataset(dataset, options).status == SolveStatus::Sat);

    options.assumptions.instructions = {{0, {kOpAnd, 3, 4}}};
    REQUIRE(solve_dataset(dataset, options).status == SolveStatus::Sat);

    options.assumptions.instructions = {{0, {kOpXor, 1, 4}}};
    REQUIRE(solve_dataset(dataset, options).status == SolveStatus::Unsat);  // three more are needed
    dataset.instruction_budget = 4;
    REQUIRE(solve_dataset(dataset, options).status == SolveStatus::Sat);

    options.assumptions.instructions.clear();
    options.assumptions.outputs = {{0, 5}};
    dataset.instruction_budget = 3;
    REQUIRE(solve_dataset(dataset, options).status == SolveStatus::Unsat);  // T0 alone cannot compute it
    // Here it can, and T1 is left unread.
    options.assumptions.outputs = {{0, 3}};
    REQUIRE(solve_dataset(xor_dataset(2), options).status == SolveStatus::Sat);
}

TEST_CASE("the constraints on order and use are the default and keep every budget above the minimum") {
    REQUIRE(SolveOptions{}.encoding.force_ordered);
    REQUIRE(SolveOptions{}.encoding.force_useful);
    for (const bool lut3 : {false, true}) {
        SolveOptions options;
        options.lut3 = lut3;
        for (int budget = 0; budget <= 5; ++budget) {
            INFO("budget " << budget << (lut3 ? " tables" : " gates"));
            REQUIRE(solve_dataset(xor_dataset(budget), options).status ==
                    (budget == 0 ? SolveStatus::Unsat : SolveStatus::Sat));
            // An input as output needs no instruction, and a constant one neither.
            Dataset trivial = wide_identity_dataset();
            trivial.instruction_budget = budget;
            REQUIRE(solve_dataset(trivial, options).status == SolveStatus::Sat);
            for (Example &example : trivial.examples) example.output_values.set();
            REQUIRE(solve_dataset(trivial, options).status == SolveStatus::Sat);
            // Two outputs, one of which needs an instruction
            Dataset pair = xor_dataset(budget);
            pair.num_outputs = 2;
            for (Example &example : pair.examples) example.push_output(example.inputs[0]);
            REQUIRE(solve_dataset(pair, options).status == (budget == 0 ? SolveStatus::Unsat : SolveStatus::Sat));
        }
    }
}

TEST_CASE("the constraints on order and use reach the solver unless they are turned off") {
    const auto constraints = [](SolveOptions options) {
        ProfileData profile;
        options.profile = &profile;
        REQUIRE(solve_dataset(xor_dataset(3), options).status == SolveStatus::Sat);
        return profile.structure_constraints;
    };
    SolveOptions neither;
    neither.encoding.force_ordered = false;
    neither.encoding.force_useful = false;
    SolveOptions ordered = neither;
    ordered.encoding.force_ordered = true;
    SolveOptions useful = neither;
    useful.encoding.force_useful = true;
    REQUIRE(constraints(ordered) > constraints(neither));
    REQUIRE(constraints(useful) > constraints(neither));
    REQUIRE(constraints(SolveOptions{}) > std::max(constraints(ordered), constraints(useful)));

    SolveOptions assumed;
    assumed.assumptions.instructions = {{0, {kOpXor, 1, 2}}};
    REQUIRE(constraints(assumed) == constraints(neither));
}

TEST_CASE("solver gets many examples as counterexamples unless told otherwise") {
    Dataset dataset;
    dataset.num_inputs = 8;
    dataset.num_outputs = 1;
    dataset.instruction_budget = 2;
    for (unsigned row = 0; row < 256; ++row) {
        Example example;
        for (unsigned input = 0; input < 8; ++input) example.push_input(((row >> input) & 1U) != 0);
        example.push_output(((row & 1U) ^ ((row >> 3) & 1U) ^ ((row >> 7) & 1U)) != 0);
        dataset.examples.push_back(std::move(example));
    }
    const auto encoded = [&](const SolveOptions &base) {
        ProfileData profile;
        SolveOptions options = base;
        options.profile = &profile;
        const SolveResult result = solve_dataset(dataset, options);
        REQUIRE(result.status == SolveStatus::Sat);
        REQUIRE(verify_program(*result.program, dataset.examples, 8, 1).empty());
        return profile.packed_examples;
    };
    SolveOptions do_all;
    do_all.do_all = true;
    SolveOptions batches;
    batches.batch_size = 100;
    SolveOptions no_cegis;
    no_cegis.cegis = false;
    SolveOptions cegis;
    cegis.cegis = true;
    REQUIRE(encoded(SolveOptions{}) < 256);
    REQUIRE(encoded(do_all) == 256);
    REQUIRE(encoded(batches) == 256);
    REQUIRE(encoded(no_cegis) == 256);

    dataset.examples.resize(kMaxExamplesAtOnce);
    REQUIRE(encoded(SolveOptions{}) == kMaxExamplesAtOnce);
    REQUIRE(encoded(cegis) < kMaxExamplesAtOnce);
}

TEST_CASE("post-processing and the final proof do not count towards the time limit") {
    DatasetLoadOptions symbolic;
    symbolic.max_materialized_examples = 0;
    const Dataset adder = build_dataset_from_json(default_dataset_selector("adder"), symbolic);
    const SolveResult solved = solve_dataset(adder, SolveOptions{});
    REQUIRE(solved.status == SolveStatus::Sat);

    // The limit is long enough for the check of the assumed program, and over when post-processing has finished.
    PauseAt pause("Post-processing finished", std::chrono::milliseconds(1100));
    std::ostream stream(&pause);
    const Logger logger(log_level::kProgress, stream);
    SolveOptions options;
    options.timeout_seconds = 1.0;
    options.assumptions = assume_all(*solved.program);
    options.logger = &logger;
    options.postprocess.enabled = true;
    options.postprocess.logger = &logger;
    Dataset same_length = adder;
    same_length.instruction_budget = static_cast<int>(solved.program->instrs.size());
    REQUIRE(solve_dataset(same_length, options).status == SolveStatus::Sat);
    REQUIRE(pause.count() == 1);
}

TEST_CASE("solver stops undecided at its time limit") {
    // `gol2` needs 8 gates (see minimality/README.md), so no lucky guess finds a program within the limit, and the
    // proof that there is none takes much longer.
    Dataset hard = build_dataset_from_json(default_dataset_selector("gol2"));
    hard.instruction_budget = 7;
    for (const bool cegis : {false, true}) {
        for (const std::string_view solver : {kSolverSimpleTactic, kSolverZ3}) {
            for (const double seconds : {1e-9, 0.2}) {
                INFO("cegis " << cegis << ", solver " << solver << ", limit " << seconds);
                SolveOptions options;
                options.solver = solver;
                options.cegis = cegis;
                options.timeout_seconds = seconds;
                const SolveResult result = solve_dataset(hard, options);
                REQUIRE(result.status == SolveStatus::Unknown);
                REQUIRE_FALSE(result.program.has_value());
                REQUIRE(result.elapsed_seconds < 30.0);
            }
        }
    }
    // The limit is for all checks together: each of these takes a moment, and all of them take seconds.
    Dataset identity;
    identity.num_inputs = 1;
    identity.num_outputs = 1;
    for (int idx = 0; idx < 2000; ++idx) identity.examples.push_back(make_example({idx % 2 == 0}, {idx % 2 == 0}));
    SolveOptions many_checks;
    many_checks.batch_size = 1;
    many_checks.timeout_seconds = 0.1;
    REQUIRE(solve_dataset(identity, many_checks).status == SolveStatus::Unknown);

    // It also ends the proof of a program that is right on the first examples: no product of two factors is the prime
    // 2^59 - 55.
    const Dataset unproven = build_dataset_from_json({
        {"budget", 0},
        {"num_inputs", 1},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "x"}, {"range", {2, 1000000000}}},
                                          nlohmann::json{{"var", "y"}, {"range", {2, 1000000000}}}})},
        {"inputs", {"bit(x * y == 576460752303423433)"}},
        {"outputs", {"bit(0)"}},
    });
    SolveOptions short_proof;
    short_proof.timeout_seconds = 0.2;
    REQUIRE(solve_dataset(unproven, short_proof).status == SolveStatus::Unknown);

    SolveOptions generous;
    generous.timeout_seconds = 1e300;
    REQUIRE(solve_dataset(xor_dataset(1), generous).status == SolveStatus::Sat);
    REQUIRE(solve_dataset(xor_dataset(0), generous).status == SolveStatus::Unsat);

    // The proof of a completely assumed program counts as well.
    DatasetLoadOptions symbolic;
    symbolic.max_materialized_examples = 0;
    const Dataset adder = build_dataset_from_json(default_dataset_selector("adder"), symbolic);
    const SolveResult solved = solve_dataset(adder, SolveOptions{});
    REQUIRE(solved.status == SolveStatus::Sat);
    SolveOptions check;
    check.assumptions = assume_all(*solved.program);
    Dataset same_length = adder;
    same_length.instruction_budget = static_cast<int>(solved.program->instrs.size());
    REQUIRE(solve_dataset(same_length, check).status == SolveStatus::Sat);
    check.timeout_seconds = 1e-9;
    REQUIRE(solve_dataset(same_length, check).status == SolveStatus::Unknown);
}

TEST_CASE("solver exports SMT2 with structure, assumptions, and examples") {
    SolveOptions options;
    options.batch_size = 2;
    options.assumptions.instructions.push_back({0, {kOpXor, 1, 2}});
    options.assumptions.outputs.push_back({0, 3});

    const std::string smt2 = make_smt2(xor_dataset(1), options);
    REQUIRE(smt2.contains("OP_0"));
    REQUIRE(smt2.contains("S1_0"));
    REQUIRE(smt2.contains("OUT_0_idx"));
    REQUIRE(smt2.contains("b0"));
    REQUIRE(smt2.contains("b1"));
    REQUIRE(smt2.contains("assert"));
}

TEST_CASE("solver exports DIMACS CNF") {
    SolveOptions options;
    options.batch_size = 2;
    const std::string dimacs = make_dimacs(xor_dataset(1), options);
    REQUIRE(dimacs.contains("p cnf "));
    REQUIRE(dimacs.contains("c "));
}
