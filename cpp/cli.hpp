#pragma once

#include "datasets.hpp"
#include "logging.hpp"
#include "postprocess.hpp"
#include "program.hpp"
#include "solver.hpp"

#include <cstddef>

#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Exit codes of `run_cli`.
constexpr int kExitSuccess = 0;
constexpr int kExitNoProgram = 1;  // proven: no program within the budget, and with the assumptions, is correct
constexpr int kExitError = 2;      // also if a program was found but turned out to be wrong, which is a bug
constexpr int kExitUndecided = 3;  // the search was cut short, by --timeout, an interrupt or a lack of memory

struct CliOptions {
    // A dataset file if `is_dataset_file`, otherwise the name of a built-in Dataset.
    std::string dataset;
    std::string assume_path;
    std::optional<int> budget;
    std::string solver{kDefaultSolver};
    bool encode_boolean = false;
    bool balanced_select = false;
    bool force_ordered = true;
    bool force_useful = true;
    bool lut3 = false;
    // Print lookup tables as expressions of their operands instead of bytes.
    bool lut3_expressions = false;
    std::optional<std::size_t> batch_size;
    bool do_all = false;
    std::optional<bool> cegis;
    std::size_t cegis_initial_size = kDefaultCegisInitialSize;
    std::size_t cegis_counterexamples = kDefaultCegisCounterexamples;
    double timeout = 0.0;  // 0 means unlimited
    std::optional<std::size_t> max_materialized_examples;
    bool no_shuffle = false;
    unsigned seed = 0;
    bool quiet = false;
    int verbosity = log_level::kResult;
    bool list_datasets = false;
    bool dump_dataset = false;
    bool make_smt2 = false;
    bool make_dimacs = false;
    bool make_blif = false;
    bool output_blif = false;
    bool profile = false;
    bool post_process = false;
    std::size_t post_process_beam_width = kDefaultBeamWidth;
    std::size_t post_process_beam_rounds = 0;
    std::size_t post_process_plateau_rounds = kDefaultPlateauRounds;
    std::size_t post_process_beam_candidates = 0;
    std::vector<PostProcessScorePhase> post_process_score_phases = default_post_process_score_phases();
    std::size_t post_process_replace_patience = kDefaultReplacePatience;
    std::size_t post_process_resynthesis_max_instructions = kDefaultResynthesisMaxInstructions;
    std::size_t post_process_resynthesis_patience = kDefaultResynthesisPatience;
    double generator_timeout = 0.0;
    bool help = false;
};

// Whether the value of --dataset is a dataset file: it ends in .json. Any other value is a built-in name.
bool is_dataset_file(std::string_view dataset);
void print_usage(std::ostream &out);
CliOptions parse_args(int argc, char **argv);
// Writes the program of `result` to `out` and the outcome to the log or to `err`; returns the exit code.
int report_result(const SolveResult &result, const Dataset &dataset, const CliOptions &cli, const Logger &logger,
                  std::ostream &out, std::ostream &err);
int run_cli(int argc, char **argv, std::istream &in, std::ostream &out, std::ostream &err);
