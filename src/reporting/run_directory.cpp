#include "coreflow/reporting/run_directory.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "coreflow/io/exchange.hpp"
#include "coreflow/reporting/netlist_writer.hpp"
#include "coreflow/reporting/reports.hpp"
#include "coreflow/utils/yaml.hpp"

namespace fs = std::filesystem;

namespace coreflow {

namespace {
#ifdef _WIN32
constexpr const char* kNull = "NUL";
#else
constexpr const char* kNull = "/dev/null";
#endif

std::string quote(const std::string& s) {
    return "\"" + s + "\"";
}

class Writer {
  public:
    Writer(const std::string& root, RunOutputs& out) : root_(root), out_(out) {}
    void write(const std::string& rel, const std::string& content) {
        fs::path p = fs::path(root_) / rel;
        fs::create_directories(p.parent_path());
        std::ofstream f(p, std::ios::binary);
        if (!f) throw CoreFlowError("cannot write '" + p.string() + "'");
        f << content;
        out_.files.push_back({rel, content.size()});
    }
    void note(const std::string& rel) {
        std::error_code ec;
        auto sz = fs::file_size(fs::path(root_) / rel, ec);
        out_.files.push_back({rel, ec ? 0 : static_cast<size_t>(sz)});
    }

  private:
    std::string root_;
    RunOutputs& out_;
};
}  // namespace

bool graphvizAvailable() {
#if COREFLOW_ENABLE_GRAPHVIZ_SVG
    static const bool ok = std::system((std::string("dot -V > ") + kNull + " 2>&1").c_str()) == 0;
    return ok;
#else
    return false;
#endif
}

bool renderSvg(const std::string& dotFile, const std::string& svgFile) {
    if (!graphvizAvailable()) return false;
#ifdef _WIN32
    const std::string limit;
#else
    const std::string limit = "timeout 30 ";  // never let a pathological layout stall the flow
#endif
    std::string cmd =
        limit + "dot -Tsvg " + quote(dotFile) + " -o " + quote(svgFile) + " > " + kNull + " 2>&1";
    return std::system(cmd.c_str()) == 0;
}

RunOutputs writeRunDirectory(const SynthesisResult& r, const Logger& log, const std::string& resolvedYaml) {
    RunOutputs out;
    std::string dir = r.config.output.directory.empty() ? (fs::path("runs") / r.designName).string()
                                                        : r.config.output.directory;
    out.directory = dir;
    fs::create_directories(dir);
    Writer w(dir, out);
    const std::string name = r.designName;

    w.write("config.resolved.yaml", resolvedYaml);
    w.write("logs/synthesis.log", log.render("synthesis"));
    w.write("logs/verification.log", log.render("verification"));

    w.write("intermediate/ast.json", toJson(*r.design).dump() + "\n");
    w.write("intermediate/boolean_network.json", networkToJson(r.lowered).dump() + "\n");
    w.write("intermediate/optimized_network.json", networkToJson(r.optimized).dump() + "\n");
    if (r.synth.bdd.executed && !r.synth.bdd.dump.isNull())
        w.write("intermediate/bdd.json", r.synth.bdd.dump.dump() + "\n");
    if (r.synth.aig.executed && !r.synth.aig.dump.isNull())
        w.write("intermediate/aig.json", r.synth.aig.dump.dump() + "\n");
    if (r.synth.qm.executed) {
        Json q = Json::object();
        q["cones"] = r.synth.qm.cones;
        w.write("intermediate/qm.json", q.dump() + "\n");
    }

    w.write("results/" + name + ".netlist.v", r.netlistVerilog);
    w.write("results/" + name + ".netlist.json", r.netlist.toJson().dump() + "\n");
    w.write("results/coreflow_cells.v", r.cellModels);
    for (const std::string& f : r.config.output.emit) {
        try {
            if (f == "blif")
                w.write("results/" + name + ".blif", writeBlif(r.optimized));
            else if (f == "aag")
                w.write("results/" + name + ".aag", writeAiger(r.optimized, false));
            else if (f == "aig")
                w.write("results/" + name + ".aig", writeAiger(r.optimized, true));
            else if (f == "yosys")
                w.write("results/" + name + ".yosys.json", writeYosysJson(r.netlist).dump() + "\n");
        } catch (const CoreFlowError& e) {
            out.warnings.push_back("not written (" + f + "): " + e.what());
        }
    }
    w.write("results/" + name + "_tb.v", writeTestbench(r.netlist));

    std::string svgText;
    if (r.config.output.generateGraphs) {
        w.write("graphs/original.dot", writeDot(r.lowered, name + " (before optimisation)"));
        w.write("graphs/optimized.dot", writeDot(r.netlist));
        std::string svgPath = (fs::path(dir) / "graphs/optimized.svg").string();
        if (r.analysis.cellCount > kMaxSvgCells) {
            out.svgSkippedLarge = true;
        } else if (renderSvg((fs::path(dir) / "graphs/optimized.dot").string(), svgPath)) {
            out.svgGenerated = true;
            w.note("graphs/optimized.svg");
            std::ifstream f(svgPath);
            std::stringstream ss;
            ss << f.rdbuf();
            svgText = ss.str();
            size_t p = svgText.find("<svg");  // drop the XML prolog so it can be inlined
            if (p != std::string::npos) svgText = svgText.substr(p);
        }
    }

    w.write("reports/summary.rpt", summaryReport(r));
    w.write("reports/optimization.rpt", optimizationReport(r));
    w.write("reports/area.rpt", areaReport(r));
    w.write("reports/timing.rpt", timingReport(r));
    w.write("reports/verification.rpt", verificationReport(r));
    w.write("reports/statistics.json", statisticsJson(r).dump() + "\n");
    w.write("reports/statistics.csv", statisticsCsv(r));
    if (r.config.output.generateHtml) w.write("reports/report.html", htmlReport(r, svgText));

    // manifest last so that it can list everything else
    Json m = Json::object();
    m["tool"] = "CoreFlow";
    m["version"] = COREFLOW_VERSION_STRING;
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    m["generated_utc"] = buf;
    m["design"] = r.designName;
    m["top"] = r.topName;
    m["strategy"] = toString(r.config.synthesis.strategy);
    m["objective"] = toString(r.config.synthesis.objective);
    m["library"] = r.library->name;
    m["verification"] = toString(r.verification.overall);
    Json files = Json::array();
    for (const auto& f : out.files) {
        Json e = Json::object();
        e["path"] = f.path;
        e["bytes"] = f.bytes;
        files.push(std::move(e));
    }
    m["files"] = std::move(files);
    w.write("manifest.json", m.dump() + "\n");
    return out;
}

std::string netlistJsonToDot(const std::string& jsonPath) {
    std::ifstream in(jsonPath);
    if (!in) throw CoreFlowError("cannot open '" + jsonPath + "'");
    std::stringstream ss;
    ss << in.rdbuf();
    Json j = Json::parse(ss.str());
    const Json* src = j.find("library_source");
    auto lib =
        std::make_shared<const Library>(Library::load(src ? src->asString() : j.at("library").asString()));
    return writeDot(MappedNetlist::fromJson(j, lib));
}

}  // namespace coreflow
