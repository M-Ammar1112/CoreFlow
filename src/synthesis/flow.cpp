#include "coreflow/synthesis/flow.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "coreflow/frontend/elaborator.hpp"
#include "coreflow/frontend/parser.hpp"
#include "coreflow/io/exchange.hpp"
#include "coreflow/reporting/netlist_writer.hpp"
#include "coreflow/synthesis/cost.hpp"
#include "coreflow/utils/text.hpp"
#include "coreflow/verification/seq_model.hpp"

namespace coreflow {
namespace {

SimOptions simOptions(const Config::Verification& v) {
    SimOptions s;
    s.mode = v.mode;
    s.exhaustiveLimit = v.exhaustiveLimit;
    s.randomVectors = v.randomVectors;
    s.seed = v.seed;
    s.rtlTimeBudgetSeconds = v.rtlTimeBudgetSeconds;
    return s;
}

void logResult(Logger& log, const std::string& what, const EquivResult& r) {
    log.info(what + ": " + toString(r.status) + " [" + r.method + "] " + r.detail, "verification");
    if (r.cex.valid) log.error("counterexample: " + r.cex.describe(), "verification");
}

/// Compares an implementation network against the RTL (interpreter) and the lowered Boolean network (formal).
void compare(VerificationSummary& v, const ast::Design& design, const std::string& top,
             const Network& lowered, const Network& impl, const Config::Verification& cfg, Logger& log,
             bool fromNetworkFile) {
    SimOptions so = simOptions(cfg);
    if (impl.isSequential())
        v.note =
            "Sequential design: registers are matched one-to-one by name (CoreFlow does no retiming or state "
            "re-encoding), so equal output and next-state functions imply equal sequential behaviour from "
            "any "
            "common initial state. Clocks are assumed to tick together and asynchronous resets are modelled "
            "level-sensitive, as in the synthesised cells.";
    if (fromNetworkFile) {  // BLIF/AIGER input: there is no RTL to interpret
        v.rtlSimulation = simulateEquivalence(lowered, impl, so);
        v.rtlSimulation.detail +=
            " (input is a BLIF/AIGER network: compared against the network read from the file, not against "
            "RTL)";
        v.note += std::string(v.note.empty() ? "" : " ") +
                  "The input was a BLIF/AIGER network, so the independent RTL interpreter was not used.";
        logResult(log, "input network vs netlist (simulation)", v.rtlSimulation);
    } else
        try {
            RtlEvaluator rtl(design, top);
            v.rtlSimulation = impl.isSequential() ? simulateSeqAgainstRtl(rtl, impl, so)
                                                  : simulateAgainstRtl(rtl, impl, so);
            logResult(log, "RTL interpreter vs netlist", v.rtlSimulation);
        } catch (const CoreFlowError& e) {
            v.rtlSimulation = simulateEquivalence(lowered, impl, so);
            v.rtlSimulation.detail += std::string(" (RTL interpreter unavailable: ") + e.what() +
                                      "; compared against the lowered Boolean network instead)";
            v.note +=
                std::string(v.note.empty() ? "" : " ") +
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

/// "stage 3/6: name" style progress line with the elapsed time of the previous stage.
std::string secs(double s) {
    std::ostringstream o;
    o.precision(s < 1.0 ? 3 : 2);
    o << std::fixed << s << " s";
    return o.str();
}

SynthesisResult runSynthesis(const Config& config, Logger& log) {
    Stopwatch total;
    SynthesisResult r;
    r.config = config;
    r.design = std::make_shared<ast::Design>();
    Diagnostics diag;
    Network lowered;
    r.fromNetworkFile =
        !config.design.sources.empty() && netFormatOfPath(config.design.sources[0]) != NetFormat::Verilog;
    if (r.fromNetworkFile && config.design.sources.size() != 1)
        throw CoreFlowError("a BLIF/AIGER input must be the only source file");
    if (r.fromNetworkFile) {
        ScopedStage st(r.times, "parse");
        const std::string& src = config.design.sources[0];
        log.info("reading network " + src);
        std::vector<std::string> warns;
        lowered = readNetworkFile(src, &warns);
        {
            const std::string text = readFile(src);
            r.sourceLines = static_cast<size_t>(std::count(text.begin(), text.end(), '\n')) + 1;
        }
        r.topName = lowered.moduleName();
        for (const std::string& w : warns) {
            r.diagnostics.push_back(w);
            log.warn(w);
        }
    }
    try {
        if (!r.fromNetworkFile) {
            ScopedStage st(r.times, "parse");
            if (config.design.sources.empty()) throw CoreFlowError("no Verilog sources given");
            frontend::ParseOptions popts;
            popts.defines = config.design.defines;
            popts.includeDirs = config.design.includeDirs;
            popts.ignoreInitial = config.design.ignoreInitial;
            popts.xAsZero = config.design.xAsZero;
            for (const auto& src : config.design.sources) {
                log.info("parsing " + src);
                {
                    std::string text = readFile(src);
                    r.sourceLines += static_cast<size_t>(std::count(text.begin(), text.end(), '\n')) + 1;
                }
                frontend::parseFile(src, diag, *r.design, popts);
            }
            log.info("parsed " + std::to_string(r.sourceLines) +
                     " source lines: " + std::to_string(r.design->modules.size()) + " module(s), " +
                     std::to_string(r.design->packages.size()) + " package(s)");
        }
        if (!r.fromNetworkFile) {
            ScopedStage st(r.times, "elaborate");
            r.topName =
                config.design.top.empty() ? frontend::findTopModule(*r.design, diag) : config.design.top;
            log.info("elaborating top module '" + r.topName +
                     "' (specialising parameters/generate blocks, inlining functions, unrolling loops, "
                     "lowering to a bit-level Boolean network)");
            frontend::ElabOptions eo;
            eo.allowLatches = config.synthesis.allowLatches;
            frontend::ElabResult er = frontend::elaborate(*r.design, r.topName, diag, eo);
            lowered = std::move(er.network);
            if (er.removedRegisters)
                log.info("removed " + std::to_string(er.removedRegisters) +
                         " state bit(s) that cannot influence any output");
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
    if (r.lowered.isSequential())
        log.info("sequential design: " + std::to_string(r.lowered.registers().size()) +
                 " state bit(s) (flip-flops/latches)");
    if (r.loweredStats.gates > 5000)
        log.info("large design (" + std::to_string(r.loweredStats.gates) +
                 " gates): optimisation, mapping and verification may take a while; progress is reported "
                 "below (use -q to silence)");

    r.library =
        std::make_shared<const Library>(Library::load(config.technology.library, config.technology.dontUse));
    for (const std::string& n : r.library->notes) log.info("library: " + n);
    CostFn cost = makeMappedCostFn(r.library, config.synthesis.objective);
    MapOptions mo;
    mo.objective = config.synthesis.objective;

    {
        ScopedStage st(r.times, "map_baseline");
        log.info("mapping the unoptimised network onto library '" + r.library->name + "' (baseline)");
        MapResult base = mapNetwork(r.lowered, r.library, mo);
        r.baselineNetlist = std::move(base.netlist);
    }
    {
        ScopedStage st(r.times, "optimize");
        log.info("optimising with strategy '" + std::string(toString(config.synthesis.strategy)) + "'");
        OptimizationOptions oo = config.optimization;
        oo.maxIterations = config.synthesis.maxIterations;
        r.optimized = synthesize(r.lowered, config.synthesis.strategy, oo, cost, config.synthesis.objective,
                                 r.synth, &log);
    }
    {
        ScopedStage st(r.times, "map");
        log.info("technology mapping the optimised network");
        MapResult m = mapNetwork(r.optimized, r.library, mo);
        r.netlist = std::move(m.netlist);
        r.mapStats = m.stats;
    }
    {
        ScopedStage st(r.times, "analyze");
        log.info("analysing area/timing and writing the structural netlist");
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
        log.info("verifying (after " + secs(total.seconds()) + " of synthesis)", "verification");
        Network implNet = r.netlist.toNetwork();
        compare(v, *r.design, r.topName, r.lowered, implNet, config.verification, log, r.fromNetworkFile);
        // re-read the structural Verilog that is written to disk
        try {
            Diagnostics d2;
            ast::Design nd;
            frontend::parseSource(r.cellModels, "<cell models>", d2, nd);
            frontend::parseSource(r.netlistVerilog, "<netlist>", d2, nd);
            if (r.lowered.isSequential()) {  // register names differ after re-parsing: compare behaviour over
                                             // cycles
                frontend::elaborate(nd, r.topName, d2);  // must elaborate cleanly
                if (r.fromNetworkFile) {
                    v.reparse.status = EquivStatus::Inconclusive;
                    v.reparse.method = "reparse";
                    v.reparse.detail =
                        "netlist.v was re-parsed and elaborated cleanly; the cycle co-simulation needs RTL, "
                        "which a BLIF/AIGER input does not have";
                } else
                    try {
                        RtlEvaluator a(*r.design, r.topName), b(nd, r.topName);
                        v.reparse = cosimulateRtl(a, b, simOptions(config.verification));
                    } catch (
                        const CoreFlowError& e) {  // interpreter limits (e.g. signals wider than 64 bits)
                        v.reparse.status = EquivStatus::Inconclusive;
                        v.reparse.method = "reparse";
                        v.reparse.detail =
                            std::string(
                                "netlist.v was re-parsed and elaborated cleanly, but the cycle "
                                "co-simulation against the RTL was not possible: ") +
                            e.what();
                    }
            } else {
                Network reparsed = frontend::elaborate(nd, r.topName, d2).network;
                v.reparse = checkEquivalenceBdd(r.lowered, reparsed, BddLimits{500000, 20.0});
                if (v.reparse.status == EquivStatus::Inconclusive)
                    v.reparse = simulateEquivalence(r.lowered, reparsed, simOptions(config.verification));
            }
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
    auto library = std::make_shared<const Library>(Library::load(req.library, req.dontUse));
    try {
        frontend::ParseOptions popts;
        popts.defines = req.defines;
        popts.includeDirs = req.includeDirs;
        popts.ignoreInitial = req.ignoreInitial;
        popts.xAsZero = req.xAsZero;
        for (const auto& s : req.rtlSources) frontend::parseFile(s, diag, rtl, popts);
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
    if (lowered.isSequential() || implNet.isSequential()) {
        // the netlist's registers live inside cell instances (other names): compare behaviour over cycles
        v.note =
            "Sequential design: the netlist was compared with the RTL by random multi-cycle co-simulation "
            "from the "
            "all-zero state (state elements are not matched by name here), which is evidence, not a proof.";
        try {
            RtlEvaluator a(rtl, top), b(impl, top);
            v.rtlSimulation = cosimulateRtl(a, b, simOptions(cfg));
        } catch (const CoreFlowError& e) {
            v.rtlSimulation.status = EquivStatus::Inconclusive;
            v.rtlSimulation.detail = std::string("RTL interpreter unavailable: ") + e.what();
        }
        logResult(log, "RTL vs netlist (cycle co-simulation)", v.rtlSimulation);
    } else {
        compare(v, rtl, top, lowered, implNet, cfg, log, false);
    }
    decideOverall(v);
    return v;
}

}  // namespace coreflow
