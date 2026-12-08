#include "coreflow/reporting/reports.hpp"

#include <algorithm>
#include <sstream>

#include "coreflow/utils/text.hpp"

namespace coreflow {
namespace {

std::string rule(char c, size_t n) {
    return std::string(n, c);
}

std::string heading(const std::string& title) {
    return title + "\n" + rule('=', title.size()) + "\n";
}
std::string subheading(const std::string& title) {
    return "\n" + title + "\n" + rule('-', title.size()) + "\n";
}

struct Row {
    std::string label;
    std::string before, after, delta;
};

std::string compareTable(const std::vector<Row>& rows) {
    size_t w0 = 6, w1 = 6, w2 = 5, w3 = 11;
    for (const auto& r : rows) {
        w0 = std::max(w0, r.label.size());
        w1 = std::max(w1, r.before.size());
        w2 = std::max(w2, r.after.size());
        w3 = std::max(w3, r.delta.size());
    }
    std::string s = "  " + padRight("Metric", w0) + "  " + padLeft("Before", w1) + "  " +
                    padLeft("After", w2) + "  " + padLeft("Improvement", w3) + "\n";
    s += "  " + rule('-', w0 + w1 + w2 + w3 + 6) + "\n";
    for (const auto& r : rows)
        s += "  " + padRight(r.label, w0) + "  " + padLeft(r.before, w1) + "  " + padLeft(r.after, w2) +
             "  " + padLeft(r.delta, w3) + "\n";
    return s;
}

std::string pct(double before, double after) {
    if (before == 0) return "n/a";
    return fixed(improvementPct(before, after), 1) + " %";
}

std::vector<Row> comparisonRows(const SynthesisResult& r) {
    const auto& b = r.baselineAnalysis;
    const auto& a = r.analysis;
    return {
        {"Mapped cells", std::to_string(b.cellCount), std::to_string(a.cellCount),
         pct(static_cast<double>(b.cellCount), static_cast<double>(a.cellCount))},
        {"Estimated area", fixed(b.totalArea), fixed(a.totalArea), pct(b.totalArea, a.totalArea)},
        {"Logic depth (cells)", std::to_string(b.maxDepth), std::to_string(a.maxDepth),
         pct(b.maxDepth, a.maxDepth)},
        {"Est. critical delay", fixed(b.criticalDelay), fixed(a.criticalDelay),
         pct(b.criticalDelay, a.criticalDelay)},
        {"Avg fan-out", fixed(b.avgFanout), fixed(a.avgFanout), ""},
        {"Max fan-out", std::to_string(b.maxFanout), std::to_string(a.maxFanout), ""},
    };
}

std::string byTypeLine(const std::map<std::string, size_t>& m) {
    std::string s;
    for (const auto& [k, v] : m) s += (s.empty() ? "" : ", ") + k + "=" + std::to_string(v);
    return s.empty() ? "(none)" : s;
}

double stageSeconds(const SynthesisResult& r, const std::string& name) {
    for (const auto& [n, t] : r.times.stages())
        if (n == name) return t;
    return 0;
}

}  // namespace

std::string summaryReport(const SynthesisResult& r) {
    std::ostringstream o;
    o << heading("CoreFlow synthesis summary");
    o << "Design           : " << r.designName << " (top module: " << r.topName << ")\n";
    o << "Sources          : ";
    for (size_t i = 0; i < r.config.design.sources.size(); ++i)
        o << (i ? ", " : "") << r.config.design.sources[i];
    o << " (" << r.sourceLines << " lines)\n";
    o << "Strategy         : " << toString(r.config.synthesis.strategy) << "\n";
    o << "Objective        : " << toString(r.config.synthesis.objective) << "\n";
    o << "Cell library     : " << r.library->name << " (" << r.library->cells.size() << " cells)\n";
    o << "Total runtime    : " << fixed(r.times.total(), 4) << " s\n";
    o << "\nNOTE: " << kEstimateDisclaimer << "\n";
    o << subheading("RTL statistics (Boolean network after lowering, before optimisation)");
    o << "  Input bits       : " << r.loweredStats.inputs
      << "\n  Output bits      : " << r.loweredStats.outputs << "\n";
    o << "  Boolean gates    : " << r.loweredStats.gates << "  (" << byTypeLine(r.loweredStats.byType)
      << ")\n";
    o << "  Logic depth      : " << r.loweredStats.depth << "\n";
    o << subheading("Optimised Boolean network");
    o << "  Boolean gates    : " << r.optimizedStats.gates << "  (" << byTypeLine(r.optimizedStats.byType)
      << ")\n";
    o << "  Logic depth      : " << r.optimizedStats.depth << "\n";
    o << subheading("Mapped result: before vs. after (same library and objective for both)");
    o << compareTable(comparisonRows(r));
    o << "\nGate utilisation (after): " << byTypeLine(r.analysis.cellsByType) << "\n";
    o << subheading("Verification");
    o << "  Overall status   : " << toString(r.verification.overall) << "\n";
    if (r.verification.enabled) {
        o << "  RTL interpreter vs netlist : " << toString(r.verification.rtlSimulation.status) << " ["
          << r.verification.rtlSimulation.method << "]\n";
        o << "  BDD proof (network vs netlist) : " << toString(r.verification.formal.status) << "\n";
        o << "  Written netlist.v re-parsed    : " << toString(r.verification.reparse.status) << "\n";
    }
    o << subheading("Runtime per stage");
    for (const auto& [n, t] : r.times.stages()) o << "  " << padRight(n, 14) << fixed(t, 4) << " s\n";
    o << subheading("Warnings and notes");
    bool any = false;
    for (const auto& d : r.diagnostics) {
        o << "  " << d << "\n";
        any = true;
    }
    if (!r.synth.fallback.empty()) {
        o << "  " << r.synth.fallback << "\n";
        any = true;
    }
    if (!r.verification.note.empty()) {
        o << "  " << r.verification.note << "\n";
        any = true;
    }
    if (r.mapStats.decomposed) {
        o << "  The library lacks some gate types; the network was decomposed into the available cells "
             "before mapping.\n";
        any = true;
    }
    if (!any) o << "  none\n";
    return o.str();
}

std::string optimizationReport(const SynthesisResult& r) {
    std::ostringstream o;
    const SynthesisStats& s = r.synth;
    o << heading("Optimisation report");
    o << "Strategy : " << toString(s.strategy) << "\nObjective: " << toString(s.objective) << "\n";
    o << "Initial  : area " << fixed(s.initial.area) << ", delay " << fixed(s.initial.delay) << ", cells "
      << s.initial.gates << ", depth " << s.initial.depth << "\n";
    o << "Final    : area " << fixed(s.final.area) << ", delay " << fixed(s.final.delay) << ", cells "
      << s.final.gates << ", depth " << s.final.depth << "\n";
    o << "Boolean gates: " << s.gatesInitial << " -> " << s.gatesFinal
      << "   Pass-manager iterations: " << s.iterations << "\n";
    if (!s.fallback.empty()) o << "Fallback : " << s.fallback << "\n";
    o << "\nMapped cost = technology mapping with the selected library; a candidate is accepted only if it "
         "strictly improves the objective.\n";
    if (!s.passRecords.empty()) {
        o << subheading("Pass log");
        o << "  " << padRight("iter", 5) << padRight("pass", 22) << padLeft("area before", 12)
          << padLeft("area after", 12) << padLeft("gates", 12) << "  result\n";
        for (const auto& p : s.passRecords)
            o << "  " << padRight(std::to_string(p.iteration), 5) << padRight(p.pass, 22)
              << padLeft(fixed(p.before.area), 12) << padLeft(fixed(p.after.area), 12)
              << padLeft(std::to_string(p.nodesBefore) + "->" + std::to_string(p.nodesAfter), 12) << "  "
              << (p.accepted ? "accepted" : "rejected") << "\n";
    }
    if (s.bdd.executed) {
        o << subheading("ROBDD");
        o << "  Whole-network BDD tried   : " << (s.bdd.tries.empty() ? "no (cone-level only)" : "yes")
          << "\n";
        for (const auto& t : s.bdd.tries)
            o << "    order " << padRight(t.ordering, 11)
              << (t.ok ? std::to_string(t.nodes) + " shared nodes" : "aborted: " + t.note) << "\n";
        if (!s.bdd.ordering.empty())
            o << "  Chosen ordering           : " << s.bdd.ordering << " (" << s.bdd.sharedNodes
              << " shared nodes, " << s.bdd.managerNodes << " allocated)\n";
        o << "  Size/time limit hit       : " << (s.bdd.limitHit ? "yes" : "no") << "\n";
        o << "  Computed-cache hits       : " << s.bdd.cacheHits << " / " << s.bdd.cacheLookups
          << " lookups\n";
        if (!s.bdd.tries.empty())
            o << "  Network candidate accepted: " << (s.bdd.accepted ? "yes" : "no") << "\n";
        o << "  Cone resynthesis          : " << s.bdd.conesReplaced << " of " << s.bdd.conesTried
          << " cones replaced\n";
    }
    if (s.aig.executed) {
        o << subheading("AIG");
        o << "  AND nodes : " << s.aig.andsBefore << " -> " << s.aig.andsAfter
          << "\n  Depth     : " << s.aig.depthBefore << " -> " << s.aig.depthAfter << "\n";
        o << "  Result accepted: " << (s.aig.accepted ? "yes" : "no") << "\n";
    }
    if (s.qm.executed) {
        o << subheading("Quine-McCluskey");
        o << "  Cones tried: " << s.qm.conesTried << ", replaced: " << s.qm.conesReplaced
          << ", skipped (too many inputs): " << s.qm.conesSkippedTooLarge << "\n";
        o << "  Prime implicants generated: " << s.qm.primes << ", essential: " << s.qm.essentials << "\n";
    }
    o << subheading("Decision log");
    for (const auto& e : s.events) o << "  - " << e << "\n";
    o << subheading("Technology mapping");
    o << "  Mapping mode chosen : " << r.mapStats.chosenMode << " (direct: area "
      << fixed(r.mapStats.directCost.area) << ", cut-based: area " << fixed(r.mapStats.cutCost.area) << ")\n";
    o << "  Decomposed for library: " << (r.mapStats.decomposed ? "yes" : "no") << "\n";
    return o.str();
}

std::string areaReport(const SynthesisResult& r) {
    std::ostringstream o;
    o << heading("Area report (ESTIMATED)");
    o << kEstimateDisclaimer << "\n\n";
    o << "Library: " << r.library->name << "\n\n";
    o << "  " << padRight("Cell", 10) << padLeft("Count", 8) << padLeft("Unit area", 12)
      << padLeft("Total", 10) << padLeft("Share", 9) << "\n";
    o << "  " << rule('-', 49) << "\n";
    for (const auto& [name, count] : r.analysis.cellsByType) {
        double total = r.analysis.areaByType.at(name);
        o << "  " << padRight(name, 10) << padLeft(std::to_string(count), 8)
          << padLeft(fixed(total / static_cast<double>(count)), 12) << padLeft(fixed(total), 10)
          << padLeft(fixed(r.analysis.totalArea > 0 ? total / r.analysis.totalArea * 100 : 0, 1) + " %", 9)
          << "\n";
    }
    o << "  " << rule('-', 49) << "\n  " << padRight("Total", 10)
      << padLeft(std::to_string(r.analysis.cellCount), 8) << padLeft("", 12)
      << padLeft(fixed(r.analysis.totalArea), 10) << "\n";
    o << "\nBefore optimisation (same mapping): " << r.baselineAnalysis.cellCount << " cells, area "
      << fixed(r.baselineAnalysis.totalArea) << "  ->  after: " << fixed(r.analysis.totalArea) << " ("
      << pct(r.baselineAnalysis.totalArea, r.analysis.totalArea) << " improvement)\n";
    o << "Average fan-out " << fixed(r.analysis.avgFanout) << ", maximum fan-out " << r.analysis.maxFanout
      << "\n";
    return o.str();
}

std::string timingReport(const SynthesisResult& r) {
    std::ostringstream o;
    o << heading("Timing report (ESTIMATED)");
    o << kEstimateDisclaimer
      << "\nArrival times are the sum of nominal cell delays along the slowest path (no wire delay, no "
         "fan-out dependence). This is NOT sign-off timing.\n\n";
    o << "Maximum logic depth     : " << r.analysis.maxDepth << " cells\n";
    o << "Critical path endpoint  : " << r.analysis.criticalOutput << "\n";
    o << "Estimated critical delay: " << fixed(r.analysis.criticalDelay)
      << " (before optimisation: " << fixed(r.baselineAnalysis.criticalDelay) << ")\n\n";
    o << "  " << padRight("Instance", 22) << padRight("Cell", 8) << padRight("Net", 14) << padLeft("Delay", 8)
      << padLeft("Arrival", 9) << "\n";
    o << "  " << rule('-', 61) << "\n";
    for (const auto& s : r.analysis.criticalPath)
        o << "  " << padRight(s.instance, 22) << padRight(s.cellType.empty() ? "(input)" : s.cellType, 8)
          << padRight(s.net, 14) << padLeft(s.cellType.empty() ? "" : fixed(s.delay), 8)
          << padLeft(fixed(s.arrival), 9) << "\n";
    return o.str();
}

std::string verificationReport(const SynthesisResult& r) {
    std::ostringstream o;
    const auto& v = r.verification;
    o << heading("Functional verification report");
    if (!v.enabled) {
        o << "Verification was disabled (status NOT_RUN).\n";
        return o.str();
    }
    o << "Overall status: " << toString(v.overall) << "\n\n";
    o << "Status meanings: PROVEN_EQUIVALENT = formal proof or exhaustive enumeration; SIMULATION_PASSED = "
         "randomised simulation only (evidence, not a proof);\n"
         "NOT_EQUIVALENT = a counterexample exists; INCONCLUSIVE = limits were reached; NOT_RUN = "
         "disabled.\n";
    if (!v.note.empty()) o << "\nNote: " << v.note << "\n";
    auto section = [&](const char* title, const EquivResult& e) {
        o << subheading(title);
        o << "  Status : " << toString(e.status) << "\n  Method : " << e.method << "\n  Detail : " << e.detail
          << "\n  Vectors: " << e.vectors << (e.exhaustive ? " (exhaustive)" : "")
          << "\n  Time   : " << fixed(e.seconds, 4) << " s\n";
        if (e.cex.valid) o << "  COUNTEREXAMPLE: " << e.cex.describe() << "\n";
    };
    section("Independent RTL interpreter vs. mapped netlist (simulation)", v.rtlSimulation);
    if (r.config.verification.formal) section("Lowered Boolean network vs. mapped netlist (BDD)", v.formal);
    if (r.config.verification.sat) section("Lowered Boolean network vs. mapped netlist (SAT)", v.sat);
    section("Generated structural Verilog (re-parsed) vs. lowered Boolean network", v.reparse);
    return o.str();
}

Json statisticsJson(const SynthesisResult& r) {
    Json j = Json::object();
    j["tool"] = "CoreFlow";
    j["version"] = COREFLOW_VERSION_STRING;
    j["disclaimer"] = kEstimateDisclaimer;
    Json d = Json::object();
    d["name"] = r.designName;
    d["top"] = r.topName;
    d["source_lines"] = r.sourceLines;
    j["design"] = std::move(d);
    j["config"] = r.config.toJson();
    j["rtl_network"] = toJson(r.loweredStats);
    j["optimized_network"] = toJson(r.optimizedStats);
    j["baseline"] = toJson(r.baselineAnalysis);
    j["result"] = toJson(r.analysis);
    Json imp = Json::object();
    imp["cells_percent"] = improvementPct(static_cast<double>(r.baselineAnalysis.cellCount),
                                          static_cast<double>(r.analysis.cellCount));
    imp["area_percent"] = improvementPct(r.baselineAnalysis.totalArea, r.analysis.totalArea);
    imp["depth_percent"] = improvementPct(r.baselineAnalysis.maxDepth, r.analysis.maxDepth);
    imp["delay_percent"] = improvementPct(r.baselineAnalysis.criticalDelay, r.analysis.criticalDelay);
    j["improvement"] = std::move(imp);
    j["synthesis"] = toJson(r.synth);
    Json m = Json::object();
    m["mode"] = r.mapStats.chosenMode;
    m["decomposed_for_library"] = r.mapStats.decomposed;
    m["direct_cost"] = toJson(r.mapStats.directCost);
    m["cut_cost"] = toJson(r.mapStats.cutCost);
    j["mapping"] = std::move(m);
    Json v = Json::object();
    v["enabled"] = r.verification.enabled;
    v["overall"] = toString(r.verification.overall);
    v["note"] = r.verification.note;
    v["rtl_simulation"] = r.verification.rtlSimulation.toJson();
    v["bdd"] = r.verification.formal.toJson();
    v["sat"] = r.verification.sat.toJson();
    v["reparsed_netlist"] = r.verification.reparse.toJson();
    j["verification"] = std::move(v);
    Json t = Json::object();
    for (const auto& [n, s] : r.times.stages()) t[n] = s;
    t["total"] = r.times.total();
    j["runtime_seconds"] = std::move(t);
    Json w = Json::array();
    for (const auto& x : r.diagnostics) w.push(x);
    j["warnings"] = std::move(w);
    return j;
}

std::string statisticsCsv(const SynthesisResult& r) {
    std::ostringstream o;
    o << "metric,before,after,improvement_percent\n";
    const auto& b = r.baselineAnalysis;
    const auto& a = r.analysis;
    auto line = [&](const std::string& name, double before, double after) {
        o << name << "," << fixed(before, 4) << "," << fixed(after, 4) << ","
          << fixed(improvementPct(before, after), 2) << "\n";
    };
    line("cells", static_cast<double>(b.cellCount), static_cast<double>(a.cellCount));
    line("estimated_area", b.totalArea, a.totalArea);
    line("logic_depth", b.maxDepth, a.maxDepth);
    line("estimated_critical_delay", b.criticalDelay, a.criticalDelay);
    o << "average_fanout," << fixed(b.avgFanout, 4) << "," << fixed(a.avgFanout, 4) << ",\n";
    o << "max_fanout," << b.maxFanout << "," << a.maxFanout << ",\n";
    for (const auto& [name, count] : a.cellsByType) o << "cell_" << name << ",," << count << ",\n";
    for (const auto& [n, s] : r.times.stages()) o << "runtime_" << n << "_seconds,," << fixed(s, 6) << ",\n";
    o << "verification_status,," << toString(r.verification.overall) << ",\n";
    return o.str();
}

std::string htmlReport(const SynthesisResult& r, const std::string& inlineSvg) {
    std::ostringstream o;
    auto table = [&](const std::vector<std::string>& head,
                     const std::vector<std::vector<std::string>>& rows) {
        o << "<table><tr>";
        for (const auto& h : head) o << "<th>" << htmlEscape(h) << "</th>";
        o << "</tr>";
        for (const auto& row : rows) {
            o << "<tr>";
            for (const auto& c : row) o << "<td>" << htmlEscape(c) << "</td>";
            o << "</tr>";
        }
        o << "</table>\n";
    };
    o << "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>CoreFlow report - "
      << htmlEscape(r.designName)
      << "</title><style>"
         "body{font-family:system-ui,sans-serif;margin:2rem "
         "auto;max-width:960px;color:#1f2937;line-height:1.45}h1{border-bottom:2px solid "
         "#2563eb;padding-bottom:.3rem}"
         "h2{margin-top:2rem;color:#1d4ed8}table{border-collapse:collapse;margin:.6rem 0}th,td{border:1px "
         "solid #d1d5db;padding:.3rem .7rem;text-align:left}"
         "th{background:#eff6ff}.note{background:#fffbeb;border-left:4px solid #f59e0b;padding:.5rem "
         ".8rem}.ok{color:#047857;font-weight:600}.bad{color:#b91c1c;font-weight:600}"
         "pre{background:#f3f4f6;padding:.6rem;overflow:auto}svg{max-width:100%;height:auto}</style></"
         "head><body>\n";
    o << "<h1>CoreFlow synthesis report: " << htmlEscape(r.designName) << "</h1>\n";
    o << "<p class=\"note\">" << htmlEscape(kEstimateDisclaimer) << "</p>\n";
    o << "<h2>Summary</h2>\n";
    table({"Item", "Value"}, {{"Top module", r.topName},
                              {"Strategy", toString(r.config.synthesis.strategy)},
                              {"Objective", toString(r.config.synthesis.objective)},
                              {"Library", r.library->name},
                              {"Total runtime", fixed(r.times.total(), 4) + " s"}});
    o << "<h2>Before vs. after (identical mapping conditions)</h2>\n";
    std::vector<std::vector<std::string>> rows;
    for (const auto& row : comparisonRows(r)) rows.push_back({row.label, row.before, row.after, row.delta});
    table({"Metric", "Before", "After", "Improvement"}, rows);
    o << "<h2>Gate utilisation</h2>\n";
    rows.clear();
    for (const auto& [n, c] : r.analysis.cellsByType)
        rows.push_back({n, std::to_string(c), fixed(r.analysis.areaByType.at(n))});
    table({"Cell", "Count", "Area (est.)"}, rows);
    o << "<h2>Critical path (estimated)</h2>\n";
    rows.clear();
    for (const auto& s : r.analysis.criticalPath)
        rows.push_back({s.instance, s.cellType, s.net, fixed(s.arrival)});
    table({"Instance", "Cell", "Net", "Arrival"}, rows);
    o << "<h2>Optimisation</h2>\n";
    rows.clear();
    for (const auto& p : r.synth.passRecords)
        rows.push_back({std::to_string(p.iteration), p.pass, fixed(p.before.area), fixed(p.after.area),
                        p.accepted ? "accepted" : "rejected"});
    if (!rows.empty()) table({"Iter", "Pass", "Area before", "Area after", "Result"}, rows);
    o << "<pre>";
    for (const auto& e : r.synth.events) o << htmlEscape(e) << "\n";
    o << "</pre>\n";
    o << "<h2>Verification</h2>\n";
    const auto& v = r.verification;
    bool good = v.overall == EquivStatus::ProvenEquivalent || v.overall == EquivStatus::SimulationPassed;
    o << "<p>Overall: <span class=\"" << (good ? "ok" : "bad") << "\">" << toString(v.overall)
      << "</span></p>\n";
    if (v.enabled) {
        table({"Check", "Status", "Method", "Detail"},
              {{"RTL interpreter vs netlist", toString(v.rtlSimulation.status), v.rtlSimulation.method,
                v.rtlSimulation.detail},
               {"BDD: network vs netlist", toString(v.formal.status), v.formal.method, v.formal.detail},
               {"Re-parsed netlist.v", toString(v.reparse.status), v.reparse.method, v.reparse.detail}});
    }
    if (!v.note.empty()) o << "<p class=\"note\">" << htmlEscape(v.note) << "</p>\n";
    o << "<h2>Runtime per stage</h2>\n";
    rows.clear();
    for (const auto& [n, s] : r.times.stages()) rows.push_back({n, fixed(s, 4) + " s"});
    table({"Stage", "Time"}, rows);
    if (!r.diagnostics.empty()) {
        o << "<h2>Warnings</h2><pre>";
        for (const auto& d : r.diagnostics) o << htmlEscape(d) << "\n";
        o << "</pre>\n";
    }
    if (!inlineSvg.empty()) o << "<h2>Optimised netlist graph</h2>\n" << inlineSvg << "\n";
    o << "</body></html>\n";
    (void)stageSeconds;
    return o.str();
}

}  // namespace coreflow
