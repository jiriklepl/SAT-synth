#pragma once

#include <boost/dynamic_bitset.hpp>

#include <nlohmann/json.hpp>

#include <cstddef>

#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

constexpr int kDefaultInstructionBudget = 16;

struct Example {
    boost::dynamic_bitset<> inputs;
    boost::dynamic_bitset<> output_values;
    boost::dynamic_bitset<> output_dont_care;

    std::size_t input_count() const;
    std::size_t output_count() const;
    bool input(std::size_t idx) const;
    std::optional<bool> output(std::size_t idx) const;
    void push_input(bool value);
    void push_output(std::optional<bool> value);
};

struct QuantifiedSpecification;

constexpr std::size_t kDefaultMaxMaterializedExamples = 65536;
constexpr std::size_t kExportMaxMaterializedExamples = std::size_t{1} << 22U;
constexpr std::size_t kDefaultBasisSize = 64;

struct Dataset {
    // Every example when `fully_materialized`; otherwise a seed basis of valid examples.
    std::vector<Example> examples;
    int num_inputs = 0;
    int num_outputs = 0;
    int instruction_budget = kDefaultInstructionBudget;
    // Present for a Dataset given by a Quantified specification.
    std::shared_ptr<const QuantifiedSpecification> quantified;
    bool fully_materialized = true;
    std::size_t domain_size = 0;
};

struct DatasetLoadOptions {
    // Quantified domains larger than this are not unrolled; they are solved symbolically.
    std::size_t max_materialized_examples = kDefaultMaxMaterializedExamples;
    std::size_t basis_size = kDefaultBasisSize;
    unsigned seed = 0;
};

std::vector<std::string> available_dataset_names();
// A Dataset JSON either defines a Dataset (a definition: a Quantified specification, as in datasets/*.json) or selects
// a built-in one (a selector: its name as `type`, and values for the parameters that its definition reads). Any other
// top-level key is an error.

// Throws naming the first top-level key of `dataset_json` that is neither one of `keys` nor one of `sections`.
void reject_unknown_keys(const nlohmann::json &dataset_json, std::span<const std::string_view> keys,
                         const std::set<std::string> &sections = {});

// The selector of the built-in Dataset `name`, with the default parameters and Instruction budget of its definition.
nlohmann::json default_dataset_selector(const std::string &name);
// The Dataset that `selector` selects, or that it defines if it has `forall`. The `budget` of a selector overrides the
// Instruction budget of the definition.
Dataset build_dataset_from_json(const nlohmann::json &selector, const DatasetLoadOptions &options = {});

// An example spelled as bit strings read from left to right: character `i` of `inputs` is input `i`, and likewise for
// `outputs`. A '1' in `dont_care` marks the output at that position as a don't-care; without it every output counts.
Example make_example(std::string_view inputs, std::string_view outputs,
                     std::optional<std::string_view> dont_care = std::nullopt);
// The same from listed values, where `std::nullopt` is a don't-care output.
Example make_example(std::initializer_list<bool> inputs, std::initializer_list<std::optional<bool>> outputs);
