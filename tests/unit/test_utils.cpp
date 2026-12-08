#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "coreflow/synthesis/config.hpp"
#include "coreflow/utils/json.hpp"
#include "coreflow/utils/yaml.hpp"

using namespace coreflow;

TEST_CASE("JSON dump/parse round trip", "[utils][json]") {
    Json j = Json::object();
    j["name"] = "a\"b\n";
    j["n"] = 42;
    j["pi"] = 3.5;
    j["flag"] = true;
    j["none"] = nullptr;
    Json arr = Json::array();
    arr.push(1);
    arr.push("x");
    j["list"] = arr;
    Json back = Json::parse(j.dump());
    REQUIRE(back.at("name").asString() == "a\"b\n");
    REQUIRE(back.at("n").asInt() == 42);
    REQUIRE(back.at("pi").asDouble() == 3.5);
    REQUIRE(back.at("flag").asBool());
    REQUIRE(back.at("none").isNull());
    REQUIRE(back.at("list").items().size() == 2);
    REQUIRE(back.dump() == j.dump());
}

TEST_CASE("JSON rejects malformed input", "[utils][json]") {
    REQUIRE_THROWS_AS(Json::parse("{\"a\": }"), CoreFlowError);
    REQUIRE_THROWS_AS(Json::parse("[1, 2"), CoreFlowError);
    REQUIRE_THROWS_AS(Json::parse("{} extra"), CoreFlowError);
}

TEST_CASE("YAML subset: maps, lists, scalars, comments", "[utils][yaml]") {
    Json j = parseYaml(
        "design:\n  name: full_adder   # comment\n  sources:\n    - examples/a.v\n    - examples/b.v\n"
        "synthesis:\n  max_iterations: 10\n  ratio: 0.5\n  enabled: true\n  label: \"x: y\"\n");
    REQUIRE(j.at("design").at("name").asString() == "full_adder");
    REQUIRE(j.at("design").at("sources").items().size() == 2);
    REQUIRE(j.at("synthesis").at("max_iterations").asInt() == 10);
    REQUIRE(j.at("synthesis").at("ratio").asDouble() == 0.5);
    REQUIRE(j.at("synthesis").at("enabled").asBool());
    REQUIRE(j.at("synthesis").at("label").asString() == "x: y");
}

TEST_CASE("YAML subset reports unsupported syntax with line numbers", "[utils][yaml]") {
    REQUIRE_THROWS_WITH(parseYaml("a: [1, 2]\n"), Catch::Matchers::ContainsSubstring("line 1"));
    REQUIRE_THROWS_WITH(parseYaml("a: 1\na: 2\n"), Catch::Matchers::ContainsSubstring("duplicate key"));
    REQUIRE_THROWS_WITH(parseYaml("a:\n\tb: 1\n"), Catch::Matchers::ContainsSubstring("tabs"));
}

TEST_CASE("Config: the spec's example configuration loads", "[config]") {
    Config c = Config::fromYamlText(
        "design:\n  name: full_adder\n  top: full_adder\n  sources:\n    - examples/full_adder.v\n"
        "synthesis:\n  strategy: hybrid\n  objective: area\n  max_iterations: 10\n"
        "optimization:\n  constant_folding: true\n  structural_hashing: true\n  bdd: true\n  aig: true\n  "
        "max_bdd_nodes: 100000\n  max_qm_inputs: 8\n"
        "technology:\n  library: generic\n"
        "verification:\n  enabled: true\n  mode: auto\n  random_vectors: 1000\n  seed: 42\n"
        "output:\n  directory: runs/full_adder\n  generate_graphs: true\n  generate_html: true\n");
    REQUIRE(c.design.top == "full_adder");
    REQUIRE(c.synthesis.strategy == Strategy::Hybrid);
    REQUIRE(c.optimization.maxBddNodes == 100000);
    REQUIRE(c.optimization.maxQmInputs == 8);
    REQUIRE(c.verification.seed == 42);
}

TEST_CASE("Config: validation collects every problem with useful hints", "[config]") {
    try {
        Config::fromYamlText(
            "synthesis:\n  strategy: magic\n  max_iterations: 0\noptimization:\n  max_qm_inputs: many\n  "
            "bbd: true\nverification:\n  mode: sometimes\nextra: 1\n");
        FAIL("expected an exception");
    } catch (const CoreFlowError& e) {
        std::string m = e.what();
        REQUIRE(m.find("unknown key 'extra'") != std::string::npos);
        REQUIRE(m.find("unknown key 'optimization.bbd'") != std::string::npos);
        REQUIRE(m.find("max_qm_inputs") != std::string::npos);
        REQUIRE(m.find("max_iterations") != std::string::npos);
        REQUIRE(m.find("magic") != std::string::npos);
    }
    REQUIRE_THROWS_WITH(Config::fromYamlText("verification:\n  mode: sometimes\n"),
                        Catch::Matchers::ContainsSubstring("verification.mode"));
}
