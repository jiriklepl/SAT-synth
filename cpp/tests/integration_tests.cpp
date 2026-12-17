#include "cli.hpp"
#include "dataset_json.hpp"
#include "datasets.hpp"
#include "program.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using nlohmann::json;

struct TempFile {
    std::filesystem::path path;

    TempFile(const std::string &content, const std::string &suffix) {
        static std::atomic<unsigned long long> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        path = std::filesystem::temp_directory_path() /
               ("sat_synth_integration_" + std::to_string(id) + suffix);
        std::ofstream out(path);
        REQUIRE(static_cast<bool>(out));
        out << content;
    }

    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;

    TempFile(TempFile &&other) noexcept = delete;
    TempFile &operator=(TempFile &&other) noexcept = delete;

    ~TempFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

struct CliRunResult {
    int returncode = 0;
    std::string stdout_text;
    std::string stderr_text;
};

CliRunResult invoke_cli_args(const std::vector<std::string> &args, const std::string &stdin_text = {}) {
    std::vector<std::string> full_args;
    full_args.reserve(args.size() + 1);
    full_args.emplace_back("sat_synth_cpp");
    for (const auto &arg : args) {
        full_args.emplace_back(arg);
    }
    std::vector<char *> argv;
    argv.reserve(full_args.size());
    for (auto &arg : full_args) {
        argv.emplace_back(arg.data());
    }

    std::istringstream in(stdin_text);
    std::ostringstream out;
    std::ostringstream err;
    const int rc = run_cli(static_cast<int>(argv.size()), argv.data(), in, out, err);
    return {.returncode = rc, .stdout_text = out.str(), .stderr_text = err.str()};
}

CliRunResult invoke_cli_dataset(const json &dataset_json, const std::vector<std::string> &extra_args = {},
                                const std::string &stdin_text = {}) {
    const TempFile dataset_file(dataset_json.dump(), ".json");
    std::vector<std::string> args = {"--dataset", dataset_file.path.string()};
    args.insert(args.end(), extra_args.begin(), extra_args.end());
    return invoke_cli_args(args, stdin_text);
}

Program parse_emitted_program(const std::string &text, int num_inputs, int num_outputs) {
    return parse_program(text, num_inputs, num_outputs);
}

std::vector<Example> examples_from_json(const json &examples_json) {
    std::vector<Example> result;
    for (const auto &ex : examples_json) {
        Example item;
        for (const auto &v : ex.at("inputs")) {
            item.push_input(v.is_boolean() ? v.get<bool>() : (v.get<int>() != 0));
        }
        for (const auto &v : ex.at("outputs")) {
            if (v.is_null()) {
                item.push_output(std::nullopt);
            } else {
                item.push_output(v.is_boolean() ? v.get<bool>() : (v.get<int>() != 0));
            }
        }
        result.emplace_back(std::move(item));
    }
    return result;
}

void assert_cli_solves(const json &dataset_json, const std::vector<std::string> &extra_args = {}) {
    const CliRunResult res = invoke_cli_dataset(dataset_json, extra_args);
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.returncode == 0);
    const int num_inputs = dataset_json.at("num_inputs").get<int>();
    const int num_outputs = dataset_json.at("num_outputs").get<int>();
    const Program program = parse_emitted_program(res.stdout_text, num_inputs, num_outputs);
    const std::vector<Example> examples = examples_from_json(dataset_json.at("examples"));
    REQUIRE(verify_program(program, examples, num_inputs, num_outputs).empty());
}

json make_xor_dataset(int instruction_budget = 1) {
    return {
        {"num_inputs", 2},
        {"num_outputs", 1},
        {"budget", instruction_budget},
        {"examples",
         {
             {{"inputs", {false, false}}, {"outputs", {false}}},
             {{"inputs", {false, true}}, {"outputs", {true}}},
             {{"inputs", {true, false}}, {"outputs", {true}}},
             {{"inputs", {true, true}}, {"outputs", {false}}},
         }},
    };
}

}  // namespace

TEST_CASE("CLI --help prints usage and returns 0") {
    const CliRunResult res = invoke_cli_args({"--help"});
    REQUIRE(res.returncode == 0);
    REQUIRE(res.stdout_text.contains("Usage: sat_synth_cpp"));
}

TEST_CASE("CLI solves XOR with CEGIS") {
    assert_cli_solves(make_xor_dataset(1),
                      {"--cegis", "--cegis-initial-size", "1", "--cegis-counterexamples", "1", "--no-shuffle"});
}

TEST_CASE("CLI solves a Dataset with don't-care outputs") {
    const json dataset = {
        {"num_inputs", 1},
        {"num_outputs", 1},
        {"budget", 0},
        {"examples", {{{"inputs", {false}}, {"outputs", {nullptr}}}}},
    };
    assert_cli_solves(dataset);
}

TEST_CASE("CLI solves with encoding flags") {
    const json dataset = {
        {"num_inputs", 2},
        {"num_outputs", 1},
        {"budget", 1},
        {"examples",
         {
             {{"inputs", {false, false}}, {"outputs", {false}}},
             {{"inputs", {false, true}}, {"outputs", {true}}},
             {{"inputs", {true, false}}, {"outputs", {true}}},
             {{"inputs", {true, true}}, {"outputs", {true}}},
         }},
    };
    assert_cli_solves(dataset, {"--force-ordered"});
    assert_cli_solves(dataset, {"--force-useful"});
    assert_cli_solves(dataset, {"--encode-boolean"});
    assert_cli_solves(dataset, {"--balanced-select"});
}

TEST_CASE("CLI UNSAT returns non-zero exit code") {
    const json dataset = {
        {"num_inputs", 1},
        {"num_outputs", 1},
        {"budget", 0},
        {"examples",
         {
             {{"inputs", {false}}, {"outputs", {false}}},
             {{"inputs", {false}}, {"outputs", {true}}},
         }},
    };
    const CliRunResult res = invoke_cli_dataset(dataset);
    REQUIRE(res.returncode != 0);
}

TEST_CASE("CLI solves the adder given by type and as a built-in Dataset") {
    const json dataset = {{"type", "adder"}, {"num_inputs", 2}, {"budget", 2}};
    const Dataset expected = build_dataset_from_json(dataset);
    const CliRunResult res = invoke_cli_dataset(dataset, {"--no-shuffle"});
    INFO("stderr: " << res.stderr_text);
    REQUIRE(res.returncode == 0);
    const Program prog = parse_emitted_program(res.stdout_text, expected.num_inputs, expected.num_outputs);
    REQUIRE(verify_program(prog, expected.examples, expected.num_inputs, expected.num_outputs).empty());

    const Dataset builtin_adder = build_dataset_from_json(default_dataset_selector("adder"));
    const CliRunResult dataset_res = invoke_cli_args(
        {"--dataset", "adder", "--cegis", "--cegis-initial-size", "2", "--cegis-counterexamples", "2", "--no-shuffle"});
    INFO("stderr: " << dataset_res.stderr_text);
    REQUIRE(dataset_res.returncode == 0);
    const Program builtin_prog =
        parse_emitted_program(dataset_res.stdout_text, builtin_adder.num_inputs, builtin_adder.num_outputs);
    REQUIRE(verify_program(builtin_prog, builtin_adder.examples, builtin_adder.num_inputs, builtin_adder.num_outputs)
                .empty());
}

TEST_CASE("CLI handles --assume from file, stdin, contradictory assumptions, and missing file") {
    const json dataset = make_xor_dataset(1);

    SECTION("assume file") {
        const TempFile assume_file("# fixed xor\nT0: XOR(I0, I1)\nOUT0: T0\n", ".txt");
        assert_cli_solves(dataset, {"--assume", assume_file.path.string()});
    }

    SECTION("assume stdin") {
        const CliRunResult res = invoke_cli_dataset(dataset, {"--assume", "-"}, "T0: XOR(I0, I1)\nOUT0: T0\n");
        INFO("stderr: " << res.stderr_text);
        REQUIRE(res.returncode == 0);
        const Program prog = parse_emitted_program(res.stdout_text, 2, 1);
        const std::vector<Example> examples = examples_from_json(dataset.at("examples"));
        REQUIRE(verify_program(prog, examples, 2, 1).empty());
    }

    SECTION("contradictory assumptions return non-zero") {
        const TempFile assume_file("T0: AND(I0, I0)\nOUT0: T0\n", ".txt");
        const CliRunResult res = invoke_cli_dataset(dataset, {"--assume", assume_file.path.string()});
        REQUIRE(res.returncode != 0);
    }

    SECTION("missing assume file returns exit code 2") {
        const CliRunResult res = invoke_cli_dataset(dataset, {"--assume", "/tmp/missing-sat-synth-assume-file.txt"});
        REQUIRE(res.returncode == 2);
        REQUIRE(res.stderr_text.contains("Assume file not found"));
    }
}

TEST_CASE("CLI exports SMT2, DIMACS, and BLIF formats and validates export constraints") {
    const json dataset = make_xor_dataset(1);

    SECTION("--make-smt2 outputs SMT-LIB2") {
        const CliRunResult res = invoke_cli_dataset(dataset, {"--make-smt2", "--batch-size", "2", "--no-shuffle"});
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stdout_text.contains("OP_0"));
        REQUIRE(res.stdout_text.contains("OUT_0_idx"));
        REQUIRE(res.stdout_text.contains("assert"));
        REQUIRE(res.stdout_text.contains("b0"));
        REQUIRE(res.stdout_text.contains("b1"));
        REQUIRE_FALSE(res.stdout_text.contains("T0:"));
    }

    SECTION("--make-smt2 accepts assumptions") {
        const TempFile assume_file("T0: XOR(I0, I1)\nOUT0: T0\n", ".txt");
        const CliRunResult res = invoke_cli_dataset(dataset, {"--make-smt2", "--assume", assume_file.path.string()});
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stdout_text.contains("OP_0"));
        REQUIRE(res.stdout_text.contains("OUT_0_idx"));
    }

    SECTION("--cegis with --make-smt2 or --make-dimacs is rejected") {
        const CliRunResult smt2_res = invoke_cli_dataset(dataset, {"--cegis", "--make-smt2"});
        REQUIRE(smt2_res.returncode == 2);
        REQUIRE(smt2_res.stderr_text.find("--cegis cannot be combined with --make-smt2 or --make-dimacs") !=
                std::string::npos);

        const CliRunResult dimacs_res = invoke_cli_dataset(dataset, {"--cegis", "--make-dimacs"});
        REQUIRE(dimacs_res.returncode == 2);
        REQUIRE(dimacs_res.stderr_text.find("--cegis cannot be combined with --make-smt2 or --make-dimacs") !=
                std::string::npos);
    }

    SECTION("--make-dimacs outputs CNF") {
        const CliRunResult res = invoke_cli_dataset(dataset, {"--make-dimacs", "--batch-size", "2", "--no-shuffle"});
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stdout_text.contains("p cnf "));
        REQUIRE_FALSE(res.stdout_text.contains("T0:"));
    }

    SECTION("--make-blif outputs the dataset's examples and rejects don't-care outputs") {
        const CliRunResult res = invoke_cli_dataset(dataset, {"--make-blif"});
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stdout_text.contains(".model dataset\n"));
        REQUIRE(res.stdout_text.contains(".inputs I0 I1"));
        REQUIRE(res.stdout_text.contains(".outputs OUT0"));
        REQUIRE(res.stdout_text.contains("01 1"));
        REQUIRE(res.stdout_text.contains("10 1"));
        REQUIRE_FALSE(res.stdout_text.contains("T0:"));

        const json dc_dataset = {
            {"num_inputs", 1},
            {"num_outputs", 1},
            {"budget", 0},
            {"examples", {{{"inputs", {false}}, {"outputs", {nullptr}}}}},
        };
        const CliRunResult dc_res = invoke_cli_dataset(dc_dataset, {"--make-blif"});
        REQUIRE(dc_res.returncode == 2);
        REQUIRE(dc_res.stderr_text.contains("Cannot export BLIF with don't-care outputs"));
    }

    SECTION("--output-blif emits solved program") {
        const CliRunResult res =
            invoke_cli_dataset(dataset, {"--output-blif", "--assume", "-"}, "T0: XOR(I0, I1)\nOUT0: T0\n");
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stdout_text.contains(".model synth_program"));
        REQUIRE(res.stdout_text.contains(".names I0 I1 T0"));
        REQUIRE(res.stdout_text.contains("10 1"));
        REQUIRE(res.stdout_text.contains("01 1"));
        REQUIRE(res.stdout_text.contains(".names T0 OUT0"));
        REQUIRE_FALSE(res.stdout_text.contains("T0:"));
    }
}

TEST_CASE("CLI post-processing workflows shorten programs and preserve semantics") {
    const json xor2 = make_xor_dataset(2);
    const std::vector<Example> xor_examples = examples_from_json(xor2.at("examples"));

    SECTION("mask post-processing shortens redundant assumed program") {
        const CliRunResult res = invoke_cli_dataset(
            xor2, {"--assume", "-", "--post-process", "--no-shuffle"}, "T0: XOR(I0, I1)\nT1: AND(1, T0)\nOUT0: T1\n");
        REQUIRE(res.returncode == 0);
        const Program prog = parse_emitted_program(res.stdout_text, 2, 1);
        REQUIRE(prog.instrs.size() < 2);
        REQUIRE(verify_program(prog, xor_examples, 2, 1).empty());
    }

    SECTION("--output-blif uses post-processed program") {
        const CliRunResult res = invoke_cli_dataset(xor2, {"--output-blif", "--post-process", "--assume", "-"},
                                                    "T0: XOR(I0, I1)\nT1: AND(1, T0)\nOUT0: T1\n");
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stdout_text.contains(".model synth_program"));
        REQUIRE(res.stdout_text.contains(".names I0 I1 T0"));
        REQUIRE(res.stdout_text.contains(".names T0 OUT0"));
        REQUIRE_FALSE(res.stdout_text.contains("T1"));
        REQUIRE_FALSE(res.stdout_text.contains("T0:"));
    }

    SECTION("resynthesis post-processing shortens assumed program and works with --output-blif") {
        const json resynth_dataset = {
            {"num_inputs", 3},
            {"num_outputs", 1},
            {"budget", 2},
            {"examples",
             {
                 {{"inputs", {false, false, false}}, {"outputs", {false}}},
                 {{"inputs", {false, false, true}}, {"outputs", {true}}},
                 {{"inputs", {false, true, false}}, {"outputs", {false}}},
                 {{"inputs", {false, true, true}}, {"outputs", {true}}},
                 {{"inputs", {true, false, true}}, {"outputs", {true}}},
                 {{"inputs", {true, true, false}}, {"outputs", {true}}},
                 {{"inputs", {true, true, true}}, {"outputs", {true}}},
             }},
        };
        const std::vector<Example> resynth_examples = examples_from_json(resynth_dataset.at("examples"));
        const CliRunResult res = invoke_cli_dataset(
            resynth_dataset,
            {"--assume", "-", "--post-process", "--post-process-resynthesis-max-instructions", "2", "--no-shuffle"},
            "T0: AND(I0, I1)\nT1: OR(I2, T0)\nOUT0: T1\n");
        REQUIRE(res.returncode == 0);
        const Program prog = parse_emitted_program(res.stdout_text, 3, 1);
        REQUIRE(prog.instrs.size() < 2);
        REQUIRE(verify_program(prog, resynth_examples, 3, 1).empty());

        const CliRunResult blif_res = invoke_cli_dataset(
            resynth_dataset,
            {"--output-blif", "--post-process", "--post-process-resynthesis-max-instructions", "2", "--assume", "-"},
            "T0: AND(I0, I1)\nT1: OR(I2, T0)\nOUT0: T1\n");
        REQUIRE(blif_res.returncode == 0);
        REQUIRE(blif_res.stdout_text.contains(".model synth_program"));
        REQUIRE(blif_res.stdout_text.contains(".names T0 OUT0"));
        REQUIRE_FALSE(blif_res.stdout_text.contains("T1"));
    }

    SECTION("score phases, replace patience, and random score reproducibility") {
        const json identity_dataset = {
            {"num_inputs", 1},
            {"num_outputs", 1},
            {"budget", 1},
            {"examples",
             {
                 {{"inputs", {false}}, {"outputs", {false}}},
                 {{"inputs", {true}}, {"outputs", {true}}},
             }},
        };
        const CliRunResult phase_res = invoke_cli_dataset(
            identity_dataset,
            {"--assume", "-", "--post-process", "--post-process-score", "-program-length;program-length",
             "--no-shuffle"},
            "T0: AND(1, I0)\nOUT0: T0\n");
        REQUIRE(phase_res.returncode == 0);
        const Program id_prog = parse_emitted_program(phase_res.stdout_text, 1, 1);
        REQUIRE(id_prog.instrs.empty());

        const CliRunResult rand1 = invoke_cli_dataset(
            xor2,
            {"--assume", "-", "--post-process", "--post-process-score", "random", "--post-process-beam-rounds", "1",
             "--seed", "19", "--no-shuffle"},
            "T0: XOR(I0, I1)\nT1: AND(1, T0)\nOUT0: T1\n");
        const CliRunResult rand2 = invoke_cli_dataset(
            xor2,
            {"--assume", "-", "--post-process", "--post-process-score", "random", "--post-process-beam-rounds", "1",
             "--seed", "19", "--no-shuffle"},
            "T0: XOR(I0, I1)\nT1: AND(1, T0)\nOUT0: T1\n");
        REQUIRE(rand1.returncode == 0);
        REQUIRE(rand2.returncode == 0);
        REQUIRE(rand1.stdout_text == rand2.stdout_text);
    }
}

TEST_CASE("CLI dataset listing and dumping") {
    const CliRunResult list_res = invoke_cli_args({"--list-datasets"});
    REQUIRE(list_res.returncode == 0);
    REQUIRE(list_res.stdout_text.contains("adder\n"));
    REQUIRE(list_res.stdout_text.contains("gol\n"));
    REQUIRE(list_res.stdout_text.contains("traffic\n"));

    for (const char *name : {"adder", "gol", "gol1", "gol2", "sloppy-adder", "sloppy-adder3", "life-compressed",
                                    "maze-compressed", "brian-compressed", "fire-compressed", "wire-compressed",
                                    "excitable-compressed", "cyclic-compressed", "critters", "traffic"}) {
        const CliRunResult dump_res = invoke_cli_args({"--dataset", name, "--dump-dataset"});
        INFO("dataset=" << name << " stderr=" << dump_res.stderr_text);
        REQUIRE(dump_res.returncode == 0);
        const json dumped = json::parse(dump_res.stdout_text);
        REQUIRE(dumped.contains("num_inputs"));
        REQUIRE(dumped.contains("num_outputs"));
        REQUIRE(dumped.contains("examples"));
        REQUIRE_FALSE(dumped.at("examples").empty());
    }
}

TEST_CASE("CLI says that a dataset file ends in .json when --dataset is neither a built-in name nor such a file") {
    for (const char *dataset : {"./sel.txt", "x.JSON"}) {
        const CliRunResult res = invoke_cli_args({"--dataset", dataset});
        REQUIRE(res.returncode == 2);
        REQUIRE(res.stderr_text == std::string("unknown dataset: ") + dataset + "; a dataset file must end in .json\n");
    }
}

TEST_CASE("CLI refuses to export a quantified Dataset too large to unroll") {
    const json dataset = json::parse(R"json({
        "num_inputs": 3, "num_outputs": 1, "budget": 2,
        "forall": [{"var": "x", "range": [0, 8]}],
        "inputs": ["bits(x, 3)"], "outputs": ["bit(x == 0)"]
    })json");
    const CliRunResult res = invoke_cli_dataset(dataset, {"--dump-dataset", "--max-materialized-examples", "4"});
    INFO("stderr=" << res.stderr_text);
    REQUIRE(res.returncode != 0);
    REQUIRE(res.stderr_text.contains(
        "the quantified dataset has up to 8 examples, which exceeds --max-materialized-examples (4)"));
}

TEST_CASE("CLI profiling, verbosity, and symbolic CEGIS end-to-end") {
    const json xor1 = make_xor_dataset(1);

    SECTION("default, quiet, and verbose logging") {
        const CliRunResult def_res = invoke_cli_dataset(xor1, {"--no-shuffle"});
        REQUIRE(def_res.returncode == 0);
        REQUIRE(def_res.stderr_text.contains("Built program structure for an instruction budget of 1"));
        REQUIRE(def_res.stderr_text.contains("SAT in "));

        const CliRunResult quiet_res = invoke_cli_dataset(xor1, {"--quiet", "--profile", "--no-shuffle"});
        REQUIRE(quiet_res.returncode == 0);
        REQUIRE_FALSE(quiet_res.stderr_text.contains("Built program structure"));
        REQUIRE_FALSE(quiet_res.stderr_text.contains("SAT in "));
        REQUIRE(quiet_res.stderr_text.contains("PROFILE dataset_loading_seconds="));
        REQUIRE_FALSE(quiet_res.stderr_text.contains("dataset_generation_seconds"));

        const CliRunResult verb_res = invoke_cli_dataset(
            xor1, {"-v", "--cegis", "--cegis-initial-size", "1", "--cegis-counterexamples", "1", "--no-shuffle"});
        REQUIRE(verb_res.returncode == 0);
        REQUIRE(verb_res.stderr_text.contains(
            "Loaded dataset with 4 examples, 2 inputs, 1 outputs, and an instruction budget of 1"));
        REQUIRE(verb_res.stderr_text.contains("Solving with solver="));
        REQUIRE(verb_res.stderr_text.contains("CEGIS starting with 1/4 examples"));
        REQUIRE(verb_res.stderr_text.contains("CEGIS added "));
    }

    SECTION("the verbose log names the kind of Instruction, not gates, for lookup tables") {
        const CliRunResult res = invoke_cli_dataset(xor1, {"-v", "--lut3", "--no-shuffle"});
        INFO("stderr: " << res.stderr_text);
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stderr_text.contains(", instructions=lut3"));
        REQUIRE_FALSE(res.stderr_text.contains("gates="));
    }

    SECTION("trace logging and profile counters for post-processing") {
        const json xor2 = make_xor_dataset(2);
        const CliRunResult res = invoke_cli_dataset(
            xor2,
            {"-vv", "--assume", "-", "--post-process", "--post-process-resynthesis-max-instructions", "2", "--profile",
             "--no-shuffle"},
            "T0: XOR(I0, I1)\nT1: AND(1, T0)\nOUT0: T1\n");
        REQUIRE(res.returncode == 0);
        REQUIRE(res.stderr_text.contains("Post-process phase 1/1"));
        REQUIRE(res.stderr_text.contains("Post-process round 1"));
        REQUIRE(res.stderr_text.contains("PROFILE post_processing_runs=1"));
        REQUIRE(res.stderr_text.contains("PROFILE post_processing_input_length=2"));
        REQUIRE(res.stderr_text.contains("PROFILE post_processing_output_length=1"));
        REQUIRE(res.stderr_text.contains("PROFILE post_processing_candidates_rejected="));
        REQUIRE_FALSE(res.stderr_text.contains("_instructions="));
        REQUIRE_FALSE(res.stderr_text.contains("refuted"));
        REQUIRE(std::regex_search(res.stderr_text,
                                  std::regex("PROFILE post_processing_substitution_candidates_considered=[1-9]")));
        REQUIRE(std::regex_search(res.stderr_text,
                                  std::regex("PROFILE post_processing_resynthesis_candidates_considered=[1-9]")));
    }

    SECTION("symbolic CEGIS and post-processing via --max-materialized-examples") {
        const Dataset full_adder = build_dataset_from_json(default_dataset_selector("adder"));
        const CliRunResult res = invoke_cli_args({
            "--dataset",
            "adder",
            "--budget",
            "6",
            "--max-materialized-examples",
            "2",
            "--cegis-initial-size",
            "2",
            "--post-process",
            "--profile",
        });
        INFO("stderr: " << res.stderr_text);
        REQUIRE(res.returncode == 0);
        REQUIRE(std::regex_search(res.stderr_text, std::regex("PROFILE symbolic_verifier_checks=[1-9]")));
        const Program prog = parse_emitted_program(res.stdout_text, full_adder.num_inputs, full_adder.num_outputs);
        REQUIRE(verify_program(prog, full_adder.examples, full_adder.num_inputs, full_adder.num_outputs).empty());
    }
}
