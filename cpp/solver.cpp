#include "solver.hpp"

#include "datasets.hpp"
#include "encoding.hpp"
#include "logging.hpp"
#include "postprocess.hpp"
#include "profile.hpp"
#include "program.hpp"
#include "quantified_specification.hpp"
#include "symbolic_verifier.hpp"

#include <boost/dynamic_bitset.hpp>

#include <z3++.h>

#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <chrono>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

// Number of sampled examples that post-processing simulates when the quantified domain is not unrolled.
constexpr std::size_t kPostProcessBasisSize = 4096;

constexpr std::string_view check_result_name(z3::check_result result) {
    if (result == z3::sat) return "sat";
    if (result == z3::unsat) return "unsat";
    return "unknown";
}

std::string encoding_summary(const EncodingOptions &encoding) {
    const auto flag = [](bool on) { return on ? "on" : "off"; };
    return std::format("encoding{{boolean={}, ordered={}, useful={}, balanced-select={}}}",
                       flag(encoding.encode_boolean), flag(encoding.force_ordered), flag(encoding.force_useful),
                       flag(encoding.balanced_select));
}

// The end of the time that the search for a program may take, if there is one.
class Deadline {
public:
    explicit Deadline(std::optional<double> seconds) {
        constexpr double kLongest = 1e9;  // about 30 years, which the clock can still represent
        if (!seconds.has_value()) return;
        end_ = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                  std::chrono::duration<double>(std::min(*seconds, kLongest)));
    }

    // The milliseconds that are left, 0 if there are none; nullopt without a limit.
    std::optional<int> remaining_ms() const {
        if (!end_.has_value()) return std::nullopt;
        const std::int64_t left = std::chrono::ceil<std::chrono::milliseconds>(*end_ - Clock::now()).count();
        return static_cast<int>(std::clamp<std::int64_t>(left, 0, std::numeric_limits<int>::max()));
    }

private:
    std::optional<Clock::time_point> end_;
};

z3::check_result timed_check(z3::solver &solver, const Deadline &deadline, ProfileData *profile, const Logger *logger,
                             const std::string &context) {
    if (const std::optional<int> timeout_ms = deadline.remaining_ms()) {
        if (*timeout_ms == 0) return z3::unknown;
        solver.set("timeout", static_cast<unsigned>(*timeout_ms));
    }
    const auto start = Clock::now();
    const z3::check_result result = solver.check();
    const double seconds = elapsed_seconds(start);
    if (profile != nullptr) {
        profile->z3_solve_seconds += seconds;
        ++profile->solver_checks;
    }
    log(logger, log_level::kTrace, "{} solver check returned {} in {} seconds", context, check_result_name(result),
        seconds);
    if (result == z3::unknown) log(logger, log_level::kResult, "The solver gave up: {}", solver.reason_unknown());
    return result;
}

Program timed_extract_program(z3::context &ctx, const z3::model &model, const ProgramShape &shape,
                              ProfileData *profile) {
    const auto start = Clock::now();
    Program program = extract_program(ctx, model, shape);
    if (profile != nullptr) {
        profile->model_extraction_seconds += elapsed_seconds(start);
        ++profile->model_extractions;
    }
    return program;
}

Program timed_post_process_program(const Program &program, std::span<const Example> examples, int num_inputs,
                                   int num_outputs, const PostProcessOptions &options, ProfileData *profile) {
    const auto start = Clock::now();
    Program processed = post_process_program(program, examples, num_inputs, num_outputs, options, profile);
    if (profile != nullptr) {
        profile->post_processing_seconds += elapsed_seconds(start);
        ++profile->post_processing_runs;
        profile->post_processing_input_length += program.instrs.size();
        profile->post_processing_output_length += processed.instrs.size();
    }
    return processed;
}

std::vector<std::size_t> timed_verify_program(const Program &program, std::span<const Example> examples, int num_inputs,
                                              int num_outputs, ProfileData *profile) {
    const auto start = Clock::now();
    std::vector<std::size_t> mismatches = verify_program(program, examples, num_inputs, num_outputs);
    if (profile != nullptr) {
        profile->packed_verification_seconds += elapsed_seconds(start);
        profile->verification_examples += examples.size();
    }
    return mismatches;
}

std::vector<std::size_t> timed_verify_program_packed(const Program &program, const PackedExamples &packed,
                                                      int num_outputs, ProfileData *profile) {
    const auto start = Clock::now();
    std::vector<std::size_t> mismatches = verify_program_packed(program, packed, num_outputs);
    if (profile != nullptr) {
        profile->packed_verification_seconds += elapsed_seconds(start);
        profile->verification_examples += packed.width;
    }
    return mismatches;
}

// Counterexamples to `program` from the whole quantified domain, or nullopt if the solver gave up; the verifier keeps
// the time itself.
std::optional<std::vector<Example>> symbolic_counterexamples(SymbolicVerifier &verifier, const Program &program,
                                                             std::size_t max_counterexamples, const Deadline &deadline,
                                                             ProfileData *profile) {
    bool gave_up = false;
    std::vector<Example> counterexamples =
        verifier.find_counterexamples(program, max_counterexamples, deadline.remaining_ms(), profile, &gave_up);
    if (gave_up) return std::nullopt;
    return counterexamples;
}

// Counterexample-guided synthesis. `dataset.examples` is checked natively with packed simulation; when `verifier` is
// set (quantified datasets that are not unrolled) a candidate that passes all of them is additionally proven for
// the whole quantified domain, and any counterexample is appended to `learned` and encoded into the solver.
z3::check_result solve_with_cegis(z3::context &ctx, z3::solver &solver, const Dataset &dataset,
                                  const ProgramShape &shape, const SolveOptions &options, const Deadline &deadline,
                                  SymbolicVerifier *verifier, std::vector<Example> &learned,
                                  std::optional<Program> &program) {
    const PackedExamples packed_examples = pack_examples(dataset.examples, shape.num_inputs, shape.num_outputs);
    boost::dynamic_bitset<> active(dataset.examples.size());
    const std::size_t initial_count = std::min(options.cegis_initial_size, dataset.examples.size());
    active.set(0, initial_count, true);
    log(options.logger, log_level::kProgress, "CEGIS starting with {}/{} examples{}", initial_count,
        dataset.examples.size(), verifier != nullptr ? " (symbolic verification over the full domain)" : "");
    add_example_constraints(ctx, solver, std::span(dataset.examples).first(initial_count), "cegis0", shape,
                            options.encoding, options.profile);

    std::size_t iteration = 0;
    while (true) {
        const z3::check_result result = timed_check(solver, deadline, options.profile, options.logger,
                                                    std::format("CEGIS iteration {}", iteration));
        if (result != z3::sat) return result;

        program = timed_extract_program(ctx, solver.get_model(), shape, options.profile);
        const std::vector<std::size_t> mismatches =
            timed_verify_program_packed(*program, packed_examples, shape.num_outputs, options.profile);
        log(options.logger, log_level::kTrace, "CEGIS iteration {} verification found {} mismatches", iteration,
            mismatches.size());

        std::vector<Example> counterexamples;
        if (mismatches.empty()) {
            if (verifier == nullptr) return result;
            std::optional<std::vector<Example>> found = symbolic_counterexamples(
                *verifier, *program, options.cegis_counterexamples, deadline, options.profile);
            if (!found.has_value()) return z3::unknown;
            counterexamples = std::move(*found);
            if (counterexamples.empty()) return result;
            learned.insert(learned.end(), counterexamples.begin(), counterexamples.end());
        } else {
            counterexamples.reserve(options.cegis_counterexamples);
            for (const std::size_t idx : mismatches) {
                if (!active.test(idx)) {
                    active.set(idx);
                    counterexamples.push_back(dataset.examples[idx]);
                }
                if (counterexamples.size() >= options.cegis_counterexamples) break;
            }
            if (counterexamples.empty()) {
                throw std::runtime_error("CEGIS candidate failed on already constrained examples");
            }
        }
        ++iteration;
        add_example_constraints(ctx, solver, counterexamples, std::format("cegis{}", iteration), shape,
                                options.encoding, options.profile);
        log(options.logger, log_level::kProgress, "CEGIS added {} counterexamples in iteration {}",
            counterexamples.size(), iteration);
    }
}

// The examples [begin, end) of the dataset: what `--batch-size` hands to the solver in one piece.
struct Batch {
    std::size_t index = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
};

std::vector<Batch> example_batches(const Dataset &dataset, const SolveOptions &options) {
    const std::size_t total = dataset.examples.size();
    const std::size_t batch_size = std::max<std::size_t>(1, options.batch_size.value_or(total));
    std::vector<Batch> batches;
    for (std::size_t begin = 0; begin < total; begin += batch_size) {
        batches.push_back({.index = batches.size(), .begin = begin, .end = std::min(begin + batch_size, total)});
    }
    return batches;
}

void add_batch(z3::context &ctx, z3::solver &solver, const Dataset &dataset, const ProgramShape &shape,
               const SolveOptions &options, const Batch &batch) {
    add_example_constraints(ctx, solver, std::span(dataset.examples).subspan(batch.begin, batch.end - batch.begin),
                            std::format("b{}", batch.index), shape, options.encoding, options.profile);
}

z3::check_result solve_with_batches(z3::context &ctx, z3::solver &solver, const Dataset &dataset,
                                    const ProgramShape &shape, const SolveOptions &options, const Deadline &deadline) {
    z3::check_result result = z3::unknown;
    for (const Batch &batch : example_batches(dataset, options)) {
        const std::size_t number = batch.index + 1;
        log(options.logger, log_level::kTrace, "Encoding batch {} examples [{}, {})", number, batch.begin, batch.end);
        add_batch(ctx, solver, dataset, shape, options, batch);
        if (options.do_all) continue;
        result = timed_check(solver, deadline, options.profile, options.logger, std::format("Batch {}", number));
        if (result != z3::sat) break;
        log(options.logger, log_level::kProgress, "Processed {}/{} examples", batch.end, dataset.examples.size());
    }
    if (options.do_all) {
        result = timed_check(solver, deadline, options.profile, options.logger, "All batches");
    }
    return result;
}

SolveStatus map_status(z3::check_result result) {
    if (result == z3::sat) return SolveStatus::Sat;
    if (result == z3::unsat) return SolveStatus::Unsat;
    return SolveStatus::Unknown;
}

void require_materialized(const Dataset &dataset, const std::string &what) {
    if (dataset.fully_materialized) return;
    throw std::runtime_error(std::format("{} needs the full dataset, but its quantified domain has up to {} examples "
                                         "and was not unrolled; raise --max-materialized-examples to unroll it",
                                         what, dataset.domain_size));
}

// The encoding options that apply: see `SolveOptions::assumptions`.
EncodingOptions effective_encoding(const SolveOptions &options) {
    EncodingOptions encoding = options.encoding;
    if (!options.assumptions.instructions.empty() || !options.assumptions.outputs.empty()) {
        encoding.force_ordered = false;
        encoding.force_useful = false;
    }
    return encoding;
}

z3::solver create_base_solver(z3::context &ctx, const ProgramShape &shape, const SolveOptions &options) {
    z3::solver solver = make_solver(ctx, options.solver);
    add_exprs(solver, build_program(ctx, shape, effective_encoding(options), options.profile));
    add_exprs(solver, build_assumption_constraints(ctx, shape, options.assumptions));
    return solver;
}

// Decides what the solver would: whether `program` is valid and correct on every example (for a domain that is not
// unrolled: every Example of the Quantified specification).
z3::check_result check_assumed_program(const Program &program, const Dataset &dataset, const ProgramShape &shape,
                                       const Deadline &deadline, SymbolicVerifier *verifier, ProfileData *profile) {
    if (validate_program_invariants(program, shape.num_inputs, shape.num_outputs).has_value()) return z3::unsat;
    if (!timed_verify_program(program, dataset.examples, shape.num_inputs, shape.num_outputs, profile).empty())
        return z3::unsat;
    if (verifier == nullptr) return z3::sat;
    const std::optional<std::vector<Example>> counterexamples =
        symbolic_counterexamples(*verifier, program, 1, deadline, profile);
    if (!counterexamples.has_value()) return z3::unknown;
    return counterexamples->empty() ? z3::sat : z3::unsat;
}

// Whether the solver gets the Examples as Counterexamples: always for a domain that is not unrolled.
bool uses_cegis(const Dataset &dataset, const SolveOptions &options) {
    if (!dataset.fully_materialized) return true;
    if (options.cegis.has_value()) return *options.cegis;
    return !options.do_all && !options.batch_size.has_value() && dataset.examples.size() > kMaxExamplesAtOnce;
}

z3::solver create_fully_constrained_solver(z3::context &ctx, const Dataset &dataset, const ProgramShape &shape,
                                           const SolveOptions &options) {
    z3::solver solver = create_base_solver(ctx, shape, options);
    for (const Batch &batch : example_batches(dataset, options))
        add_batch(ctx, solver, dataset, shape, options, batch);
    return solver;
}

}  // namespace

SolveResult solve_dataset(const Dataset &dataset, const SolveOptions &options) {
    const ProgramShape shape = make_program_shape(dataset, options.lut3);
    // Quantified domains that were not unrolled can only be solved by CEGIS against the symbolic verifier.
    std::unique_ptr<SymbolicVerifier> verifier;
    if (!dataset.fully_materialized) {
        if (options.do_all) require_materialized(dataset, "--do-all");
        if (options.cegis == false) require_materialized(dataset, "--cegis=false");
        if (options.batch_size.has_value()) require_materialized(dataset, "--batch-size");
        if (!dataset.quantified)
            throw std::runtime_error("the dataset is not materialized and has no quantified specification");
        verifier = std::make_unique<SymbolicVerifier>(dataset.quantified);
    }
    const auto start = Clock::now();
    const Deadline deadline(options.timeout_seconds);
    if (verifier != nullptr) {
        // First of all, so that a mistake in the dataset is reported whatever the outcome would be.
        log(options.logger, log_level::kProgress, "Proving that every example can be evaluated");
        if (!verifier->prove_defined(deadline.remaining_ms(), options.profile)) {
            return {.status = SolveStatus::Unknown, .program = std::nullopt, .elapsed_seconds = elapsed_seconds(start)};
        }
    }
    std::optional<Program> program;
    std::vector<Example> learned;  // counterexamples discovered symbolically (not part of dataset.examples)
    z3::check_result z3_result = z3::unknown;
    if (std::optional<Program> assumed = complete_program(options.assumptions, shape)) {
        // Nothing is left for the solver to choose, and evaluating a program is much cheaper than encoding it.
        log(options.logger, log_level::kProgress,
            "Assumptions fix the whole program; checking it without the solver");
        z3_result = check_assumed_program(*assumed, dataset, shape, deadline, verifier.get(), options.profile);
        program = std::move(assumed);
    } else {
        const bool use_cegis = uses_cegis(dataset, options);
        log(options.logger, log_level::kProgress, "Solving with solver={}, mode={}, batch-size={}, {}{}",
            options.solver, use_cegis ? "cegis" : (options.do_all ? "do-all" : "batched"),
            options.batch_size.has_value() ? std::to_string(*options.batch_size) : "all",
            encoding_summary(effective_encoding(options)), options.lut3 ? ", instructions=lut3" : "");
        z3::context ctx;
        z3::solver solver = create_base_solver(ctx, shape, options);
        z3_result = use_cegis ? solve_with_cegis(ctx, solver, dataset, shape, options, deadline, verifier.get(),
                                                 learned, program)
                              : solve_with_batches(ctx, solver, dataset, shape, options, deadline);
        if (z3_result == z3::sat && !program.has_value()) {
            program = timed_extract_program(ctx, solver.get_model(), shape, options.profile);
        }
    }

    SolveResult result;
    result.status = map_status(z3_result);
    result.elapsed_seconds = elapsed_seconds(start);
    if (z3_result != z3::sat) {
        return result;
    }

    program = canonicalize_program(*program, shape.num_inputs);
    // The example basis: the dataset's examples plus anything the symbolic verifier taught us.
    std::vector<Example> merged;
    std::span<const Example> basis = dataset.examples;
    if (!learned.empty()) {
        merged = dataset.examples;
        merged.insert(merged.end(), learned.begin(), learned.end());
        basis = merged;
    }
    if (options.postprocess.enabled) {
        PostProcessOptions postprocess = options.postprocess;
        postprocess.lut3 = options.lut3;
        postprocess.verifier = verifier.get();
        if (verifier != nullptr) {
            // Post-processing filters its rewrites by simulation before proving them, and Examples are far
            // cheaper to sample than candidates are to prove, so give it a denser picture of the domain than CEGIS
            // needed.
            if (merged.empty()) merged = dataset.examples;
            const std::vector<Example> samples =
                seed_basis(*dataset.quantified, kPostProcessBasisSize, postprocess.random_seed);
            merged.insert(merged.end(), samples.begin(), samples.end());
            basis = merged;
        }
        program = timed_post_process_program(*program, basis, shape.num_inputs, shape.num_outputs, postprocess,
                                             options.profile);
    }
    if (options.lut3) program = prefer_two_input_gates(*program);
    std::vector<std::size_t> mismatches =
        timed_verify_program(*program, basis, shape.num_inputs, shape.num_outputs, options.profile);
    if (mismatches.empty() && verifier != nullptr) {
        // Final proof over the entire quantified domain, however long it takes.
        const std::optional<std::vector<Example>> counterexamples =
            symbolic_counterexamples(*verifier, *program, 1, Deadline(std::nullopt), options.profile);
        if (!counterexamples.has_value()) {
            result.status = SolveStatus::Unknown;
            return result;
        }
        if (!counterexamples->empty()) mismatches.push_back(basis.size());
    }
    log(options.logger, log_level::kTrace, "Final verification found {} mismatches", mismatches.size());
    result.program = std::move(program);
    result.mismatch_count = mismatches.size();
    if (!mismatches.empty()) {
        result.status = SolveStatus::VerificationFailed;
    }
    return result;
}

std::string make_smt2(const Dataset &dataset, const SolveOptions &options) {
    require_materialized(dataset, "--make-smt2");
    const ProgramShape shape = make_program_shape(dataset, options.lut3);
    z3::context ctx;
    z3::solver solver = create_fully_constrained_solver(ctx, dataset, shape, options);
    return solver.to_smt2();
}

std::string make_dimacs(const Dataset &dataset, const SolveOptions &options) {
    require_materialized(dataset, "--make-dimacs");
    const ProgramShape shape = make_program_shape(dataset, options.lut3);
    z3::context ctx;
    z3::solver solver = create_fully_constrained_solver(ctx, dataset, shape, options);

    z3::goal goal(ctx);
    goal.add(solver.assertions());
    const z3::apply_result result = bit_blast_tactic(ctx, "simplify", "tseitin-cnf")(goal);
    if (result.size() != 1) {
        throw std::runtime_error("DIMACS conversion produced multiple subgoals");
    }
    return result[0].dimacs();
}
