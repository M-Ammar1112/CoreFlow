// CoreFlow command-line interface.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>

#include "coreflow/reporting/reports.hpp"
#include "coreflow/reporting/run_directory.hpp"
#include "coreflow/synthesis/benchmark.hpp"
#include "coreflow/synthesis/flow.hpp"
#include "coreflow/utils/text.hpp"
#include "coreflow/utils/yaml.hpp"

using namespace coreflow;
namespace fs = std::filesystem;

namespace {

enum ExitCode { kOk = 0, kUsage = 1, kRtlError = 2, kNotEquivalent = 3, kInternal = 4 };

const char* kUsageText = R"(CoreFlow - open-source combinational logic synthesis

Usage:
  coreflow --help | --version
  coreflow synth <design.v>... [options]       synthesise Verilog into a gate-level netlist
  coreflow synth --config config.yaml [options]
  coreflow verify <design.v> <netlist.v> [options]   check a netlist against its RTL
  coreflow visualize <netlist.json> [options]  write Graphviz DOT (and SVG when `dot` is installed)
  coreflow benchmark <dir|file.v>... [options] compare all strategies on a set of designs

synth options:
  --top <module>          top module (default: the only non-instantiated module)
  --strategy <s>          basic | bdd | aig | qm | hybrid            (default: hybrid)
  --objective <o>         area | delay | balanced                    (default: area)
  --library <l>           generic | nand | nor | path/to/lib.json | path/to/cells.lib   (default: generic)
  --dont-use <globs>      comma-separated Liberty cell-name patterns to ignore (e.g. "*lpflow*,*_16")
| nand | nor | path/to/lib.json    (default: generic)
  --output <dir>          run directory                              (default: runs/<design>)
  --name <name>           design name used for file names
  --config <file>         YAML/JSON configuration (command-line options override it)
  --max-iterations <n>    pass-manager iterations
  --no-verify             skip equivalence verification
  --vectors <n>           random simulation vectors                  (default: 1000)
  --seed <n>              random seed                                (default: 42)
  --sat                   additionally run the SAT miter check
  --no-graphs / --no-html skip graph / HTML output
  --emit <list>           exchange files next to the netlist: blif,aag,aig,yosys,none  (default: blif,yosys)
  --no-latches            treat inferred latches as errors (default: map them to latch cells)
  -D NAME[=VALUE]         predefine a macro (repeatable; also --define)
  -I <dir>                add an `include search directory (repeatable; also --include-dir)
  -f <filelist>           read source files / -D / -I / +define+ / +incdir+ entries from a file
                          (repeatable; relative paths are relative to the current directory)
  --ignore-initial        skip `initial` blocks with a warning instead of rejecting them
  --x-as-zero             resolve x/z "don't care" bits in expressions to 0 (with a warning)
verify options:  --top, --library, --dont-use, --mode auto|exhaustive|random, --vectors, --seed, --sat, -D, -I, --ignore-initial, --x-as-zero
benchmark options: --objective, --library, --output <dir>, --strategies a,b,..., --no-verify
global options:  -v/--verbose, -q/--quiet

Exit codes: 0 success, 1 usage/configuration error, 2 RTL error (syntax, semantics, unsupported
construct), 3 verification found a mismatch, 4 internal / I/O error.
Area and delay values are illustrative estimates of the selected library, not sign-off data.
)";

struct Args {
    std::vector<std::string> positional;
    std::map<std::string, std::string> options;
    std::set<std::string> flags;
    std::vector<std::string> defines, includeDirs, filelists;
};

const std::set<std::string> kValueOptions = {"top",  "strategy",   "objective",      "library", "output",
                                             "name", "config",     "max-iterations", "vectors", "seed",
                                             "mode", "strategies", "dont-use",       "emit"};
const std::set<std::string> kFlagOptions = {"no-verify", "sat",  "no-graphs", "no-html",    "verbose",
                                            "quiet",     "help", "version",   "no-latches", "ignore-initial",
                                            "x-as-zero"};

bool parseArgs(int argc, char** argv, int start, Args& a, std::string& err) {
    for (int i = start; i < argc; ++i) {
        std::string s = argv[i];
        if (s == "-v") s = "--verbose";
        if (s == "-q") s = "--quiet";
        if (s == "-h") s = "--help";
        // -D NAME[=VAL] / -DNAME[=VAL], -I dir / -Idir, -f file
        if (s.size() >= 2 && s[0] == '-' && s[1] != '-' && (s[1] == 'D' || s[1] == 'I' || s[1] == 'f')) {
            std::string val = s.substr(2);
            if (val.empty()) {
                if (i + 1 >= argc) {
                    err = "option '" + s + "' needs a value";
                    return false;
                }
                val = argv[++i];
            }
            (s[1] == 'D' ? a.defines : s[1] == 'I' ? a.includeDirs : a.filelists).push_back(val);
            continue;
        }
        if (s == "--define" || s == "--include-dir" || s == "--filelist") {
            if (i + 1 >= argc) {
                err = "option '" + s + "' needs a value";
                return false;
            }
            (s == "--define"        ? a.defines
             : s == "--include-dir" ? a.includeDirs
                                    : a.filelists)
                .push_back(argv[++i]);
            continue;
        }
        if (s.rfind("--", 0) != 0) {
            a.positional.push_back(s);
            continue;
        }
        std::string key = s.substr(2), val;
        bool hasVal = false;
        if (auto eq = key.find('='); eq != std::string::npos) {
            val = key.substr(eq + 1);
            key = key.substr(0, eq);
            hasVal = true;
        }
        if (kFlagOptions.count(key)) {
            a.flags.insert(key);
            continue;
        }
        if (kValueOptions.count(key)) {
            if (!hasVal) {
                if (i + 1 >= argc) {
                    err = "option '--" + key + "' needs a value";
                    return false;
                }
                val = argv[++i];
            }
            a.options[key] = val;
            continue;
        }
        err = "unknown option '--" + key + "'";
        for (const auto& k : kValueOptions)
            if (k.find(key) != std::string::npos || key.find(k) != std::string::npos) {
                err += " (did you mean '--" + k + "'?)";
                break;
            }
        return false;
    }
    return true;
}

uint64_t toUint(const std::string& s, const char* what) {
    try {
        size_t pos = 0;
        unsigned long long v = std::stoull(s, &pos);
        if (pos != s.size()) throw std::invalid_argument("");
        return v;
    } catch (...) {
        throw CoreFlowError(std::string("option '--") + what + "' expects a non-negative integer, got '" + s +
                            "'");
    }
}

std::vector<std::string> splitCommas(const std::string& s) {
    std::vector<std::string> out;
    size_t st = 0;
    while (st <= s.size()) {
        size_t e = s.find(',', st);
        if (e == std::string::npos) e = s.size();
        if (e > st) out.push_back(s.substr(st, e - st));
        st = e + 1;
    }
    return out;
}

/// Reads a simulator-style file list: one source per line, `//` and `#` comments, `-D`, `-I`, `-f`,
/// `+define+NAME=VAL+...` and `+incdir+dir+...` entries. Nested lists are allowed (depth-limited).
void readFilelist(const std::string& path, Config& c, int depth = 0) {
    if (depth > 8) throw CoreFlowError("file lists are nested too deeply: '" + path + "'");
    std::ifstream in(path);
    if (!in) throw CoreFlowError("cannot open file list '" + path + "'");
    std::string line;
    auto trim = [](std::string t) {
        const auto b = t.find_first_not_of(" \t\r");
        if (b == std::string::npos) return std::string();
        return t.substr(b, t.find_last_not_of(" \t\r") - b + 1);
    };
    auto splitPlus = [](const std::string& t, size_t from) {
        std::vector<std::string> out;
        std::string cur;
        for (size_t i = from; i < t.size(); ++i) {
            if (t[i] == '+') {
                if (!cur.empty()) out.push_back(cur);
                cur.clear();
            } else {
                cur += t[i];
            }
        }
        if (!cur.empty()) out.push_back(cur);
        return out;
    };
    while (std::getline(in, line)) {
        for (const char* cm : {"//", "#"})
            if (auto p = line.find(cm); p != std::string::npos) line = line.substr(0, p);
        line = trim(line);
        if (line.empty()) continue;
        if (line.rfind("+incdir+", 0) == 0) {
            for (auto& d : splitPlus(line, 8)) c.design.includeDirs.push_back(d);
        } else if (line.rfind("+define+", 0) == 0) {
            for (auto& d : splitPlus(line, 8)) c.design.defines.push_back(d);
        } else if (line.rfind("-D", 0) == 0) {
            c.design.defines.push_back(trim(line.substr(2)));
        } else if (line.rfind("-I", 0) == 0) {
            c.design.includeDirs.push_back(trim(line.substr(2)));
        } else if (line.rfind("-f", 0) == 0 || line.rfind("-F", 0) == 0) {
            readFilelist(trim(line.substr(2)), c, depth + 1);
        } else if (line[0] == '-' || line[0] == '+') {
            throw CoreFlowError("unsupported entry '" + line + "' in file list '" + path + "'");
        } else {
            c.design.sources.push_back(line);
        }
    }
}

void applyCommon(const Args& a, Config& c) {
    for (const auto& d : a.defines) c.design.defines.push_back(d);
    for (const auto& d : a.includeDirs) c.design.includeDirs.push_back(d);
    for (const auto& f : a.filelists) readFilelist(f, c);
    if (a.flags.count("ignore-initial")) c.design.ignoreInitial = true;
    if (a.flags.count("x-as-zero")) c.design.xAsZero = true;
    auto opt = [&](const char* k) -> const std::string* {
        auto it = a.options.find(k);
        return it == a.options.end() ? nullptr : &it->second;
    };
    if (auto* v = opt("top")) c.design.top = *v;
    if (auto* v = opt("name")) c.design.name = *v;
    if (auto* v = opt("strategy")) c.synthesis.strategy = strategyFromString(*v);
    if (auto* v = opt("objective")) c.synthesis.objective = objectiveFromString(*v);
    if (auto* v = opt("library")) c.technology.library = *v;
    if (auto* v = opt("dont-use")) c.technology.dontUse = splitCommas(*v);
    if (auto* v = opt("output")) c.output.directory = *v;
    if (auto* v = opt("max-iterations"))
        c.synthesis.maxIterations = static_cast<int>(toUint(*v, "max-iterations"));
    if (auto* v = opt("vectors")) c.verification.randomVectors = toUint(*v, "vectors");
    if (auto* v = opt("seed")) c.verification.seed = toUint(*v, "seed");
    if (auto* v = opt("mode")) c.verification.mode = *v;
    if (a.flags.count("no-verify")) c.verification.enabled = false;
    if (a.flags.count("sat")) c.verification.sat = true;
    if (a.flags.count("no-latches")) c.synthesis.allowLatches = false;
    if (a.flags.count("no-graphs")) c.output.generateGraphs = false;
    if (a.flags.count("no-html")) c.output.generateHtml = false;
    if (auto* v = opt("emit")) {
        c.output.emit.clear();
        for (const auto& f : splitCommas(*v)) {
            if (f == "none") continue;
            if (f != "blif" && f != "aag" && f != "aig" && f != "yosys")
                throw CoreFlowError("option '--emit': unknown format '" + f +
                                    "' (blif, aag, aig, yosys, none)");
            c.output.emit.push_back(f);
        }
    }
    if (a.flags.count("verbose")) c.verbose = true;
    c.optimization.maxIterations = c.synthesis.maxIterations;
    c.validate();
}

LogLevel logLevel(const Args& a) {
    return a.flags.count("quiet")     ? LogLevel::Warning
           : a.flags.count("verbose") ? LogLevel::Debug
                                      : LogLevel::Info;
}

int cmdSynth(const Args& a, Logger& log) {
    Config c;
    if (auto it = a.options.find("config"); it != a.options.end()) {
        c = Config::fromFile(it->second);
        // relative source paths in a config are relative to the current directory (like OpenLane's project
        // root)
    }
    for (const auto& p : a.positional) c.design.sources.push_back(p);
    applyCommon(a, c);
    if (c.design.sources.empty())
        throw CoreFlowError("no input files: give Verilog files or --config (see 'coreflow --help')");
    SynthesisResult r = runSynthesis(c, log);
    RunOutputs out = writeRunDirectory(r, log, toYaml(r.config.toJson()));
    std::cout << "\n" << summaryReport(r);
    std::cout << "\nOutputs written to: " << out.directory << "\n  netlist: "
              << (fs::path(out.directory) / "results" / (r.designName + ".netlist.v")).string()
              << "\n  report : " << (fs::path(out.directory) / "reports" / "summary.rpt").string() << "\n";
    for (const auto& w : out.warnings) std::cout << "  warning: " << w << "\n";
    if (r.config.output.generateGraphs && out.svgSkippedLarge)
        std::cout << "  (SVG skipped: " << r.analysis.cellCount
                  << " cells is too large for a Graphviz layout; "
                  << "the DOT files were written)\n";
    else if (r.config.output.generateGraphs && !out.svgGenerated)
        std::cout << "  (SVG not generated: Graphviz 'dot' unavailable or failed; DOT files were written)\n";
    return r.verification.overall == EquivStatus::NotEquivalent ? kNotEquivalent : kOk;
}

int cmdVerify(const Args& a, Logger& log) {
    if (a.positional.size() < 2)
        throw CoreFlowError("usage: coreflow verify <design.v>... <netlist.v> [options]");
    VerifyRequest req;
    req.netlistPath = a.positional.back();
    req.rtlSources.assign(a.positional.begin(), a.positional.end() - 1);
    if (auto it = a.options.find("top"); it != a.options.end()) req.top = it->second;
    if (auto it = a.options.find("library"); it != a.options.end()) req.library = it->second;
    if (auto it = a.options.find("dont-use"); it != a.options.end()) req.dontUse = splitCommas(it->second);
    if (auto it = a.options.find("mode"); it != a.options.end()) req.sim.mode = it->second;
    if (auto it = a.options.find("vectors"); it != a.options.end())
        req.sim.randomVectors = toUint(it->second, "vectors");
    if (auto it = a.options.find("seed"); it != a.options.end()) req.sim.seed = toUint(it->second, "seed");
    req.sat = a.flags.count("sat") > 0;
    req.defines = a.defines;
    req.includeDirs = a.includeDirs;
    req.ignoreInitial = a.flags.count("ignore-initial") > 0;
    req.xAsZero = a.flags.count("x-as-zero") > 0;
    VerificationSummary v = verifyFiles(req, log);
    std::cout << "RTL interpreter vs netlist : " << toString(v.rtlSimulation.status) << " ["
              << v.rtlSimulation.method << "] " << v.rtlSimulation.detail << "\n";
    std::cout << "BDD proof (network/netlist): " << toString(v.formal.status) << " " << v.formal.detail
              << "\n";
    if (v.sat.status != EquivStatus::NotRun)
        std::cout << "SAT proof                  : " << toString(v.sat.status) << " " << v.sat.detail << "\n";
    for (const EquivResult* e : {&v.rtlSimulation, &v.formal, &v.sat})
        if (e->cex.valid) std::cout << "COUNTEREXAMPLE: " << e->cex.describe() << "\n";
    if (!v.note.empty()) std::cout << "note: " << v.note << "\n";
    std::cout << "Overall: " << toString(v.overall) << "\n";
    return v.overall == EquivStatus::NotEquivalent ? kNotEquivalent : kOk;
}

int cmdVisualize(const Args& a) {
    if (a.positional.size() != 1)
        throw CoreFlowError("usage: coreflow visualize <netlist.json> [--output prefix]");
    std::string dot = netlistJsonToDot(a.positional[0]);
    fs::path in(a.positional[0]);
    std::string prefix =
        a.options.count("output") ? a.options.at("output") : (in.parent_path() / in.stem()).string();
    std::ofstream(prefix + ".dot") << dot;
    std::cout << "wrote " << prefix << ".dot\n";
    if (renderSvg(prefix + ".dot", prefix + ".svg"))
        std::cout << "wrote " << prefix << ".svg\n";
    else
        std::cout << "SVG not generated (Graphviz 'dot' is not available in this build/environment)\n";
    return kOk;
}

int cmdBenchmark(const Args& a, Logger& log) {
    if (a.positional.empty()) throw CoreFlowError("usage: coreflow benchmark <dir|file.v>... [options]");
    std::vector<std::string> files;
    for (const auto& p : a.positional) {
        if (fs::is_directory(p)) {
            for (const auto& e : fs::directory_iterator(p))
                if (e.path().extension() == ".v") files.push_back(e.path().string());
        } else
            files.push_back(p);
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) throw CoreFlowError("no .v files found");
    Config c;
    applyCommon(a, c);
    std::vector<Strategy> strategies = {Strategy::Basic, Strategy::Bdd, Strategy::Aig, Strategy::Qm,
                                        Strategy::Hybrid};
    if (auto it = a.options.find("strategies"); it != a.options.end()) {
        strategies.clear();
        std::string s = it->second;
        for (size_t pos = 0; pos <= s.size();) {
            size_t comma = s.find(',', pos);
            if (comma == std::string::npos) comma = s.size();
            strategies.push_back(strategyFromString(s.substr(pos, comma - pos)));
            pos = comma + 1;
        }
    }
    auto rows = runBenchmark(files, c, strategies, log);
    std::cout << benchmarkTable(rows);
    fs::path outDir =
        c.output.directory.empty() ? fs::path("runs") / "benchmark" : fs::path(c.output.directory);
    fs::create_directories(outDir);
    std::ofstream(outDir / "benchmark.csv") << benchmarkCsv(rows);
    std::ofstream(outDir / "benchmark.md") << benchmarkMarkdown(rows, c);
    std::cout << "\nwrote " << (outDir / "benchmark.csv").string() << " and "
              << (outDir / "benchmark.md").string() << "\n";
    bool bad = std::any_of(rows.begin(), rows.end(), [](const BenchmarkRow& r) { return !r.ok; });
    bool wrong = std::any_of(rows.begin(), rows.end(), [](const BenchmarkRow& r) {
        return r.verification == EquivStatus::NotEquivalent;
    });
    return wrong ? kNotEquivalent : bad ? kRtlError : kOk;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << kUsageText;
        return kUsage;
    }
    std::string cmd = argv[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        std::cout << kUsageText;
        return kOk;
    }
    if (cmd == "--version" || cmd == "-V") {
        std::cout << "coreflow " << COREFLOW_VERSION_STRING << "\n";
        return kOk;
    }
    Args args;
    std::string err;
    if (!parseArgs(argc, argv, 2, args, err)) {
        std::cerr << "coreflow: " << err << "\n";
        return kUsage;
    }
    if (args.flags.count("help")) {
        std::cout << kUsageText;
        return kOk;
    }
    Logger log(&std::cout, logLevel(args));
    try {
        if (cmd == "synth") return cmdSynth(args, log);
        if (cmd == "verify") return cmdVerify(args, log);
        if (cmd == "visualize") return cmdVisualize(args);
        if (cmd == "benchmark") return cmdBenchmark(args, log);
        std::cerr << "coreflow: unknown command '" << cmd << "'\n\n" << kUsageText;
        return kUsage;
    } catch (const FrontendError& e) {
        std::cerr << e.what() << "\ncoreflow: RTL rejected (no netlist produced)\n";
        return kRtlError;
    } catch (const CoreFlowError& e) {
        std::cerr << "coreflow: error: " << e.what() << "\n";
        return kUsage;
    } catch (const std::exception& e) {
        std::cerr << "coreflow: internal error: " << e.what() << "\n";
        return kInternal;
    }
}
