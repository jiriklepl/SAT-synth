#include "dataset_json.hpp"

#include "datasets.hpp"

#include <cstddef>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

// The keys of a Dataset JSON with explicit Examples.
constexpr auto kExplicitExamplesKeys =
    std::to_array<std::string_view>({"num_inputs", "num_outputs", "budget", "examples"});

}  // namespace

nlohmann::json dataset_to_json(const Dataset &dataset) {
    nlohmann::json result;
    result["num_inputs"] = dataset.num_inputs;
    result["num_outputs"] = dataset.num_outputs;
    result["budget"] = dataset.instruction_budget;
    result["examples"] = nlohmann::json::array();
    for (const auto &example : dataset.examples) {
        nlohmann::json raw_example;
        raw_example["inputs"] = nlohmann::json::array();
        raw_example["outputs"] = nlohmann::json::array();
        for (std::size_t input_idx = 0; input_idx < example.input_count(); ++input_idx) {
            raw_example["inputs"].push_back(example.input(input_idx));
        }
        for (std::size_t output_idx = 0; output_idx < example.output_count(); ++output_idx) {
            const auto output = example.output(output_idx);
            if (output.has_value()) {
                raw_example["outputs"].push_back(*output);
            } else {
                raw_example["outputs"].push_back(nullptr);
            }
        }
        result["examples"].push_back(std::move(raw_example));
    }
    return result;
}

Dataset load_explicit_examples(const nlohmann::json &definition) {
    for (const auto &[key, _] : definition.items()) {
        if (!std::ranges::contains(kExplicitExamplesKeys, key)) {
            throw std::runtime_error(std::format("unknown key in the dataset JSON: {}", key));
        }
    }
    Dataset result;
    result.num_inputs = definition.at("num_inputs").get<int>();
    result.num_outputs = definition.at("num_outputs").get<int>();
    result.instruction_budget = definition.value("budget", kDefaultInstructionBudget);
    if (result.num_inputs <= 0 || result.num_outputs <= 0 || result.instruction_budget < 0) {
        throw std::runtime_error("Invalid num_inputs, num_outputs, or budget");
    }

    for (const auto &raw_ex : definition.at("examples")) {
        Example ex;
        for (const auto &raw_input : raw_ex.at("inputs")) {
            if (!raw_input.is_boolean()) {
                throw std::runtime_error("Input values must be booleans");
            }
            ex.push_input(raw_input.get<bool>());
        }
        for (const auto &raw_output : raw_ex.at("outputs")) {
            if (raw_output.is_null()) {
                ex.push_output(std::nullopt);
            } else if (raw_output.is_boolean()) {
                ex.push_output(raw_output.get<bool>());
            } else {
                throw std::runtime_error("Output values must be booleans or null");
            }
        }
        if (static_cast<int>(ex.input_count()) != result.num_inputs ||
            static_cast<int>(ex.output_count()) != result.num_outputs) {
            throw std::runtime_error("Example length does not match declared input/output sizes");
        }
        result.examples.push_back(std::move(ex));
    }
    if (result.examples.empty()) {
        throw std::runtime_error("Dataset contains no examples");
    }
    return result;
}

Dataset load_dataset_file(const std::string &path, const DatasetLoadOptions &options) {
    std::ifstream in(path);
    if (!in) {
        throw std::runtime_error(std::format("Dataset file not found: {}", path));
    }
    nlohmann::json dataset_json;
    in >> dataset_json;

    if (dataset_json.contains("examples")) return load_explicit_examples(dataset_json);
    return build_dataset_from_json(dataset_json, options);
}
