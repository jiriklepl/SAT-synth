#pragma once

#include "datasets.hpp"

#include <nlohmann/json.hpp>

#include <string>

nlohmann::json dataset_to_json(const Dataset &dataset);
Dataset load_explicit_examples(const nlohmann::json &description);
Dataset load_dataset_file(const std::string &path, const DatasetLoadOptions &options = {});
