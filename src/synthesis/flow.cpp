#include "coreflow/synthesis/flow.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "coreflow/frontend/elaborator.hpp"
#include "coreflow/frontend/parser.hpp"
#include "coreflow/reporting/netlist_writer.hpp"
#include "coreflow/synthesis/cost.hpp"
#include "coreflow/utils/text.hpp"

namespace coreflow {
namespace {

SimOptions simOptions(const Config::Verification& v) {
    SimOptions s;
    s.mode = v.mode;
    s.exhaustiveLimit = v.exhaustiveLimit;
    s.randomVectors = v.randomVectors;
    s.seed = v.seed;
    return s;
}

void logResult(Logger& log, const std::string& what, const EquivResult& r) {
    log.info(what + ": " + toString(r.status) + " [" + r.method + "] " + r.detail, "verification");
    if (r.cex.valid) log.error("counterexample: " + r.cex.describe(), "verification");
}

/// Compares an implementation network against the RTL (interpreter) and the lowered Boolean network (formal).
void compare(VerificationSummary& v, const ast::Design& design, const std::string& top,
             const Network& lowered, const Network& impl, const Config::Verification& cfg, Logger& log) {
    SimOptions so = simOptions(cfg);
    try {
        RtlEvaluator rtl(design, top);
        v.rtlSimulation = simulateAgainstRtl(rtl, impl, so);
        logResult(log, "RTL interpreter vs netlist", v.rtlSimulation);
    } catch (const CoreFlowError& e) {
        v.rtlSimulation = simulateEquivalence(lowered, impl, so);
        v.rtlSimulation.detail += std::string(" (RTL interpreter unavailable: ") + e.what() +
                                  "; compared against the lowered Boolean network instead)";
        v.note =
            "The independent RTL interpreter could not be used for this design, so the RTL-to-network "
            "lowering was not independently simulated.";
        logResult(log, "lowered network vs netlist (simulation)", v.rtlSimulation);
    }
    if (cfg.formal) {
        v.formal = checkEquivalenceBdd(lowered, impl, BddLimits{500000, 20.0});
        logResult(log, "lowered network vs netlist (BDD)", v.formal);
    }
    if (cfg.sat) {
        v.sat = checkEquivalenceSat(lowered, impl, cfg.satDecisionLimit);
        logResult(log, "lowered network vs netlist (SAT)", v.sat);
    }
}

void decideOverall(VerificationSummary& v) {
    const EquivResult* all[] = {&v.rtlSimulation, &v.formal, &v.sat, &v.reparse};
    for (auto* r : all)
        if (r->status == EquivStatus::NotEquivalent) {
            v.overall = EquivStatus::NotEquivalent;
            return;
        }
    bool formalProof =
        v.formal.status == EquivStatus::ProvenEquivalent || v.sat.status == EquivStatus::ProvenEquivalent;
    bool rtlFull = v.rtlSimulation.status == EquivStatus::ProvenEquivalent;  // exhaustive enumeration
    bool rtlSim = v.rtlSimulation.status == EquivStatus::SimulationPassed;
    if (rtlFull)  // exhaustive enumeration of the RTL against the netlist is itself a proof
        v.overall = EquivStatus::ProvenEquivalent;
    else if (formalProof && !rtlSim && v.rtlSimulation.status == EquivStatus::NotRun)
        v.overall = EquivStatus::ProvenEquivalent;
    else if (rtlSim)
        v.overall = EquivStatus::SimulationPassed;
    else if (formalProof)
        v.overall = EquivStatus::SimulationPassed;
    else
        v.overall = EquivStatus::Inconclusive;
    if (v.overall == EquivStatus::SimulationPassed && formalProof)
        v.note += (v.note.empty() ? "" : " ") + std::string(
                                                    "Formal proof covers lowered-network vs netlist; RTL vs "
                                                    "netlist was only checked by seeded random simulation.");
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw CoreFlowError("cannot open '" + path + "'");
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

SynthesisResult runSynthesis(const Config& config, Logger& log) {
    SynthesisResult r;
    r.config = config;
    r.design = std::make_shared<ast::Design>();
    Diagnostics diag;
    Network lowered;
    try {
        {
            ScopedStage st(r.times, "parse");
            if (config.design.sources.empty()) throw CoreFlowError("no Verilog sources given");
            for (const auto& src : config.design.sources) {
                log.info("parsing " + src);
                {
                    std::string text = readFile(src);
                    r.sourceLines += static_cast<size_t>(std::count(text.begin(), text.end(), '\n')) + 1;
                }
                frontend::parseFile(src, diag, *r.design);
            }
        }
        {
            ScopedStage st(r.times, "elaborate");
            r.topName =
                config.design.top.empty() ? frontend::findTopModule(*r.design, diag) : config.design.top;
            log.info("elaborating top module '" + r.topName + "'");
            frontend::ElabResult er = frontend::elaborate(*r.design, r.topName, diag);
            lowered = std::move(er.network);
        }
    } catch (const FrontendError&) {
        throw FrontendError(std::string(trim(diag.formatAll())));
    }
    for (const auto& d : diag.all())
        if (d.severity == Severity::Warning) {
            r.diagnostics.push_back(diag.format(d));
            log.warn(diag.format(d));
        }
    r.designName = config.design.name.empty() ? r.topName : config.design.name;
    r.config.design.top = r.topName;
    r.config.design.name = r.designName;
    r.lowered = lowered;
    r.loweredStats = analyzeNetwork(r.lowered);
    log.info("Boolean network: " + std::to_string(r.loweredStats.inputs) + " input bits, " +
             std::to_string(r.loweredStats.outputs) + " output bits, " +
             std::to_string(r.loweredStats.gates) + " gates, depth " + std::to_string(r.loweredStats.depth));

    r.library = std::make_shared<const Library>(Library::load(config.technology.library));
    CostFn cost = makeMappedCostFn(r.library, config.synthesis.objective);
    MapOptions mo;
    mo.objective = config.synthesis.objective;

    {
        ScopedStage st(r.times, "map_baseline");
        MapResult base = mapNetwork(r.lowered, r.library, mo);
        r.baselineNetlist = std::move(base.netlist);
    }
    {
        ScopedStage st(r.times, "optimize");
        OptimizationOptions oo = config.optimization;
        oo.maxIterations = config.synthesis.maxIterations;
        r.optimized = synthesize(r.lowered, config.synthesis.strategy, oo, cost, config.synthesis.objective,
                                 r.synth, &log);
    }
    {
        ScopedStage st(r.times, "map");
        MapResult m = mapNetwork(r.optimized, r.library, mo);
        r.netlist = std::move(m.netlist);
        r.mapStats = m.stats;
    }
    {
        ScopedStage st(r.times, "analyze");
        r.optimizedStats = analyzeNetwork(r.optimized);
        r.baselineAnalysis = analyze(r.baselineNetlist);
        r.analysis = analyze(r.netlist);
        r.netlistVerilog = writeVerilog(r.netlist);
        r.cellModels = r.library->simulationModels();
    }
    log.info("mapped: " + std::to_string(r.analysis.cellCount) + " cells, area " +
             fixed(r.analysis.totalArea) + " (est.), critical delay " + fixed(r.analysis.criticalDelay) +
             " (est.); baseline " + std::to_string(r.baselineAnalysis.cellCount) + " cells, area " +
             fixed(r.baselineAnalysis.totalArea));

    VerificationSummary& v = r.verification;
    v.enabled = config.verification.enabled;
    if (v.enabled) {
        ScopedStage st(r.times, "verify");
        log.info("verifying", "verification");
        Network implNet = r.netlist.toNetwork();
        compare(v, *r.design, r.topName, r.lowered, implNet, config.verification, log);
        // re-read the structural Verilog that is written to disk
        try {
            Diagnostics d2;
            ast::Design nd;
            frontend::parseSource(r.cellModels, "<cell models>", d2, nd);
            frontend::parseSource(r.netlistVerilog, "<netlist>", d2, nd);
            Network reparsed = frontend::elaborate(nd, r.topName, d2).network;
            v.reparse = checkEquivalenceBdd(r.lowered, reparsed, BddLimits{500000, 20.0});
            if (v.reparse.status == EquivStatus::Inconclusive)
                v.reparse = simulateEquivalence(r.lowered, reparsed, simOptions(config.verification));
            logResult(log, "written netlist.v (re-parsed) vs lowered network", v.reparse);
        } catch (const std::exception& e) {
            v.reparse.status = EquivStatus::NotEquivalent;
            v.reparse.method = "reparse";
            v.reparse.detail =
                std::string("the generated structural Verilog could not be re-parsed: ") + e.what();
            log.error(v.reparse.detail, "verification");
        }
        decideOverall(v);
        log.info(std::string("overall verification status: ") + toString(v.overall), "verification");
    } else {
        log.warn("verification disabled by configuration", "verification");
    }
    return r;
}

VerificationSummary verifyFiles(const VerifyRequest& req, Logger& log) {
    VerificationSummary v;
    v.enabled = true;
    Diagnostics diag;
    ast::Design rtl, impl;
    std::string top = req.top;
    Network lowered, implNet;
    auto library = std::make_shared<const Library>(Library::load(req.library));
    try {
        for (const auto& s : req.rtlSources) frontend::parseFile(s, diag, rtl);
        if (top.empty()) top = frontend::findTopModule(rtl, diag);
        lowered = frontend::elaborate(rtl, top, diag).network;
        frontend::parseFile(req.netlistPath, diag, impl);
        Diagnostics d2;
        ast::Design models;
        frontend::parseSource(library->simulationModels(), "<cell models>", d2, models);
        for (auto& m : models.modules)
            if (!impl.find(m.name)) impl.modules.push_back(std::move(m));
        implNet = frontend::elaborate(impl, top, diag).network;
    } catch (const FrontendError&) {
        throw FrontendError(std::string(trim(diag.formatAll())));
    }
    Config::Verification cfg;
    cfg.mode = req.sim.mode;
    cfg.exhaustiveLimit = req.sim.exhaustiveLimit;
    cfg.randomVectors = req.sim.randomVectors;
    cfg.seed = req.sim.seed;
    cfg.sat = req.sat;
    compare(v, rtl, top, lowered, implNet, cfg, log);
    decideOverall(v);
    return v;
}

}  // namespace coreflow
