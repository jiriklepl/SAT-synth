#include "cli.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {

// The options of `sat_synth_cpp --dataset adder` with `args`.
CliOptions parse(std::vector<const char *> args) {
    args.insert(args.begin(), {"sat_synth_cpp", "--dataset", "adder"});
    return parse_args(static_cast<int>(args.size()), const_cast<char **>(args.data()));
}

}  // namespace

TEST_CASE("CLI parses supported solver options") {
    const char *argv[] = {
        "sat_synth_cpp",
        "--dataset",
        "adder",
        "--assume",
        "program.txt",
        "--budget",
        "2",
        "--solver",
        "z3",
        "--encode-boolean",
        "--balanced-select",
        "--force-ordered",
        "--force-useful",
        "--cegis",
        "--cegis-initial-size",
        "2",
        "--cegis-counterexamples",
        "2",
        "--no-shuffle",
        "--quiet",
        "--profile",
        "--post-process",
        "--post-process-beam-width",
        "3",
        "--post-process-beam-rounds",
        "4",
        "--post-process-plateau-rounds",
        "7",
        "--post-process-beam-candidates",
        "5",
        "--post-process-score",
        "output-depth;-fanout,entropy",
        "--post-process-replace-patience",
        "8",
        "--post-process-resynthesis-max-instructions",
        "6",
        "--post-process-resynthesis-patience",
        "7",
        "--generator-timeout",
        "0.25",
    };
    CliOptions options = parse_args(static_cast<int>(std::size(argv)), const_cast<char **>(argv));
    REQUIRE(options.dataset == "adder");
    REQUIRE(options.assume_path == "program.txt");
    REQUIRE(options.budget.has_value());
    REQUIRE(*options.budget == 2);
    REQUIRE(options.solver == "z3");
    REQUIRE(options.encode_boolean);
    REQUIRE(options.balanced_select);
    REQUIRE(options.force_ordered);
    REQUIRE(options.force_useful);
    REQUIRE(options.cegis == true);
    REQUIRE(options.cegis_initial_size == 2);
    REQUIRE(options.cegis_counterexamples == 2);
    REQUIRE(options.no_shuffle);
    REQUIRE(options.quiet);
    REQUIRE(options.verbosity == 0);
    REQUIRE(options.profile);
    REQUIRE(options.post_process);
    REQUIRE(options.post_process_beam_width == 3);
    REQUIRE(options.post_process_beam_rounds == 4);
    REQUIRE(options.post_process_plateau_rounds == 7);
    REQUIRE(options.post_process_beam_candidates == 5);
    REQUIRE(options.post_process_score_phases.size() == 2);
    REQUIRE(options.post_process_score_phases[0].size() == 1);
    REQUIRE(options.post_process_score_phases[0][0].metric == PostProcessScoreMetric::OutputDepth);
    REQUIRE_FALSE(options.post_process_score_phases[0][0].descending);
    REQUIRE(options.post_process_score_phases[1].size() == 2);
    REQUIRE(options.post_process_score_phases[1][0].metric == PostProcessScoreMetric::Fanout);
    REQUIRE(options.post_process_score_phases[1][0].descending);
    REQUIRE(options.post_process_score_phases[1][1].metric == PostProcessScoreMetric::Entropy);
    REQUIRE_FALSE(options.post_process_score_phases[1][1].descending);
    REQUIRE(options.post_process_replace_patience == 8);
    REQUIRE(options.post_process_resynthesis_max_instructions == 6);
    REQUIRE(options.post_process_resynthesis_patience == 7);
    REQUIRE(options.generator_timeout == 0.25);
}

TEST_CASE("CLI takes =false for a flag") {
    REQUIRE_FALSE(parse({}).cegis.has_value());
    REQUIRE(parse({"--cegis"}).cegis == true);
    REQUIRE(parse({"--cegis=false", "--do-all"}).cegis == false);
    REQUIRE(parse({"--post-process"}).post_process);
    REQUIRE_FALSE(parse({"--post-process=false"}).post_process);
}

TEST_CASE("CLI takes a time limit in seconds, and nothing but a number") {
    REQUIRE(parse({}).timeout == 0.0);
    REQUIRE(parse({"--timeout", "2.5"}).timeout == 2.5);
    REQUIRE(parse({"--generator-timeout", "1e-1"}).generator_timeout == 0.1);
    // `1m` is not one second, and `0,5` is not 0, which would mean unlimited.
    for (const char *text : {"-1", "nan", "1m", "0,5", "0x1", "1 ", "", "1e999"}) {
        INFO("'" << text << "'");
        REQUIRE_THROWS(parse({"--timeout", text}));
        REQUIRE_THROWS(parse({"--generator-timeout", text}));
    }
}

TEST_CASE("CLI has the constraints on order and use on by default") {
    REQUIRE(parse({}).force_ordered);
    REQUIRE(parse({}).force_useful);
    REQUIRE(parse({"--force-ordered", "--force-useful"}).force_ordered);
    REQUIRE_FALSE(parse({"--force-ordered=false"}).force_ordered);
    REQUIRE(parse({"--force-ordered=false"}).force_useful);
    REQUIRE_FALSE(parse({"--force-useful=false"}).force_useful);
    // Without `=`, `false` is an argument of its own, which must not be ignored.
    REQUIRE_THROWS_WITH(parse({"--force-ordered", "false"}), "unexpected argument: false");
    REQUIRE_THROWS_WITH(parse({"14"}), "unexpected argument: 14");
}

TEST_CASE("CLI parses verbosity levels") {
    const char *default_args[] = {"sat_synth_cpp", "--dataset", "adder"};
    CliOptions default_options =
        parse_args(static_cast<int>(std::size(default_args)), const_cast<char **>(default_args));
    REQUIRE(default_options.verbosity == 1);

    const char *short_verbose[] = {"sat_synth_cpp", "--dataset", "adder", "-v"};
    CliOptions short_options =
        parse_args(static_cast<int>(std::size(short_verbose)), const_cast<char **>(short_verbose));
    REQUIRE(short_options.verbosity == 2);

    const char *double_verbose[] = {"sat_synth_cpp", "--dataset", "adder", "-vv"};
    CliOptions double_options =
        parse_args(static_cast<int>(std::size(double_verbose)), const_cast<char **>(double_verbose));
    REQUIRE(double_options.verbosity == 3);

    const char *repeated_verbose[] = {"sat_synth_cpp", "--dataset", "adder", "--verbose", "--verbose"};
    CliOptions repeated_options =
        parse_args(static_cast<int>(std::size(repeated_verbose)), const_cast<char **>(repeated_verbose));
    REQUIRE(repeated_options.verbosity == 3);

    const char *quiet_verbose[] = {"sat_synth_cpp", "--dataset", "adder", "--quiet", "-vv"};
    CliOptions quiet_options =
        parse_args(static_cast<int>(std::size(quiet_verbose)), const_cast<char **>(quiet_verbose));
    REQUIRE(quiet_options.verbosity == 0);
}

TEST_CASE("CLI parses SMT2 export option") {
    const char *argv[] = {"sat_synth_cpp", "--dataset",   "adder",        "--make-smt2",
                          "--make-dimacs", "--make-blif", "--output-blif"};
    CliOptions options = parse_args(static_cast<int>(std::size(argv)), const_cast<char **>(argv));
    REQUIRE(options.dataset == "adder");
    REQUIRE(options.make_smt2);
    REQUIRE(options.make_dimacs);
    REQUIRE(options.make_blif);
    REQUIRE(options.output_blif);
}

TEST_CASE("CLI validation rejects invalid combinations and counts") {
    const char *missing_input[] = {"sat_synth_cpp"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(missing_input)), const_cast<char **>(missing_input)));

    const char *zero_batch[] = {"sat_synth_cpp", "--dataset", "adder", "--batch-size", "0"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(zero_batch)), const_cast<char **>(zero_batch)));

    const char *zero_initial[] = {"sat_synth_cpp", "--dataset", "adder", "--cegis-initial-size", "0"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(zero_initial)), const_cast<char **>(zero_initial)));

    const char *zero_counterexamples[] = {"sat_synth_cpp", "--dataset", "adder", "--cegis-counterexamples", "0"};
    REQUIRE_THROWS(
        parse_args(static_cast<int>(std::size(zero_counterexamples)), const_cast<char **>(zero_counterexamples)));

    REQUIRE_THROWS(parse({"--cegis", "--do-all"}));
    REQUIRE_THROWS(parse({"--cegis", "--batch-size", "4"}));

    const char *cegis_smt2[] = {"sat_synth_cpp", "--dataset", "adder", "--cegis", "--make-smt2"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(cegis_smt2)), const_cast<char **>(cegis_smt2)));

    const char *cegis_dimacs[] = {"sat_synth_cpp", "--dataset", "adder", "--cegis", "--make-dimacs"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(cegis_dimacs)), const_cast<char **>(cegis_dimacs)));

    const char *zero_beam_width[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-beam-width", "0"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(zero_beam_width)), const_cast<char **>(zero_beam_width)));

    const char *negative_beam_rounds[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-beam-rounds", "-1"};
    REQUIRE_THROWS(
        parse_args(static_cast<int>(std::size(negative_beam_rounds)), const_cast<char **>(negative_beam_rounds)));

    const char *small_resynthesis_window[] = {"sat_synth_cpp", "--dataset", "adder",
                                              "--post-process-resynthesis-max-instructions", "1"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(small_resynthesis_window)),
                              const_cast<char **>(small_resynthesis_window)));

    const char *negative_resynthesis_patience[] = {"sat_synth_cpp", "--dataset", "adder",
                                                   "--post-process-resynthesis-patience", "-1"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(negative_resynthesis_patience)),
                              const_cast<char **>(negative_resynthesis_patience)));

    const char *negative_plateau_rounds[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-plateau-rounds",
                                             "-1"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(negative_plateau_rounds)),
                              const_cast<char **>(negative_plateau_rounds)));

    const char *negative_generator_timeout[] = {"sat_synth_cpp", "--dataset", "adder", "--generator-timeout", "-1"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(negative_generator_timeout)),
                              const_cast<char **>(negative_generator_timeout)));

    const char *negative_replace_patience[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-replace-patience",
                                               "-1"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(negative_replace_patience)),
                              const_cast<char **>(negative_replace_patience)));

    const char *bad_score_metric[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-score", "not-a-metric"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(bad_score_metric)), const_cast<char **>(bad_score_metric)));

    const char *empty_score_phase[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-score",
                                       "program-length;"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(empty_score_phase)), const_cast<char **>(empty_score_phase)));

    const char *empty_score_metric[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-score",
                                        "program-length,,entropy"};
    REQUIRE_THROWS(
        parse_args(static_cast<int>(std::size(empty_score_metric)), const_cast<char **>(empty_score_metric)));
}

TEST_CASE("CLI list-datasets works without --dataset") {
    const char *argv[] = {"sat_synth_cpp", "--list-datasets"};
    CliOptions options = parse_args(static_cast<int>(std::size(argv)), const_cast<char **>(argv));
    REQUIRE(options.list_datasets);
    REQUIRE(options.dataset.empty());
}

TEST_CASE("CLI --dataset reads a value ending in .json as a dataset file and any other as a built-in name") {
    const char *name_args[] = {"sat_synth_cpp", "--dataset", "adder"};
    const CliOptions by_name = parse_args(static_cast<int>(std::size(name_args)), const_cast<char **>(name_args));
    REQUIRE(by_name.dataset == "adder");
    REQUIRE_FALSE(is_dataset_file(by_name.dataset));

    const char *path_args[] = {"sat_synth_cpp", "--dataset", "work/adder.json"};
    const CliOptions by_path = parse_args(static_cast<int>(std::size(path_args)), const_cast<char **>(path_args));
    REQUIRE(by_path.dataset == "work/adder.json");
    REQUIRE(is_dataset_file(by_path.dataset));
}

TEST_CASE("CLI rejects the removed flags --config, --instructions and --post-process-resynthesis-maxnodes") {
    const char *config[] = {"sat_synth_cpp", "--dataset", "adder", "--config", "x.json"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(config)), const_cast<char **>(config)));

    const char *instructions[] = {"sat_synth_cpp", "--dataset", "adder", "--instructions", "2"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(instructions)), const_cast<char **>(instructions)));

    const char *maxnodes[] = {"sat_synth_cpp", "--dataset", "adder", "--post-process-resynthesis-maxnodes", "3"};
    REQUIRE_THROWS(parse_args(static_cast<int>(std::size(maxnodes)), const_cast<char **>(maxnodes)));
}

TEST_CASE("usage text mentions main input modes") {
    std::ostringstream out;
    print_usage(out);
    REQUIRE(out.str().contains("--dataset"));
    REQUIRE(out.str().contains("--budget"));
    REQUIRE(out.str().contains("--assume"));
    REQUIRE(out.str().contains("--make-smt2"));
    REQUIRE(out.str().contains("--make-dimacs"));
    REQUIRE(out.str().contains("--make-blif"));
    REQUIRE(out.str().contains("--output-blif"));
    REQUIRE(out.str().contains("--profile"));
    REQUIRE(out.str().contains("--verbose"));
    REQUIRE(out.str().contains("--post-process"));
    REQUIRE(out.str().contains("--post-process-resynthesis-max-instructions"));
    REQUIRE(out.str().contains("--post-process-score"));
    REQUIRE(out.str().contains("--post-process-replace-patience"));
    REQUIRE(out.str().contains("--generator-timeout"));
    REQUIRE(out.str().contains("--list-datasets"));
    REQUIRE(out.str().contains("--max-materialized-examples"));
}

namespace {

// The usage text with its whitespace collapsed, so that a description reads the same however cxxopts wraps it.
std::string collapsed_usage() {
    std::ostringstream out;
    print_usage(out);
    std::istringstream help(out.str());
    std::string usage;
    for (std::string word; help >> word;) {
        usage += usage.empty() ? word : " " + word;
    }
    return usage;
}

}  // namespace

TEST_CASE("usage text describes --assume as a program text file of fixed instructions and outputs") {
    REQUIRE(collapsed_usage().contains("--assume arg Path to a program text file whose instructions and outputs are "
                                       "fixed (a complete program is only checked), or - for stdin"));
}

TEST_CASE("usage text calls what --dataset selects a dataset") {
    const std::string usage = collapsed_usage();
    REQUIRE(usage.contains("Usage: sat_synth_cpp --dataset NAME|PATH [options]"));
    REQUIRE(usage.contains("A dataset is a built-in name (--list-datasets) or a JSON file with explicit examples or "
                           "a quantified specification"));
    REQUIRE(usage.contains("--dataset arg A built-in dataset, or a dataset JSON file ending in .json"));
    REQUIRE_FALSE(usage.contains("--config"));
    REQUIRE(usage.contains("--make-blif Output the dataset in BLIF format and exit"));
    REQUIRE(usage.contains("--dump-dataset Print the dataset as JSON and exit"));
    REQUIRE_FALSE(usage.contains("JSON config"));
    REQUIRE_FALSE(usage.contains("dataset config"));
    REQUIRE_FALSE(usage.contains("problem specification"));
}

TEST_CASE("CLI parses max-materialized-examples, batching, seed, do-all, and dump-dataset") {
    const char *argv[] = {
        "sat_synth_cpp",
        "--dataset",
        "adder",
        "--max-materialized-examples",
        "128",
        "--batch-size",
        "16",
        "--do-all",
        "--seed",
        "99",
        "--dump-dataset",
    };
    CliOptions options = parse_args(static_cast<int>(std::size(argv)), const_cast<char **>(argv));
    REQUIRE(options.dataset == "adder");
    REQUIRE(options.max_materialized_examples.has_value());
    REQUIRE(*options.max_materialized_examples == 128);
    REQUIRE(options.batch_size.has_value());
    REQUIRE(*options.batch_size == 16);
    REQUIRE(options.do_all);
    REQUIRE(options.seed == 99U);
    REQUIRE(options.dump_dataset);
}

TEST_CASE("usage text calls the count that --budget overrides the instruction budget") {
    REQUIRE(collapsed_usage().contains("--budget arg Override the dataset's instruction budget"));
}

TEST_CASE("usage text counts the instructions of a resynthesis window") {
    REQUIRE(collapsed_usage().contains("--post-process-resynthesis-max-instructions arg Most instructions in a "
                                       "resynthesis window (default: 5, or 3 with --lut3)"));
}
