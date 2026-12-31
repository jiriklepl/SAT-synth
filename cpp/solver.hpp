#pragma once

#include "assumptions.hpp"
#include "datasets.hpp"
#include "logging.hpp"
#include "postprocess.hpp"
#include "profile.hpp"
#include "program.hpp"

#include <cstddef>
#include <cstdint>

#include <optional>
#include <string>

enum class SolveStatus : std::uint8_t {
    Sat,
    Unsat,
    Unknown,
    VerificationFailed,
};

constexpr std::size_t kDefaultCegisInitialSize = 64;
constexpr std::size_t kDefaultCegisCounterexamples = 1;
// With more Examples than this, the solver gets them as Counterexamples unless the options ask for all of them or for
// batches. Encoding them all takes time and memory in proportion to their number, while a few usually decide.
constexpr std::size_t kMaxExamplesAtOnce = 128;

struct SolveOptions {
    std::string solver{kDefaultSolver};
    EncodingOptions encoding;
    // Assumptions turn `force_ordered` and `force_useful` off: an assumed instruction may be out of order or unread,
    // and the solver would then call a budget impossible that has a program with the assumed instructions.
    Assumptions assumptions;
    // Programs consist of three-input lookup tables instead of two-input gates: for the solver, for the
    // assumptions and for post-processing. The result names AND, XOR and OR where a table computes one of them.
    bool lut3 = false;
    std::optional<std::size_t> batch_size;
    bool do_all = false;
    std::optional<bool> cegis;  // by default, `kMaxExamplesAtOnce` decides
    std::size_t cegis_initial_size = kDefaultCegisInitialSize;
    std::size_t cegis_counterexamples = kDefaultCegisCounterexamples;
    // The search for a program ends undecided after so many seconds. Post-processing and the final verification of the
    // program do not count.
    std::optional<double> timeout_seconds;
    PostProcessOptions postprocess;
    ProfileData *profile = nullptr;
    const Logger *logger = nullptr;
};

struct SolveResult {
    SolveStatus status = SolveStatus::Unknown;
    std::optional<Program> program;
    double elapsed_seconds = 0.0;
    std::size_t mismatch_count = 0;
};

SolveResult solve_dataset(const Dataset &dataset, const SolveOptions &options);
std::string make_smt2(const Dataset &dataset, const SolveOptions &options);
std::string make_dimacs(const Dataset &dataset, const SolveOptions &options);
