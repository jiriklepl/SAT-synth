#pragma once

#include "assumptions.hpp"
#include "datasets.hpp"
#include "mask.hpp"
#include "profile.hpp"
#include "program.hpp"

#include <z3++.h>

#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

struct PackedBatchEncoding {
    std::vector<z3::expr> constraints;
    std::vector<z3::expr> outputs;
};

std::vector<z3::expr> build_program(z3::context &ctx, const ProgramShape &shape, const EncodingOptions &options,
                                    ProfileData *profile = nullptr);
PackedBatchEncoding build_packed_batch(z3::context &ctx, std::span<const PackedMask> input_masks,
                                       const std::string &tag, const ProgramShape &shape,
                                       const EncodingOptions &options, ProfileData *profile = nullptr);
z3::expr packed_mask_value(z3::context &ctx, const PackedMask &mask);
std::vector<z3::expr> build_assumption_constraints(z3::context &ctx, const ProgramShape &shape,
                                                   const Assumptions &assumptions);
void add_exprs(z3::solver &solver, std::span<const z3::expr> exprs);
void add_example_constraints(z3::context &ctx, z3::solver &solver, std::span<const Example> examples,
                             const std::string &tag, const ProgramShape &shape, const EncodingOptions &options,
                             ProfileData *profile = nullptr);
Program extract_program(z3::context &ctx, const z3::model &model, const ProgramShape &shape);
// The tactic that simplifies with `simplifier`, bit-blasts and hands the result to `backend`.
z3::tactic bit_blast_tactic(z3::context &ctx, const char *simplifier, const char *backend);
// `solver_choice` is one of the `kSolver...` names of program.hpp.
z3::solver make_solver(z3::context &ctx, std::string_view solver_choice = kDefaultSolver);

// Whether Ctrl-C ended the last check of `solver`, and not a limit.
bool was_interrupted(const z3::solver &solver);

// Thrown when Ctrl-C ends a query of post-processing, which then stops with the best Program so far.
struct Interrupted : std::runtime_error {
    Interrupted() : std::runtime_error("interrupted") {}
};
