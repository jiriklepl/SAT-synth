#pragma once

#include "datasets.hpp"
#include "profile.hpp"
#include "program.hpp"
#include "quantified_specification.hpp"

#include <z3++.h>

#include <cstddef>

#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

// Proves (or disproves) that a concrete straight-line `Program` realises a Quantified specification for *every*
// assignment of the `forall` variables, using only quantifier-free bit-vector Z3 queries.
//
// The specification is lowered once at construction (quantified variables become fixed-width bit-vector constants, the
// `inputs` / `outputs` emitters become Boolean expressions plus "care" bits for `null` outputs). Each query then
// instantiates the candidate program as plain Boolean gates and asks Z3 for an assignment on which some cared-for
// output differs: a combinational miter.
class SymbolicVerifier {
public:
    explicit SymbolicVerifier(std::shared_ptr<const QuantifiedSpecification> specification);

    // Proves that every Example can be evaluated. Throws std::runtime_error with the message of the native evaluator if
    // some assignment makes an expression divide by zero or read outside a tuple, or an input null; returns false if Z3
    // gives up.
    bool prove_defined(std::optional<int> timeout_ms = std::nullopt, ProfileData *profile = nullptr);

    // Returns up to `max_counterexamples` distinct Examples on which `program` is wrong; empty means proven.
    // If Z3 gives up, because of the limit or of Ctrl-C, this sets `*gave_up`; without `gave_up` it throws
    // std::runtime_error. Starts with `prove_defined` if that has not succeeded yet.
    std::vector<Example> find_counterexamples(const Program &program, std::size_t max_counterexamples = 1,
                                              std::optional<int> timeout_ms = std::nullopt,
                                              ProfileData *profile = nullptr, bool *gave_up = nullptr);

private:
    struct VarBinding {
        enum class Kind { Scalar, TupleCell } kind;
        std::size_t slot;
        std::size_t cell;
        z3::expr raw;  // narrow bit-vector variable actually seen by the solver
    };

    // An assignment of the quantified variables, if the result is z3::sat.
    struct Answer {
        z3::check_result result = z3::unknown;
        std::optional<EvalEnv> assignment;
    };

    // Looks for an assignment for which `condition` holds. The result is z3::unknown also if there is no time.
    Answer find_assignment(const z3::expr &condition, std::optional<int> timeout_ms, ProfileData *profile);

    std::shared_ptr<const QuantifiedSpecification> specification_;
    z3::context ctx_;
    std::vector<VarBinding> bindings_;
    std::vector<z3::expr> ranges_;  // constrain the quantified variables to their domains
    z3::expr where_;
    // One of these holds wherever the evaluation of an Example fails, whether or not `where_` holds there. Empty once
    // `prove_defined` has succeeded.
    std::vector<z3::expr> failures_;
    std::vector<z3::expr> input_values_;
    std::vector<z3::expr> output_values_;
    std::vector<z3::expr> output_cares_;
};

// Counterexamples that the oracle asks the symbolic verifier for when it rejects a candidate: a few Counterexamples
// sharpen the example basis more than one does and cost little once the solver has found the first.
constexpr std::size_t kOracleCounterexamples = 4;

// Unified candidate verification oracle combining fast 64-bit word-parallel simulation on the active
// `PackedExamples` basis with exact symbolic miter verification against the Quantified specification of a Dataset
// that is not Materialized.
class VerificationOracle {
public:
    VerificationOracle(std::span<const Example> initial_examples, int num_inputs, int num_outputs,
                       SymbolicVerifier *verifier = nullptr, ProfileData *profile = nullptr);

    int num_inputs() const noexcept { return num_inputs_; }
    int num_outputs() const noexcept { return num_outputs_; }
    std::span<const Example> examples() const noexcept { return examples_; }
    const PackedExamples &packed() const noexcept { return packed_; }
    std::size_t basis_generation() const noexcept { return basis_generation_; }

    void mark_verified(const std::string &key);
    void add_examples(std::span<const Example> learned);

    // Throws `Interrupted` if Ctrl-C ends a proof without a limit; a proof that runs out of time is a rejection.
    bool verify_candidate(const Program &candidate, const std::string &canonical_key = {},
                          std::optional<int> timeout_ms = std::nullopt,
                          std::size_t max_counterexamples = kOracleCounterexamples);

private:
    std::vector<Example> examples_;
    PackedExamples packed_;
    int num_inputs_ = 0;
    int num_outputs_ = 0;
    SymbolicVerifier *verifier_ = nullptr;
    ProfileData *profile_ = nullptr;
    std::set<std::string> verified_keys_;
    std::size_t basis_generation_ = 0;
};

