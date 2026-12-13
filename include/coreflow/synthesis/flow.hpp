#pragma once
// The end-to-end synthesis flow: parse -> elaborate -> optimise -> map -> analyse -> verify.
#include <memory>
#include <string>
#include <vector>

#include "coreflow/analysis/analysis.hpp"
#include "coreflow/frontend/ast.hpp"
#include "coreflow/mapping/mapper.hpp"
#include "coreflow/synthesis/config.hpp"
#include "coreflow/verification/equivalence.hpp"

namespace coreflow {

struct VerificationSummary {
    bool enabled = false;
    EquivStatus overall = EquivStatus::NotRun;
    EquivResult rtlSimulation;  // independent RTL interpreter vs. the mapped netlist
    EquivResult formal;         // BDD proof: lowered Boolean network vs. mapped netlist
    EquivResult sat;            // optional SAT proof
    EquivResult reparse;        // the written structural Verilog, re-parsed, vs. the lowered network
    std::string note;
    std::vector<std::string> log;
};

struct SynthesisResult {
    Config config;
    std::string designName, topName;
    std::shared_ptr<const Library> library;

    std::shared_ptr<ast::Design> design;
    Network lowered;                // Boolean network straight from RTL lowering
    Network optimized;              // after the synthesis strategy
    MappedNetlist baselineNetlist;  // lowered network mapped with the same library/objective
    MappedNetlist netlist;          // optimised network mapped
    MapStats mapStats;
    NetworkStats loweredStats, optimizedStats;
    NetlistAnalysis baselineAnalysis, analysis;
    SynthesisStats synth;
    VerificationSummary verification;
    StageTimes times;

    bool fromNetworkFile = false;          // input was a BLIF/AIGER network, not RTL
    std::string netlistVerilog;            // structural Verilog text
    std::string cellModels;                // simulation models of the library cells
    std::vector<std::string> diagnostics;  // formatted frontend warnings
    size_t sourceLines = 0;
};

/// Runs the whole flow in memory (no files are written; see reporting/run_directory.hpp).
/// Throws FrontendError for RTL problems (message = formatted diagnostics) and CoreFlowError otherwise.
SynthesisResult runSynthesis(const Config& config, Logger& log);

/// Verification of an arbitrary netlist.v against RTL (used by `coreflow verify`).
struct VerifyRequest {
    std::vector<std::string> rtlSources;
    std::string netlistPath;
    std::string top;
    std::string library = "generic";
    std::vector<std::string> dontUse;
    SimOptions sim;
    bool sat = false;
    std::vector<std::string> defines;
    std::vector<std::string> includeDirs;
    bool ignoreInitial = false;
    bool xAsZero = false;
};
VerificationSummary verifyFiles(const VerifyRequest& req, Logger& log);

}  // namespace coreflow
