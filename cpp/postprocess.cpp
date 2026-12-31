#include "postprocess.hpp"

#include "datasets.hpp"
#include "encoding.hpp"
#include "logging.hpp"
#include "postprocess_internal.hpp"
#include "profile.hpp"
#include "program.hpp"
#include "symbolic_verifier.hpp"

#include <cstddef>

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

struct GeneratorEntry {
    PostProcessGenerator id;
    void (*generate)(GeneratorContext &context, GeneratorRun &run);
};

// Cheap generators run first; their candidates also shield the SAT-based one from duplicate work.
constexpr std::array<GeneratorEntry, kPostProcessGeneratorCount> kGenerators{{
    {PostProcessGenerator::Substitution, generate_substitution_candidates},
    {PostProcessGenerator::OutputSelect, generate_output_select_candidates},
    {PostProcessGenerator::Replacement, generate_replacement_candidates},
    {PostProcessGenerator::Resynthesis, generate_resynthesis_candidates},
}};

// How many candidates a score phase keeps to go back to. It takes the best of them first, so it needs only a few.
constexpr std::size_t kMaxPassedOver = 1000;

// The programs that a score phase came across.
struct Explored {
    std::set<std::string> visited;     // keys of the programs that were in the beam or were rejected
    std::vector<Program> passed_over;  // candidates that were not taken; they may repeat and may be visited by now

    void drop_visited(std::vector<Program> &programs) const {
        std::erase_if(programs, [&](const Program &program) { return visited.contains(program_key(program)); });
    }
};

std::string score_phase_summary(const PostProcessScorePhase &phase) {
    std::string summary;
    for (const PostProcessScoreTerm &term : phase) {
        std::format_to(std::back_inserter(summary), "{}{}{}", summary.empty() ? "" : ",", term.descending ? "-" : "",
                       post_process_score_metric_name(term.metric));
    }
    return summary;
}

// The state shared by all rounds and phases of one post-processing run.
struct Search {
    VerificationOracle &oracle;
    const PostProcessOptions &options;
    ProfileData *profile;
    ResynthesisState resynthesis;

    ProgramScore score(const Program &program, const PostProcessScorePhase &phase) const {
        return score_program(program, oracle.num_inputs(), oracle.packed(), phase, options.random_seed);
    }

    // Sorts by score, drops repeated programs and keeps the best `limit` (all of them if `limit` is zero).
    std::vector<Program> best_of(std::vector<Program> programs, const PostProcessScorePhase &phase,
                                 std::size_t limit) const {
        std::vector<std::pair<ProgramScore, Program>> scored;
        scored.reserve(programs.size());
        for (Program &program : programs) {
            ProgramScore program_score = score(program, phase);
            scored.emplace_back(std::move(program_score), std::move(program));
        }
        std::ranges::sort(scored, [](const auto &left, const auto &right) { return left.first < right.first; });
        // Equal programs have equal scores, which no other program has.
        const auto repeated = std::ranges::unique(scored, {}, &std::pair<ProgramScore, Program>::second);
        scored.erase(repeated.begin(), repeated.end());
        if (limit != 0 && scored.size() > limit) scored.resize(limit);
        std::vector<Program> result;
        result.reserve(scored.size());
        for (auto &[program_score, program] : scored) result.push_back(std::move(program));
        return result;
    }

    // Single-step rewrites of `state` that are correct on the current example basis, best first.
    std::vector<Program> neighbors(const Program &state, const PostProcessScorePhase &phase) {
        const Program base = canonicalize_program(state, oracle.num_inputs());
        const std::string base_key = program_key(base);
        BaseSimulation simulation(base, oracle.packed());
        std::set<std::string> seen;
        GeneratorContext context{
            .base = base,
            .base_key = base_key,
            .num_inputs = oracle.num_inputs(),
            .num_outputs = oracle.num_outputs(),
            .options = options,
            .profile = profile,
            .simulation = simulation,
            .seen = seen,
            .resynthesis = resynthesis,
        };

        std::vector<Program> candidates;
        for (const GeneratorEntry &generator : kGenerators) {
            GeneratorRun run(context, generator.id);
            generator.generate(context, run);
            log(options.logger, log_level::kTrace, "Post-process generator {} proposed {} candidates",
                post_process_generator_name(generator.id), run.candidates().size());
            std::vector<Program> proposed = run.take_candidates();
            candidates.insert(candidates.end(), std::make_move_iterator(proposed.begin()),
                              std::make_move_iterator(proposed.end()));
        }
        return best_of(std::move(candidates), phase, options.beam_candidates);
    }

    // Keeps `candidates`, which are ordered best first, to go back to.
    void pass_over(std::span<Program> candidates, const PostProcessScorePhase &phase, Explored &explored) const {
        // Without a limit on the rounds without progress, going back would practically never end.
        if (options.plateau_rounds == 0) return;
        std::vector<Program> &kept = explored.passed_over;
        const std::span<Program> best = candidates.first(std::min(candidates.size(), kMaxPassedOver));
        kept.insert(kept.end(), std::make_move_iterator(best.begin()), std::make_move_iterator(best.end()));
        if (kept.size() <= 2 * kMaxPassedOver) return;
        explored.drop_visited(kept);
        kept = best_of(std::move(kept), phase, kMaxPassedOver);
    }

    // Takes the best `beam_width` of `candidates` that are correct and not visited yet, and passes over the others.
    // Candidates are proven best first and only until the beam is full, so exact (symbolic) verification is not spent
    // on candidates that are not needed.
    std::vector<Program> take_best(std::vector<Program> candidates, const PostProcessScorePhase &phase,
                                   Explored &explored) {
        explored.drop_visited(candidates);
        std::vector<Program> ranked = best_of(std::move(candidates), phase, 0);
        std::vector<Program> taken;
        std::size_t idx = 0;
        for (; idx < ranked.size() && taken.size() < options.beam_width; ++idx) {
            const std::string &key = *explored.visited.insert(program_key(ranked[idx])).first;
            if (oracle.verify_candidate(ranked[idx], key)) {
                if (profile != nullptr) ++profile->post_processing_candidates_verified;
                taken.push_back(std::move(ranked[idx]));
            } else if (profile != nullptr) {
                ++profile->post_processing_candidates_rejected;
            }
        }
        pass_over(std::span(ranked).subspan(idx), phase, explored);
        return taken;
    }

    // The next beam: the best unvisited neighbors of `beam` or, if it has none, the best candidates that were passed
    // over before. Empty when there is nowhere to go.
    std::vector<Program> advance(const std::vector<Program> &beam, const PostProcessScorePhase &phase,
                                 Explored &explored) {
        for (;;) {
            const std::size_t basis_generation = oracle.basis_generation();
            std::vector<Program> candidates;
            for (const Program &state : beam) {
                std::ranges::move(neighbors(state, phase), std::back_inserter(candidates));
            }
            std::vector<Program> next = take_best(std::move(candidates), phase, explored);
            if (next.empty() && oracle.basis_generation() == basis_generation && !explored.passed_over.empty()) {
                log(options.logger, log_level::kTrace, "Post-process is stuck and goes back to one of {} candidates",
                    explored.passed_over.size());
                next = take_best(std::exchange(explored.passed_over, {}), phase, explored);
            }
            // Rejected candidates leave counterexamples in the basis; if nothing survived, the generators
            // deserve another look at the same beam with the sharper basis.
            if (!next.empty() || oracle.basis_generation() == basis_generation) return next;
        }
    }

    // Beam search that minimizes the phase's score, starting from `start`.
    //
    // The beam always moves on to its best unvisited neighbors, also when they score no better than the best
    // program found so far. For the default score that is a sideways step (no rewrite makes a program longer)
    // onto programs with other neighbors, which is what leads out of local optima. When it has no unvisited neighbors
    // left, it goes back to what it passed over. `plateau_rounds` bounds how many rounds in a row may pass without
    // progress.
    //
    // `best` starts as `start` and is always the best program so far, also if Ctrl-C ends the phase with an exception.
    void run_phase(Program &best, const PostProcessScorePhase &phase) {
        const Program start = best;
        std::vector<Program> beam{start};
        Explored explored{.visited = {program_key(start)}, .passed_over = {}};
        std::size_t stale_rounds = 0;

        for (std::size_t round = 1; options.beam_rounds == 0 || round <= options.beam_rounds; ++round) {
            log(options.logger, log_level::kTrace, "Post-process round {} starting with beam size {}", round,
                beam.size());
            beam = advance(beam, phase, explored);
            if (beam.empty()) break;

            // Scores are computed afresh: simulation-based metrics move when the basis grows. Only the metrics
            // count as progress; the tie-breakers merely pick a deterministic representative among equals.
            const ProgramScore candidate_score = score(beam.front(), phase);
            const ProgramScore best_score = score(best, phase);
            const bool improved = candidate_score.parts < best_score.parts;
            if (candidate_score < best_score) best = beam.front();
            if (improved) {
                stale_rounds = 0;
                log(options.logger, log_level::kProgress, "Post-process round {} improved to {} instructions", round,
                    best.instrs.size());
            } else if (++stale_rounds == options.plateau_rounds) {
                break;
            }
        }
        if (!(score(best, phase) < score(start, phase))) best = start;
    }
};

}  // namespace

Program post_process_program(const Program &program, std::span<const Example> examples, int num_inputs, int num_outputs,
                             const PostProcessOptions &options, ProfileData *profile) {
    if (!options.enabled || examples.empty()) return program;
    require_valid_program(program, num_inputs, num_outputs, "post-process input program");
    log(options.logger, log_level::kProgress, "Post-processing program with {} input instructions",
        program.instrs.size());

    VerificationOracle oracle(examples, num_inputs, num_outputs, options.verifier, profile);
    Program best = program;
    try {
        Program canonical = canonicalize_program(options.lut3 ? to_lut_program(program) : program, num_inputs);
        require_valid_program(canonical, num_inputs, num_outputs, "post-process canonical input program");
        if (!oracle.verify_candidate(canonical, program_key(canonical))) return program;
        best = std::move(canonical);

        Search search{.oracle = oracle, .options = options, .profile = profile, .resynthesis = {}};
        for (std::size_t phase_idx = 0; phase_idx < options.score_phases.size(); ++phase_idx) {
            const PostProcessScorePhase &phase = options.score_phases[phase_idx];
            if (phase.empty()) throw std::logic_error("post-process score phase must not be empty");
            log(options.logger, log_level::kTrace, "Post-process phase {}/{} metrics={}", phase_idx + 1,
                options.score_phases.size(), score_phase_summary(phase));
            const std::size_t before = best.instrs.size();
            search.run_phase(best, phase);
            if (best.instrs.size() < before) {
                log(options.logger, log_level::kProgress,
                    "Post-process phase {} reduced program from {} to {} instructions", phase_idx + 1, before,
                    best.instrs.size());
            }
        }
    } catch (const Interrupted &) {
        log(options.logger, log_level::kResult, "Post-processing was interrupted");
    }

    log(options.logger, log_level::kProgress, "Post-processing finished with {} output instructions",
        best.instrs.size());
    return best;
}
