#include "cli.hpp"

#include "assumptions.hpp"
#include "dataset_json.hpp"
#include "datasets.hpp"
#include "logging.hpp"
#include "postprocess.hpp"
#include "profile.hpp"
#include "program.hpp"
#include "solver.hpp"
#include "string_utils.hpp"

#include <cxxopts.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <format>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

[[noreturn]] void usage_error(const std::string &message) {
    throw std::runtime_error(message);
}

// The value of the count option `name`, which has to be at least `minimum`.
std::size_t count_option(const cxxopts::ParseResult &parsed, const std::string &name, std::size_t minimum = 0) {
    const int value = parsed[name].as<int>();
    if (std::cmp_less(value, minimum)) {
        usage_error(minimum == 0 ? std::format("--{} must be non-negative", name)
                                 : std::format("--{} must be at least {}", name, minimum));
    }
    return static_cast<std::size_t>(value);
}

// The value of the option `name`, a number of seconds. The number has to be all of the text, so that `1m` is not taken
// for one second.
double seconds_option(const cxxopts::ParseResult &parsed, const std::string &name) {
    const std::string &text = parsed[name].as<std::string>();
    double value = 0.0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !(value >= 0.0)) {
        usage_error(std::format("--{} must be a non-negative number of seconds: {}", name, text));
    }
    return value;
}

std::vector<PostProcessScorePhase> parse_post_process_score(std::string_view value) {
    std::vector<PostProcessScorePhase> phases;
    for (const auto raw_phase : split_view_preserving_empty(value, ';')) {
        const auto phase_text = trim_view(raw_phase);
        if (phase_text.empty()) usage_error("--post-process-score contains an empty phase");
        PostProcessScorePhase phase;
        for (const auto raw_metric : split_view_preserving_empty(phase_text, ',')) {
            auto metric_text = trim_view(raw_metric);
            if (metric_text.empty()) usage_error("--post-process-score contains an empty metric");
            bool descending = false;
            if (metric_text.front() == '-') {
                descending = true;
                metric_text.remove_prefix(1);
                metric_text = trim_view(metric_text);
            }
            if (metric_text.empty()) usage_error("--post-process-score contains an empty metric");
            try {
                phase.push_back(
                    {.metric = post_process_score_metric_by_name(metric_text), .descending = descending});
            } catch (const std::exception &) {
                usage_error(std::format("Unsupported --post-process-score metric: {}", metric_text));
            }
        }
        phases.push_back(std::move(phase));
    }
    if (phases.empty()) usage_error("--post-process-score must specify at least one metric");
    return phases;
}

cxxopts::Options make_options() {
    cxxopts::Options options("sat_synth_cpp", "Synthesize a logic program with z3");
    // The defaults are those of `CliOptions`.
    const CliOptions defaults;
    const auto count = [](std::size_t value) { return cxxopts::value<int>()->default_value(std::to_string(value)); };
    const auto size = [](std::size_t value) {
        return cxxopts::value<std::size_t>()->default_value(std::to_string(value));
    };
    const std::string default_score(post_process_score_metric_name(PostProcessScoreMetric::ProgramLength));
    const std::string resynthesis_window_help =
        std::format("Most instructions in a resynthesis window (default: {}, or {} with --lut3)",
                    kDefaultResynthesisMaxInstructions, kDefaultLutResynthesisMaxInstructions);
    const std::string cegis_help =
        std::format("Use counterexample-guided solving; the default for more than {} examples, =false turns it off",
                    kMaxExamplesAtOnce);
    const auto on = [] { return cxxopts::value<bool>()->default_value("true"); };
    const std::string solver_help =
        std::format("Solver to use: {}, {}, {}", kSolverZ3, kSolverSimpleTactic, kSolverCtxSimplifyTactic);
    // clang-format off
    options.add_options()
        ("dataset", "A built-in dataset, or a dataset JSON file ending in .json", cxxopts::value<std::string>())
        ("assume", "Path to a program text file whose instructions and outputs are fixed (a complete program is only checked), or - for stdin", cxxopts::value<std::string>())
        ("list-datasets", "List built-in datasets")
        ("dump-dataset", "Print the dataset as JSON and exit")
        ("make-smt2", "Output the problem in SMT-LIB2 format and exit")
        ("make-dimacs", "Output the problem in DIMACS CNF format and exit")
        ("make-blif", "Output the dataset in BLIF format and exit")
        ("output-blif", "Output the found program in BLIF format")
        ("post-process", "Shorten the solved program by local search")
        ("post-process-beam-width", "Maximum post-processing beam width", count(defaults.post_process_beam_width))
        ("post-process-beam-rounds", "Maximum post-processing rounds per score phase; 0 means unlimited", count(defaults.post_process_beam_rounds))
        ("post-process-plateau-rounds", "Consecutive rounds without improvement before a score phase stops; 0 means unlimited, but then the search ends where it gets stuck instead of going back", count(defaults.post_process_plateau_rounds))
        ("post-process-beam-candidates", "Maximum candidates per generator and beam state; 0 means unlimited", count(defaults.post_process_beam_candidates))
        ("post-process-score", "Comma-separated post-processing score metrics; use ; for phases and -metric for descending", cxxopts::value<std::string>()->default_value(default_score))
        ("post-process-replace-patience", "Replacement candidates per instruction; 0 means unlimited", count(defaults.post_process_replace_patience))
        ("post-process-resynthesis-max-instructions", resynthesis_window_help, cxxopts::value<int>())
        ("post-process-resynthesis-patience", "Maximum resynthesized windows per beam state; 0 means unlimited", count(defaults.post_process_resynthesis_patience))
        ("generator-timeout", "Maximum seconds spent in each post-process candidate generator; 0 means unlimited", cxxopts::value<std::string>()->default_value("0"))
        ("budget", "Override the dataset's instruction budget", cxxopts::value<int>())
        ("solver", solver_help, cxxopts::value<std::string>()->default_value(defaults.solver))
        ("encode-boolean", "Enable boolean source/output selection encoding")
        ("balanced-select", "Use balanced ITE trees for source/output selectors")
        ("force-ordered", "Search only programs whose instructions are in one canonical order; =false turns it off, and so does --assume", on())
        ("force-useful", "Require every instruction to feed a later instruction or output; =false turns it off, and so does --assume", on())
        ("lut3", "Synthesize and post-process with three-input lookup tables (LUT3) in place of two-input gates")
        ("lut3-expressions", "Write lookup tables as logic expressions of their operands a, b, c, as in LUT3(a ^ b ^ c, ...), instead of bytes")
        ("batch-size", "Number of examples to add per encoded batch", cxxopts::value<std::size_t>())
        ("do-all", "Synthesize for all example batches at once")
        ("cegis", cegis_help)
        ("cegis-initial-size", "Initial number of examples for counterexample-guided solving", size(defaults.cegis_initial_size))
        ("cegis-counterexamples", "Maximum counterexamples to add per CEGIS iteration", size(defaults.cegis_counterexamples))
        ("timeout", "Maximum seconds for the search for a program, which then ends undecided; 0 means unlimited", cxxopts::value<std::string>()->default_value("0"))
        ("max-materialized-examples", "Largest quantified dataset to unroll into explicit examples; bigger domains are solved symbolically with CEGIS", cxxopts::value<std::size_t>())
        ("no-shuffle", "Disable shuffling of examples")
        ("seed", "Seed for shuffling examples", cxxopts::value<unsigned>()->default_value(std::to_string(defaults.seed)))
        ("quiet", "Suppress informational output")
        ("v,verbose", "Increase human-readable progress logging; repeat for trace output")
        ("profile", "Print C++ phase timings and counters to stderr")
        ("h,help", "Print usage");
    // clang-format on
    return options;
}

// The selector of the built-in Dataset `name`. An unknown name may be meant as a dataset file, which must end in .json.
nlohmann::json builtin_dataset_selector(const std::string &name) {
    if (!std::ranges::contains(available_dataset_names(), name)) {
        usage_error(std::format("unknown dataset: {}; a dataset file must end in .json", name));
    }
    return default_dataset_selector(name);
}

bool exports_full_dataset(const CliOptions &cli) {
    return cli.dump_dataset || cli.make_blif || cli.make_smt2 || cli.make_dimacs;
}

Dataset load_requested_dataset(const CliOptions &cli) {
    DatasetLoadOptions load_options;
    load_options.max_materialized_examples =
        cli.max_materialized_examples.value_or(exports_full_dataset(cli) ? kExportMaxMaterializedExamples
                                                                         : kDefaultMaxMaterializedExamples);
    load_options.basis_size = std::max(cli.cegis_initial_size, kDefaultBasisSize);
    load_options.seed = cli.seed;
    Dataset dataset = is_dataset_file(cli.dataset)
                          ? load_dataset_file(cli.dataset, load_options)
                          : build_dataset_from_json(builtin_dataset_selector(cli.dataset), load_options);
    if (exports_full_dataset(cli) && !dataset.fully_materialized) {
        throw std::runtime_error(std::format("the quantified dataset has up to {} examples, which exceeds "
                                             "--max-materialized-examples ({}); it cannot be exported without "
                                             "unrolling",
                                             dataset.domain_size, load_options.max_materialized_examples));
    }
    if (cli.budget.has_value()) dataset.instruction_budget = *cli.budget;
    if (dataset.instruction_budget < 0) throw std::runtime_error("--budget must be non-negative");
    return dataset;
}

SolveOptions make_solve_options(const CliOptions &cli, const Logger &logger) {
    return {
        .solver = cli.solver,
        .encoding = {.encode_boolean = cli.encode_boolean,
                     .force_ordered = cli.force_ordered,
                     .force_useful = cli.force_useful,
                     .balanced_select = cli.balanced_select},
        .assumptions = {},
        .lut3 = cli.lut3,
        .batch_size = cli.batch_size,
        .do_all = cli.do_all,
        .cegis = cli.cegis,
        .cegis_initial_size = cli.cegis_initial_size,
        .cegis_counterexamples = cli.cegis_counterexamples,
        .timeout_seconds = cli.timeout > 0.0 ? std::optional(cli.timeout) : std::nullopt,
        .postprocess =
            {
                .enabled = cli.post_process,
                .beam_width = cli.post_process_beam_width,
                .beam_rounds = cli.post_process_beam_rounds,
                .plateau_rounds = cli.post_process_plateau_rounds,
                .beam_candidates = cli.post_process_beam_candidates,
                .score_phases = cli.post_process_score_phases,
                .random_seed = cli.seed,
                .replace_patience = cli.post_process_replace_patience,
                .resynthesis_max_instructions = cli.post_process_resynthesis_max_instructions,
                .resynthesis_patience = cli.post_process_resynthesis_patience,
                .generator_timeout_seconds = cli.generator_timeout,
                .logger = &logger,
            },
        .logger = &logger,
    };
}

void print_profile(std::ostream &err, const ProfileData &profile) {
    err << std::fixed << std::setprecision(6);
    const auto print = [&err](std::string_view name, auto value) { err << "PROFILE " << name << '=' << value << '\n'; };

    print("dataset_loading_seconds", profile.dataset_loading_seconds);
    print("structure_encoding_seconds", profile.structure_encoding_seconds);
    print("example_packing_seconds", profile.example_packing_seconds);
    print("example_encoding_seconds", profile.example_encoding_seconds);
    print("z3_solve_seconds", profile.z3_solve_seconds);
    print("model_extraction_seconds", profile.model_extraction_seconds);
    print("post_processing_seconds", profile.post_processing_seconds);
    print("packed_verification_seconds", profile.packed_verification_seconds);
    print("symbolic_verifier_seconds", profile.symbolic_verifier_seconds);

    print("structure_constraints", profile.structure_constraints);
    print("example_constraints", profile.example_constraints);
    print("example_batches", profile.example_batches);
    print("packed_examples", profile.packed_examples);
    print("solver_checks", profile.solver_checks);
    print("model_extractions", profile.model_extractions);
    print("post_processing_runs", profile.post_processing_runs);
    print("post_processing_input_length", profile.post_processing_input_length);
    print("post_processing_output_length", profile.post_processing_output_length);
    print("post_processing_candidates_verified", profile.post_processing_candidates_verified);
    print("post_processing_candidates_rejected", profile.post_processing_candidates_rejected);
    for (std::size_t idx = 0; idx < kPostProcessGeneratorCount; ++idx) {
        const GeneratorProfile &generator = profile.post_processing_generators[idx];
        const std::string prefix =
            std::format("post_processing_{}", post_process_generator_name(static_cast<PostProcessGenerator>(idx)));
        print(prefix + "_generator_seconds", generator.seconds);
        print(prefix + "_candidates_considered", generator.considered);
        print(prefix + "_candidates_materialized", generator.materialized);
        print(prefix + "_candidates_accepted", generator.accepted);
        print(prefix + "_invalid_candidates", generator.invalid);
        print(prefix + "_timeout_exits", generator.timeout_exits);
    }
    print("post_processing_resynthesis_windows_pruned", profile.post_processing_resynthesis_windows_pruned);
    print("post_processing_resynthesis_windows_cached", profile.post_processing_resynthesis_windows_cached);
    print("post_processing_resynthesis_windows_sat", profile.post_processing_resynthesis_windows_sat);
    print("verification_examples", profile.verification_examples);
    print("symbolic_verifier_checks", profile.symbolic_verifier_checks);
    print("symbolic_counterexamples", profile.symbolic_counterexamples);
    print("bv_cache_hits", profile.bv_cache_hits);
    print("bv_cache_misses", profile.bv_cache_misses);
}

Assumptions load_assumptions(const CliOptions &cli, const Dataset &dataset, std::istream &in) {
    if (cli.assume_path.empty()) {
        return {};
    }

    const ProgramShape shape = make_program_shape(dataset, cli.lut3);
    // Without assumptions, the solver would look for a program of its own, which does not say anything about the one
    // that was meant to be assumed.
    const auto parse = [&shape](std::istream &input, std::string_view name) {
        Assumptions assumptions = parse_assumptions(input, shape);
        if (assumptions.instructions.empty() && assumptions.outputs.empty()) {
            throw std::runtime_error(std::format("Nothing is assumed in {}", name));
        }
        return assumptions;
    };
    if (cli.assume_path == "-") return parse(in, "the standard input");

    std::ifstream file(cli.assume_path);
    if (!file) {
        throw std::runtime_error(std::format("Assume file not found: {}", cli.assume_path));
    }
    return parse(file, cli.assume_path);
}

}  // namespace

bool is_dataset_file(std::string_view dataset) {
    return dataset.ends_with(".json");
}

void print_usage(std::ostream &out) {
    const cxxopts::Options options = make_options();
    out << "Usage: sat_synth_cpp --dataset NAME|PATH [options]\n\n"
        << "A dataset is a built-in name (--list-datasets) or a JSON file with explicit examples or a\n"
        << "quantified specification; see cpp/README.md.\n\n"
        << options.help();
}

CliOptions parse_args(int argc, char **argv) {
    cxxopts::Options parser = make_options();
    const cxxopts::ParseResult parsed = parser.parse(argc, argv);

    CliOptions options;
    const auto flag = [&parsed](const std::string &name) { return parsed[name].as<bool>(); };
    if (flag("help")) {
        options.help = true;
        return options;
    }
    // Such as the `false` of `--force-ordered false`, which has to be `--force-ordered=false`.
    if (!parsed.unmatched().empty()) usage_error(std::format("unexpected argument: {}", parsed.unmatched().front()));

    if (parsed.contains("dataset")) options.dataset = parsed["dataset"].as<std::string>();
    if (parsed.contains("assume")) options.assume_path = parsed["assume"].as<std::string>();
    if (parsed.contains("budget")) options.budget = parsed["budget"].as<int>();
    options.solver = parsed["solver"].as<std::string>();
    options.encode_boolean = flag("encode-boolean");
    options.balanced_select = flag("balanced-select");
    options.force_ordered = flag("force-ordered");
    options.force_useful = flag("force-useful");
    options.lut3 = flag("lut3");
    options.lut3_expressions = flag("lut3-expressions");
    if (parsed.contains("batch-size")) options.batch_size = parsed["batch-size"].as<std::size_t>();
    options.do_all = flag("do-all");
    if (parsed.contains("cegis")) options.cegis = flag("cegis");
    options.cegis_initial_size = parsed["cegis-initial-size"].as<std::size_t>();
    options.cegis_counterexamples = parsed["cegis-counterexamples"].as<std::size_t>();
    options.timeout = seconds_option(parsed, "timeout");
    if (parsed.contains("max-materialized-examples")) {
        options.max_materialized_examples = parsed["max-materialized-examples"].as<std::size_t>();
    }
    options.no_shuffle = flag("no-shuffle");
    options.seed = parsed["seed"].as<unsigned>();
    options.quiet = flag("quiet");
    options.verbosity =
        options.quiet ? log_level::kQuiet : log_level::kResult + static_cast<int>(parsed.count("verbose"));
    options.list_datasets = flag("list-datasets");
    options.dump_dataset = flag("dump-dataset");
    options.make_smt2 = flag("make-smt2");
    options.make_dimacs = flag("make-dimacs");
    options.make_blif = flag("make-blif");
    options.output_blif = flag("output-blif");
    options.profile = flag("profile");
    options.post_process = flag("post-process");

    if (options.list_datasets) return options;
    if (options.dataset.empty()) usage_error("--dataset is required");
    if (options.cegis == true && options.do_all) {
        usage_error("--cegis and --do-all are mutually exclusive");
    }
    if (options.cegis == true && options.batch_size.has_value()) {
        usage_error("--cegis and --batch-size are mutually exclusive");
    }
    if (options.cegis == true && (options.make_smt2 || options.make_dimacs)) {
        usage_error("--cegis cannot be combined with --make-smt2 or --make-dimacs");
    }
    if (options.batch_size.has_value() && *options.batch_size == 0) usage_error("--batch-size must be positive");
    if (options.cegis_initial_size == 0) usage_error("--cegis-initial-size must be positive");
    if (options.cegis_counterexamples == 0) usage_error("--cegis-counterexamples must be positive");
    options.post_process_beam_width = count_option(parsed, "post-process-beam-width", 1);
    options.post_process_beam_rounds = count_option(parsed, "post-process-beam-rounds");
    options.post_process_plateau_rounds = count_option(parsed, "post-process-plateau-rounds");
    options.post_process_beam_candidates = count_option(parsed, "post-process-beam-candidates");
    options.post_process_score_phases = parse_post_process_score(parsed["post-process-score"].as<std::string>());
    options.post_process_replace_patience = count_option(parsed, "post-process-replace-patience");
    if (parsed.contains("post-process-resynthesis-max-instructions")) {
        options.post_process_resynthesis_max_instructions =
            count_option(parsed, "post-process-resynthesis-max-instructions", kMinResynthesisMaxInstructions);
    } else if (options.lut3) {
        options.post_process_resynthesis_max_instructions = kDefaultLutResynthesisMaxInstructions;
    }
    options.post_process_resynthesis_patience = count_option(parsed, "post-process-resynthesis-patience");
    options.generator_timeout = seconds_option(parsed, "generator-timeout");
    return options;
}

int report_result(const SolveResult &result, const Dataset &dataset, const CliOptions &cli, const Logger &logger,
                  std::ostream &out, std::ostream &err) {
    const auto print_program = [&](std::ostream &to) {
        if (cli.output_blif) {
            emit_program_blif(to, *result.program, dataset.num_inputs);
        } else {
            emit_program(to, *result.program, dataset.num_inputs,
                         cli.lut3_expressions ? LutTableStyle::Expression : LutTableStyle::Byte);
        }
    };
    if (result.status == SolveStatus::VerificationFailed) {
        // Not on `out`, where the next tool would take it for a solution.
        err << "internal error: the program that was found is wrong on " << result.mismatch_count << " examples\n";
        if (result.program.has_value()) print_program(err);
        return kExitError;
    }
    if (result.program.has_value()) print_program(out);
    const auto finish = [&](std::string_view outcome, int code) {
        logger.log(log_level::kResult, "{} in {} seconds", outcome, result.elapsed_seconds);
        return code;
    };
    if (result.status == SolveStatus::Sat) return finish("SAT", kExitSuccess);
    if (result.status == SolveStatus::Unsat) return finish("UNSAT", kExitNoProgram);
    return finish("UNKNOWN", kExitUndecided);
}

namespace {

int run(int argc, char **argv, std::istream &in, std::ostream &out, std::ostream &err) {
    try {
        const CliOptions cli = parse_args(argc, argv);
        if (cli.help) {
            print_usage(out);
            return kExitSuccess;
        }
        const Logger logger(cli.verbosity, err);
        if (cli.list_datasets) {
            for (const auto &name : available_dataset_names()) {
                out << name << "\n";
            }
            return kExitSuccess;
        }

        ProfileData profile;
        const auto dataset_start = Clock::now();
        Dataset dataset = load_requested_dataset(cli);
        if (cli.profile) profile.dataset_loading_seconds = elapsed_seconds(dataset_start);
        logger.log(log_level::kProgress,
                   "Loaded dataset with {} examples, {} inputs, {} outputs, and an instruction budget of {}",
                   dataset.examples.size(), dataset.num_inputs, dataset.num_outputs, dataset.instruction_budget);
        const auto exit_with_profile = [&](int code) {
            if (cli.profile) print_profile(err, profile);
            return code;
        };

        if (cli.dump_dataset) {
            out << dataset_to_json(dataset).dump(2) << "\n";
            return exit_with_profile(kExitSuccess);
        }
        if (cli.make_blif) {
            export_dataset_blif(out, dataset.examples, dataset.num_inputs, dataset.num_outputs);
            return exit_with_profile(kExitSuccess);
        }

        if (!cli.no_shuffle) {
            std::mt19937 rng(cli.seed);
            std::ranges::shuffle(dataset.examples, rng);
        }

        SolveOptions solve_options = make_solve_options(cli, logger);
        if (cli.profile) solve_options.profile = &profile;
        solve_options.assumptions = load_assumptions(cli, dataset, in);

        if (cli.make_smt2) {
            out << make_smt2(dataset, solve_options);
            return exit_with_profile(kExitSuccess);
        }
        if (cli.make_dimacs) {
            out << make_dimacs(dataset, solve_options);
            return exit_with_profile(kExitSuccess);
        }

        logger.log(log_level::kResult, "Built program structure for an instruction budget of {}",
                   dataset.instruction_budget);
        const SolveResult result = solve_dataset(dataset, solve_options);
        return exit_with_profile(report_result(result, dataset, cli, logger, out, err));
    } catch (const std::exception &exc) {
        err << exc.what() << "\n";
        return kExitError;
    }
}

}  // namespace

int run_cli(int argc, char **argv, std::istream &in, std::ostream &out, std::ostream &err) {
    const int code = run(argc, argv, in, out, err);
    if (code == kExitError || out.flush()) return code;
    err << "cannot write to the standard output\n";
    return kExitError;
}
