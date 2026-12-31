#include "datasets.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

void require_throws_message(const nlohmann::json &dataset_json, const std::string &message) {
    try {
        (void)build_dataset_from_json(dataset_json);
    } catch (const std::exception &exc) {
        REQUIRE(std::string(exc.what()) == message);
        return;
    }
    FAIL("expected building the Dataset to throw");
}

TEST_CASE("available datasets include the expected built-ins") {
    using namespace std::string_literals;

    std::vector<std::string> names = available_dataset_names();
    REQUIRE(std::ranges::find(names, "adder"s) != names.end());
    REQUIRE(std::ranges::find(names, "gol"s) != names.end());
    REQUIRE(std::ranges::find(names, "traffic"s) != names.end());
    REQUIRE(std::ranges::find(names, "life-compressed"s) != names.end());
}

TEST_CASE("built-in Datasets have the expected basic shapes") {
    const Dataset adder =
        build_dataset_from_json(nlohmann::json{{"type", "adder"}, {"num_inputs", 2}, {"budget", 2}});
    REQUIRE(adder.num_inputs == 2);
    REQUIRE(adder.num_outputs == 2);
    REQUIRE(adder.instruction_budget == 2);
    REQUIRE(adder.examples.size() == 4);

    const Dataset traffic = build_dataset_from_json(default_dataset_selector("traffic"));
    REQUIRE(traffic.num_inputs == 7);
    REQUIRE(traffic.num_outputs == 2);
    REQUIRE(traffic.examples.size() == 54);

    const Dataset life_compressed = build_dataset_from_json(default_dataset_selector("life-compressed"));
    REQUIRE(life_compressed.num_inputs == 7);
    REQUIRE(life_compressed.num_outputs == 1);
    REQUIRE(life_compressed.examples.size() == 96);
}

TEST_CASE("loading rejects unknown Datasets") {
    REQUIRE_THROWS(default_dataset_selector("missing"));
    REQUIRE_THROWS(build_dataset_from_json(nlohmann::json{{"type", "missing"}}));
}

TEST_CASE("the selector of a built-in Dataset rejects an unknown key, naming it") {
    nlohmann::json budget_selector = default_dataset_selector("life");
    REQUIRE(budget_selector.contains("budget"));
    REQUIRE_FALSE(budget_selector.contains("instructions"));
    budget_selector["budget"] = 9;
    REQUIRE(build_dataset_from_json(budget_selector).instruction_budget == 9);

    for (const char *key : {"instructions", "let_row", "budgte"}) {
        require_throws_message(nlohmann::json{{"type", "adder"}, {key, 2}},
                               std::string("unknown key in the dataset JSON: ") + key);
    }
    // `life` has no parameters, so its removed `max_examples` section is not read either.
    nlohmann::json life_selector = default_dataset_selector("life");
    life_selector["life"] = {{"max_examples", 4}, {"seed", 0}};
    require_throws_message(life_selector, "unknown key in the dataset JSON: life");
    // A section that a parameter path names is read, under either of its paths.
    REQUIRE(build_dataset_from_json(nlohmann::json{{"type", "cyclic-compressed"}, {"cyclic", {{"states", 3}}}})
                .examples.size() == 144);
}

TEST_CASE("a Quantified specification rejects an unknown key, naming it") {
    const nlohmann::json definition = {
        {"budget", 3},
        {"num_inputs", 1},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {0, 2}}}})},
        {"let_example", {{"b", "a"}}},
        {"inputs", {"bit(a)"}},
        {"outputs", {"bit(b)"}},
    };
    REQUIRE(build_dataset_from_json(definition).instruction_budget == 3);

    for (const char *key : {"instructions", "let_row", "wehre"}) {
        nlohmann::json unknown = definition;
        unknown[key] = 2;
        require_throws_message(unknown, std::string("unknown key in the dataset JSON: ") + key);
    }
}

TEST_CASE("specific dataset examples match documented rules") {
    const Dataset adder = build_dataset_from_json(nlohmann::json{{"type", "adder"}, {"num_inputs", 2}});
    REQUIRE_FALSE(adder.examples[0].input(0));
    REQUIRE_FALSE(adder.examples[0].input(1));
    REQUIRE(adder.examples[0].output_count() == 2);
    REQUIRE(adder.examples[0].output(0) == false);
    REQUIRE(adder.examples[0].output(1) == false);
    REQUIRE(adder.examples[3].input(0));
    REQUIRE(adder.examples[3].input(1));
    REQUIRE(adder.examples[3].output(0) == false);
    REQUIRE(adder.examples[3].output(1) == true);

    const Dataset critters = build_dataset_from_json(default_dataset_selector("critters"));
    REQUIRE_FALSE(critters.examples.front().input(0));
    REQUIRE_FALSE(critters.examples.front().input(1));
    REQUIRE_FALSE(critters.examples.front().input(2));
    REQUIRE_FALSE(critters.examples.front().input(3));
    REQUIRE(critters.examples.front().output(0) == true);
    REQUIRE(critters.examples.front().output(1) == true);
    REQUIRE(critters.examples.front().output(2) == true);
    REQUIRE(critters.examples.front().output(3) == true);
}

TEST_CASE("compact deterministic parametric datasets are supported") {
    const Dataset excitable = build_dataset_from_json(nlohmann::json{
        {"type", "excitable"},
        {"budget", 32},
        {"excitable", {{"states", 3}}},
    });
    REQUIRE(excitable.num_inputs == 18);
    REQUIRE(excitable.num_outputs == 2);
    REQUIRE(excitable.examples.size() == 19683);

    const Dataset cyclic = build_dataset_from_json(nlohmann::json{
        {"type", "cyclic"},
        {"budget", 48},
        {"cyclic", {{"states", 3}}},
    });
    REQUIRE(cyclic.num_inputs == 18);
    REQUIRE(cyclic.num_outputs == 2);
    REQUIRE(cyclic.examples.size() == 19683);

    const Dataset excitable_compressed = build_dataset_from_json(nlohmann::json{
        {"type", "excitable-compressed"},
        {"budget", 12},
        {"excitable-compressed", {{"states", 3}}},
    });
    REQUIRE(excitable_compressed.num_inputs == 8);
    REQUIRE(excitable_compressed.num_outputs == 2);
    REQUIRE(excitable_compressed.examples.size() == 144);

    const Dataset cyclic_compressed = build_dataset_from_json(nlohmann::json{
        {"type", "cyclic-compressed"},
        {"budget", 18},
        {"cyclic-compressed", {{"states", 3}}},
    });
    REQUIRE(cyclic_compressed.num_inputs == 8);
    REQUIRE(cyclic_compressed.num_outputs == 2);
    REQUIRE(cyclic_compressed.examples.size() == 144);
}

TEST_CASE("Quantified specifications and their parameter constraints are evaluated") {
    require_throws_message(
        nlohmann::json{
            {"type", "excitable"},
            {"excitable", {{"states", 2}}},
        },
        "excitable.states must be at least 3");
    require_throws_message(
        nlohmann::json{
            {"type", "cyclic"},
            {"cyclic", {{"states", 1}}},
        },
        "cyclic.states must be at least 2");

    const Dataset inline_quantified = build_dataset_from_json(nlohmann::json{
        {"budget", 3},
        {"num_inputs", 2},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({
                       nlohmann::json{{"var", "a"}, {"range", {0, 2}}},
                       nlohmann::json{{"var", "b"}, {"range", {0, 2}}},
                   })},
        {"let_example", {{"xor_val", "a ^ b"}}},
        {"inputs", {"bit(a)", "bit(b)"}},
        {"outputs", {"bit(xor_val)"}},
    });
    REQUIRE(inline_quantified.num_inputs == 2);
    REQUIRE(inline_quantified.num_outputs == 1);
    REQUIRE(inline_quantified.instruction_budget == 3);
    REQUIRE(inline_quantified.examples.size() == 4);
    REQUIRE(inline_quantified.examples[0].output(0) == false);
    REQUIRE(inline_quantified.examples[1].output(0) == true);
    REQUIRE(inline_quantified.examples[2].output(0) == true);
    REQUIRE(inline_quantified.examples[3].output(0) == false);
}

TEST_CASE("expression parser and native evaluator cover all operators and built-in functions") {
    nlohmann::json definition = {
        {"params",
         {
             {"flag", {{"default", true}, {"path", {"custom.flag", "fallback.flag"}}}},
             {"offset", {{"default", 3}, {"path", "custom.offset"}}},
         }},
        {"let",
         {
             {"w", "required_bits(4)"},
             {"derived", "+offset + (flag ? 1 : 0)"},
         }},
        {"budget", "derived"},
        {"num_inputs", "w + 2"},
        {"num_outputs", 12},
        {"forall",
         nlohmann::json::array({
             nlohmann::json{{"var", "a"}, {"values", {1, 3}}},
             nlohmann::json{{"var", "cells"}, {"tuple", {{"size", 2}, {"range", {0, 2}}}}},
         })},
        {"let_example",
         {
             {"sum_cells", "cells[0] + cells[1]"},
             {"dyn_cell", "cells[a == 3 ? 1 : 0]"},
             {"cnt_ones", "count(cells, 1)"},
             {"cnt_tail", "count(cells, 1, 1)"},
             {"pop", "popcount(a)"},
         }},
        {"where", "!(a == 1 && cells[0] == 1 && cells[1] == 1)"},
        {"inputs", {"bits(a, w)", "state_bits(cells, 1)"}},
        {"outputs",
         {
             "bit(a == 3 && sum_cells >= 1)",
             "bit(a == 1 || sum_cells == 0)",
             "bit((a + 5) / 2 == 3 && (a + 5) % 2 == 0)",
             "bit((a << 1) >> 1 == a)",
             "bit(((a & 1) ^ (a | 2)) != 0)",
             "bit((-a < 0) && (~0 < 0))",
             "bit(dyn_cell <= 1 && dyn_cell >= 0)",
             "bit(cnt_ones > cnt_tail)",
             "bit(pop == (a == 3 ? 2 : 1))",
             "a == 1 ? null : bit(true)",
             "bit(false)",
             "sum_cells == 1",
         }},
    };

    const Dataset dataset = build_dataset_from_json(definition);
    REQUIRE(dataset.instruction_budget == 4);
    REQUIRE(dataset.num_inputs == 4);
    REQUIRE(dataset.num_outputs == 12);
    // Total domain is 2 * 2 * 2 = 8, minus 1 filtered by `where` = 7
    REQUIRE(dataset.examples.size() == 7);
    // First example: a=1, cells=(0, 0) -> a==1 so output 9 is null (don't care), output 10 is false
    REQUIRE_FALSE(dataset.examples.front().output(9).has_value());
    REQUIRE(dataset.examples.front().output(10) == false);
}

TEST_CASE("expression parser and dataset compiler reject invalid expressions and Dataset JSON") {
    // Unknown dataset or path traversal
    REQUIRE_THROWS(build_dataset_from_json(nlohmann::json{{"type", "../adder"}}));
    REQUIRE_THROWS(build_dataset_from_json(nlohmann::json{{"type", "a/b"}}));
    REQUIRE_THROWS(build_dataset_from_json(nlohmann::json::object()));

    auto base_spec = []() -> nlohmann::json {
        return {
            {"budget", 1},
            {"num_inputs", 1},
            {"num_outputs", 1},
            {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {0, 2}}}})},
            {"inputs", {"bit(a)"}},
            {"outputs", {"bit(a)"}},
        };
    };

    // Cyclic static let
    {
        nlohmann::json s = base_spec();
        s["let"] = {{"x", "y + 1"}, {"y", "x + 1"}};
        REQUIRE_THROWS(build_dataset_from_json(s));
    }

    // Cyclic let_example
    {
        nlohmann::json s = base_spec();
        s["let_example"] = {{"x", "y + 1"}, {"y", "x + 1"}};
        s["outputs"] = {"bit(x)"};
        REQUIRE_THROWS(build_dataset_from_json(s));
    }

    // Division by zero and modulo by zero
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(1 / 0)"};
        require_throws_message(s, "Division by zero in dataset expression");
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(1 % 0)"};
        require_throws_message(s, "Modulo by zero in dataset expression");
    }

    // Unknown variable, unknown tuple, unknown function, trailing characters
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(unknown_var)"};
        REQUIRE_THROWS(build_dataset_from_json(s));
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(unknown_tuple[0])"};
        REQUIRE_THROWS(build_dataset_from_json(s));
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(unknown_fn(a))"};
        REQUIRE_THROWS(build_dataset_from_json(s));
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(a) trailing"};
        REQUIRE_THROWS(build_dataset_from_json(s));
    }

    // Tuple index out of bounds
    {
        nlohmann::json s = base_spec();
        s["forall"] = nlohmann::json::array({nlohmann::json{{"var", "cells"}, {"tuple", {{"size", 2}, {"range", {0, 2}}}}}});
        s["inputs"] = {"state_bits(cells, 1)"};
        s["num_inputs"] = 2;
        s["outputs"] = {"bit(cells[5])"};
        require_throws_message(s, "Tuple index out of bounds");
    }

    // Null in inputs or scalar context, bit-list in scalar context, negative bits width
    {
        nlohmann::json s = base_spec();
        s["inputs"] = {"null"};
        require_throws_message(s, "input values cannot be null");
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(1 + null)"};
        require_throws_message(s, "null cannot be evaluated as a scalar");
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bit(1 + bits(a, 1))"};
        require_throws_message(s, "Bit-list expression cannot be evaluated as a scalar");
    }
    {
        nlohmann::json s = base_spec();
        s["outputs"] = {"bits(a, -1)"};
        require_throws_message(s, "bits() width must be non-negative");
    }

    // Empty dataset after where filtering
    {
        nlohmann::json s = base_spec();
        s["where"] = "0";
        require_throws_message(s, "Dataset contains no examples");
    }
}

TEST_CASE("a Quantified specification defines every variable once") {
    const nlohmann::json scalar = {{"var", "x"}, {"range", {0, 4}}};
    const nlohmann::json tuple = {{"var", "x"}, {"tuple", {{"size", 2}, {"range", {0, 2}}}}};
    const auto definition = [](nlohmann::json forall) -> nlohmann::json {
        return {{"budget", 1}, {"num_inputs", 1}, {"num_outputs", 1}, {"forall", std::move(forall)},
                {"inputs", {"bit(1)"}}, {"outputs", {"bit(1)"}}};
    };
    REQUIRE_NOTHROW(build_dataset_from_json(definition({scalar})));
    REQUIRE_NOTHROW(build_dataset_from_json(definition({tuple})));

    const std::string twice = "Variable is defined twice in the dataset: x";
    require_throws_message(definition({scalar, scalar}), twice);
    require_throws_message(definition({tuple, tuple}), twice);
    require_throws_message(definition({scalar, tuple}), twice);
    for (const char *section : {"let", "let_example"}) {
        nlohmann::json shadowed = definition({scalar});
        shadowed[section] = {{"x", "1"}};
        require_throws_message(shadowed, twice);
    }
    nlohmann::json parameter = definition({tuple});
    parameter["params"] = {{"x", {{"path", "a.x"}, {"default", 1}}}};
    require_throws_message(parameter, twice);
    parameter["forall"] = nlohmann::json::array();
    REQUIRE_NOTHROW(build_dataset_from_json(parameter));
    parameter["let"] = {{"x", "1"}};
    require_throws_message(parameter, twice);
}

TEST_CASE("the domain of a quantified variable does not depend on another one") {
    // `a` has no single value where the domains are set up, in whichever order they come.
    const nlohmann::json a = {{"var", "a"}, {"range", {0, 4}}};
    const nlohmann::json range = {{"var", "b"}, {"range", {0, "a + 1"}}};
    const nlohmann::json values = {{"var", "b"}, {"values", {0, "a"}}};
    const nlohmann::json size = {{"var", "b"}, {"tuple", {{"size", "a"}, {"range", {0, 2}}}}};
    for (const nlohmann::json &b : {range, values, size}) {
        for (const nlohmann::json &forall : {nlohmann::json::array({a, b}), nlohmann::json::array({b, a})}) {
            require_throws_message({{"budget", 1}, {"num_inputs", 2}, {"num_outputs", 1}, {"forall", forall},
                                    {"inputs", {"bits(a, 2)"}}, {"outputs", {"bit(1)"}}},
                                   "Unknown variable in static dataset expression: a");
        }
    }
}

TEST_CASE("sampling that finds no example is not taken for a dataset without examples") {
    const nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 20},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "x"}, {"range", {0, 1048576}}}})},
        {"where", "x == 777777"},
        {"inputs", {"bits(x, 20)"}},
        {"outputs", {"bit(1)"}},
    };
    require_throws_message(definition, "`where` holds for none of the sampled assignments; "
                                       "--max-materialized-examples 1048576 tries them all");
    DatasetLoadOptions all;
    all.max_materialized_examples = 1048576;
    REQUIRE(build_dataset_from_json(definition, all).examples.size() == 1);
}

TEST_CASE("dataset expressions use wrapping 64-bit arithmetic with total shifts") {
    // Every expression is true for all values of the quantified variable.
    const std::vector<std::string> truths = {
        "(1 << 63) < 0",
        "(1 << 64) == 0",
        "(1 << (0 - 1)) == 0",
        "(a << 200) == 0",
        "(8 >> 64) == 0",
        "((0 - 8) >> 1) == 0 - 4",
        "((0 - 8) >> 70) == 0 - 1",
        "((0 - 8) >> (0 - 1)) == 0 - 1",
        "9223372036854775807 + 1 < 0",
        "(0 - 9223372036854775807) - 2 > 0",
        "9223372036854775807 * 2 == 0 - 2",
        "-(0 - 9223372036854775807 - 1) < 0",
        "(0 - 9223372036854775807 - 1) / (0 - 1) < 0",
        "(0 - 9223372036854775807 - 1) % (0 - 1) == 0",
        "7 / (0 - 2) == 0 - 3 && 7 % (0 - 2) == 1",
    };
    nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 1},
        {"num_outputs", truths.size()},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {0, 2}}}})},
        {"inputs", {"bit(a)"}},
        {"outputs", nlohmann::json::array()},
    };
    for (const std::string &truth : truths) definition["outputs"].push_back("bit(" + truth + ")");

    const Dataset dataset = build_dataset_from_json(definition);
    REQUIRE(dataset.examples.size() == 2);
    for (const Example &example : dataset.examples) {
        for (std::size_t idx = 0; idx < truths.size(); ++idx) {
            INFO(truths[idx]);
            REQUIRE(example.output(idx) == true);
        }
    }
}

TEST_CASE("bits() wider than a scalar repeats the sign bit") {
    const std::size_t width = 70;
    nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 1},
        {"num_outputs", 2 * width},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {0, 2}}}})},
        {"inputs", {"bit(a)"}},
        {"outputs", {"bits(1, 70)", "bits(0 - 2, 70)"}},
    };
    const Dataset dataset = build_dataset_from_json(definition);
    for (const Example &example : dataset.examples) {
        for (std::size_t bit = 0; bit < width; ++bit) {
            REQUIRE(example.output(bit) == (bit == 0));
            REQUIRE(example.output(width + bit) == (bit != 0));
        }
    }
}

TEST_CASE("Quantified specifications reject integers that do not fit and negative tuple sizes") {
    nlohmann::json definition = {
        {"budget", 1},
        {"num_inputs", 1},
        {"num_outputs", 1},
        {"forall", nlohmann::json::array({nlohmann::json{{"var", "a"}, {"range", {0, 2}}}})},
        {"inputs", {"bit(a)"}},
        {"outputs", {"bit(a == 9223372036854775808)"}},
    };
    require_throws_message(definition, "Integer literal out of range in expression: bit(a == 9223372036854775808)");

    definition["outputs"] = {"bit(a)"};
    definition["forall"] =
        nlohmann::json::array({nlohmann::json{{"var", "cells"}, {"tuple", {{"size", "0 - 1"}, {"range", {0, 2}}}}}});
    definition["inputs"] = {"state_bits(cells, 1)"};
    require_throws_message(definition, "Tuple size must be non-negative for variable: cells");
}

TEST_CASE("make_example reads bit strings from left to right") {
    const Example example = make_example("100", "01");
    REQUIRE(example.input_count() == 3);
    REQUIRE(example.input(0));
    REQUIRE_FALSE(example.input(1));
    REQUIRE_FALSE(example.input(2));
    REQUIRE(example.output_count() == 2);
    REQUIRE(example.output(0) == false);
    REQUIRE(example.output(1) == true);

    const Example listed = make_example({true, false, false}, {false, true});
    REQUIRE(listed.inputs == example.inputs);
    REQUIRE(listed.output_values == example.output_values);
    REQUIRE(listed.output_dont_care == example.output_dont_care);
}

TEST_CASE("make_example marks don't-care outputs") {
    const Example example = make_example("1", "010", "001");
    REQUIRE(example.output(0) == false);
    REQUIRE(example.output(1) == true);
    REQUIRE_FALSE(example.output(2).has_value());

    const Example listed = make_example({true}, {false, true, std::nullopt});
    REQUIRE(listed.output_values == example.output_values);
    REQUIRE(listed.output_dont_care == example.output_dont_care);

    REQUIRE_THROWS_AS(make_example("1", "010", "01"), std::invalid_argument);
    REQUIRE_THROWS_AS(make_example("1x", "0"), std::invalid_argument);
}
