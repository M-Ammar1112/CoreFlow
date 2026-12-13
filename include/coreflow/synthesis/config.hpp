#pragma once
// OpenLane-inspired configuration (YAML / JSON) with strict validation.
#include <string>
#include <vector>

#include "coreflow/synthesis/strategies.hpp"

namespace coreflow {

struct Config {
    struct Design {
        std::string name;  // defaults to the top module name
        std::string top;   // empty = auto-detect
        std::vector<std::string> sources;
        std::vector<std::string> defines;      // "NAME" or "NAME=VALUE"
        std::vector<std::string> includeDirs;  // `include search path
        bool ignoreInitial = false;            // skip initial blocks with a warning
        bool xAsZero = false;                  // resolve x/z (don't care) bits to 0 with a warning
    } design;
    struct Synthesis {
        Strategy strategy = Strategy::Hybrid;
        Objective objective = Objective::Area;
        int maxIterations = 10;
        bool allowLatches = true;  // infer level-sensitive latches; false = reject them as errors
    } synthesis;
    OptimizationOptions optimization;
    struct Technology {
        std::string library = "generic";
        std::vector<std::string> dontUse;  // Liberty cell-name globs to ignore
    } technology;
    struct Verification {
        bool enabled = true;
        std::string mode = "auto";  // auto | exhaustive | random
        uint64_t randomVectors = 1000;
        uint64_t seed = 42;
        unsigned exhaustiveLimit = 18;
        bool formal = true;  // BDD proof (lowered network vs mapped netlist)
        bool sat = false;    // additionally run the SAT miter check
        uint64_t satDecisionLimit = 2000000;
        double rtlTimeBudgetSeconds = 60;  // cap on RTL-interpreter simulation time (0 = unlimited)
    } verification;
    struct Output {
        std::string directory;  // empty = runs/<design name>
        bool generateGraphs = true;
        bool generateHtml = true;
        std::vector<std::string> emit = {"blif", "yosys"};  // exchange formats: blif, aag, aig, yosys
    } output;
    bool verbose = false;

    /// Parses and validates a configuration tree. Collects every problem and throws CoreFlowError with all of
    /// them.
    static Config fromJson(const Json& j);
    static Config fromYamlText(const std::string& text);
    static Config fromFile(const std::string& path);
    [[nodiscard]] Json toJson() const;
    /// Semantic validation (ranges, enumerations); throws CoreFlowError listing all problems.
    void validate() const;
};

}  // namespace coreflow
