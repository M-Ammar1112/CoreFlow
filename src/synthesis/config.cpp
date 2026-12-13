#include "coreflow/synthesis/config.hpp"

#include <fstream>
#include <set>
#include <sstream>

#include "coreflow/utils/diagnostics.hpp"
#include "coreflow/utils/yaml.hpp"

namespace coreflow {
namespace {

struct Reader {
    std::vector<std::string> errors;

    void unknownKeys(const Json& obj, const std::string& path, const std::set<std::string>& allowed) {
        for (const auto& [k, v] : obj.members()) {
            (void)v;
            if (allowed.count(k)) continue;
            std::string msg = "unknown key '" + (path.empty() ? k : path + "." + k) + "'";
            // closest allowed key (shared prefix / contained) as a hint
            for (const auto& a : allowed)
                if (a.find(k) != std::string::npos || k.find(a) != std::string::npos) {
                    msg += " (did you mean '" + a + "'?)";
                    break;
                }
            errors.push_back(msg);
        }
    }
    const Json* section(const Json& root, const std::string& name) {
        const Json* s = root.find(name);
        if (!s || s->isNull()) return nullptr;
        if (!s->isObject()) {
            errors.push_back("'" + name + "' must be a mapping");
            return nullptr;
        }
        return s;
    }
    void str(const Json& o, const std::string& path, const std::string& key, std::string& out) {
        if (const Json* v = o.find(key); v && !v->isNull()) {
            if (v->isString())
                out = v->asString();
            else
                errors.push_back("'" + path + "." + key + "' must be a string");
        }
    }
    void boolean(const Json& o, const std::string& path, const std::string& key, bool& out) {
        if (const Json* v = o.find(key); v && !v->isNull()) {
            if (v->isBool())
                out = v->asBool();
            else
                errors.push_back("'" + path + "." + key + "' must be true or false");
        }
    }
    template <typename T>
    void integer(const Json& o, const std::string& path, const std::string& key, T& out, int64_t minV) {
        if (const Json* v = o.find(key); v && !v->isNull()) {
            if (!v->isInt())
                errors.push_back("'" + path + "." + key + "' must be an integer");
            else if (v->asInt() < minV)
                errors.push_back("'" + path + "." + key + "' must be >= " + std::to_string(minV));
            else
                out = static_cast<T>(v->asInt());
        }
    }
    void number(const Json& o, const std::string& path, const std::string& key, double& out) {
        if (const Json* v = o.find(key); v && !v->isNull()) {
            if (v->isNumber() && v->asDouble() > 0)
                out = v->asDouble();
            else
                errors.push_back("'" + path + "." + key + "' must be a positive number");
        }
    }
};

const std::vector<std::string> kPassKeys = {"constant_folding",   "boolean_identities", "double_negation",
                                            "absorption",         "mux_simplification", "common_factor",
                                            "structural_hashing", "demorgan",           "dead_logic"};

}  // namespace

Config Config::fromJson(const Json& j) {
    Config c;
    Reader r;
    if (!j.isObject()) throw CoreFlowError("configuration must be a mapping at the top level");
    r.unknownKeys(j, "",
                  {"design", "synthesis", "optimization", "technology", "verification", "output", "logging"});
    if (const Json* d = r.section(j, "design")) {
        r.unknownKeys(*d, "design",
                      {"name", "top", "sources", "defines", "include_dirs", "ignore_initial", "x_as_zero"});
        r.boolean(*d, "design", "x_as_zero", c.design.xAsZero);
        r.boolean(*d, "design", "ignore_initial", c.design.ignoreInitial);
        auto strList = [&](const char* key, std::vector<std::string>& out) {
            const Json* v = d->find(key);
            if (!v || v->isNull()) return;
            if (v->isString()) {
                out.push_back(v->asString());
            } else if (!v->isArray()) {
                r.errors.push_back(std::string("'design.") + key + "' must be a list of strings");
            } else {
                for (const Json& e : v->items()) {
                    if (e.isString())
                        out.push_back(e.asString());
                    else
                        r.errors.push_back(std::string("'design.") + key + "' entries must be strings");
                }
            }
        };
        strList("defines", c.design.defines);
        strList("include_dirs", c.design.includeDirs);
        r.str(*d, "design", "name", c.design.name);
        r.str(*d, "design", "top", c.design.top);
        if (const Json* s = d->find("sources"); s && !s->isNull()) {
            if (s->isString())
                c.design.sources.push_back(s->asString());
            else if (!s->isArray())
                r.errors.push_back("'design.sources' must be a list of file paths");
            else
                for (const Json& e : s->items()) {
                    if (e.isString())
                        c.design.sources.push_back(e.asString());
                    else
                        r.errors.push_back("'design.sources' entries must be strings");
                }
        }
    }
    if (const Json* s = r.section(j, "synthesis")) {
        r.unknownKeys(*s, "synthesis", {"strategy", "objective", "max_iterations", "allow_latches"});
        r.boolean(*s, "synthesis", "allow_latches", c.synthesis.allowLatches);
        std::string str;
        try {
            r.str(*s, "synthesis", "strategy", str);
            if (!str.empty()) c.synthesis.strategy = strategyFromString(str);
            str.clear();
            r.str(*s, "synthesis", "objective", str);
            if (!str.empty()) c.synthesis.objective = objectiveFromString(str);
        } catch (const CoreFlowError& e) {
            r.errors.push_back(std::string("synthesis: ") + e.what());
        }
        r.integer(*s, "synthesis", "max_iterations", c.synthesis.maxIterations, 1);
    }
    if (const Json* o = r.section(j, "optimization")) {
        std::set<std::string> allowed(kPassKeys.begin(), kPassKeys.end());
        for (const char* k : {"bdd", "aig", "max_bdd_nodes", "max_qm_inputs", "bdd_time_limit_seconds",
                              "cone_time_budget_seconds", "max_bdd_cone_inputs"})
            allowed.insert(k);
        r.unknownKeys(*o, "optimization", allowed);
        for (const auto& k : kPassKeys) {
            bool v = true;
            r.boolean(*o, "optimization", k, v);
            c.optimization.passes[k] = v;
        }
        r.boolean(*o, "optimization", "bdd", c.optimization.useBdd);
        r.boolean(*o, "optimization", "aig", c.optimization.useAig);
        r.integer(*o, "optimization", "max_bdd_nodes", c.optimization.maxBddNodes, 16);
        r.integer(*o, "optimization", "max_qm_inputs", c.optimization.maxQmInputs, 1);
        r.integer(*o, "optimization", "max_bdd_cone_inputs", c.optimization.maxBddConeInputs, 1);
        r.number(*o, "optimization", "bdd_time_limit_seconds", c.optimization.bddTimeLimitSeconds);
        r.number(*o, "optimization", "cone_time_budget_seconds", c.optimization.coneTimeBudgetSeconds);
    }
    if (const Json* t = r.section(j, "technology")) {
        r.unknownKeys(*t, "technology", {"library", "dont_use"});
        r.str(*t, "technology", "library", c.technology.library);
        if (const Json* du = t->find("dont_use"); du && !du->isNull()) {
            if (du->isString()) {
                c.technology.dontUse.push_back(du->asString());
            } else if (du->isArray()) {
                for (const Json& e : du->items()) {
                    if (e.isString())
                        c.technology.dontUse.push_back(e.asString());
                    else
                        r.errors.push_back("'technology.dont_use' entries must be strings");
                }
            } else {
                r.errors.push_back("'technology.dont_use' must be a list of strings");
            }
        }
    }
    if (const Json* v = r.section(j, "verification")) {
        r.unknownKeys(*v, "verification",
                      {"enabled", "mode", "random_vectors", "seed", "exhaustive_limit", "formal", "sat",
                       "sat_decision_limit", "rtl_time_budget_seconds"});
        r.boolean(*v, "verification", "enabled", c.verification.enabled);
        r.str(*v, "verification", "mode", c.verification.mode);
        r.integer(*v, "verification", "random_vectors", c.verification.randomVectors, 1);
        r.integer(*v, "verification", "seed", c.verification.seed, 0);
        r.integer(*v, "verification", "exhaustive_limit", c.verification.exhaustiveLimit, 0);
        r.boolean(*v, "verification", "formal", c.verification.formal);
        r.boolean(*v, "verification", "sat", c.verification.sat);
        r.integer(*v, "verification", "sat_decision_limit", c.verification.satDecisionLimit, 1);
        r.number(*v, "verification", "rtl_time_budget_seconds", c.verification.rtlTimeBudgetSeconds);
    }
    if (const Json* o = r.section(j, "output")) {
        r.unknownKeys(*o, "output", {"directory", "generate_graphs", "generate_html", "emit"});
        r.str(*o, "output", "directory", c.output.directory);
        r.boolean(*o, "output", "generate_graphs", c.output.generateGraphs);
        r.boolean(*o, "output", "generate_html", c.output.generateHtml);
        if (const Json* em = o->find("emit"); em && !em->isNull()) {
            c.output.emit.clear();
            auto add = [&](const std::string& s) {
                if (s != "blif" && s != "aag" && s != "aig" && s != "yosys" && s != "none")
                    r.errors.push_back("'output.emit': unknown format '" + s + "' (blif, aag, aig, yosys)");
                else if (s != "none")
                    c.output.emit.push_back(s);
            };
            if (em->isString()) {
                add(em->asString());
            } else if (em->isArray()) {
                for (const Json& e : em->items()) {
                    if (e.isString())
                        add(e.asString());
                    else
                        r.errors.push_back("'output.emit' entries must be strings");
                }
            } else {
                r.errors.push_back("'output.emit' must be a list of formats");
            }
        }
    }
    if (const Json* l = r.section(j, "logging")) {
        r.unknownKeys(*l, "logging", {"verbose"});
        r.boolean(*l, "logging", "verbose", c.verbose);
    }
    if (!r.errors.empty()) {
        std::string msg = "invalid configuration:";
        for (const auto& e : r.errors) msg += "\n  - " + e;
        throw CoreFlowError(msg);
    }
    c.optimization.maxIterations = c.synthesis.maxIterations;
    c.validate();
    return c;
}

Config Config::fromYamlText(const std::string& text) {
    return fromJson(parseYaml(text));
}

Config Config::fromFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw CoreFlowError("cannot open configuration file '" + path + "'");
    std::stringstream ss;
    ss << in.rdbuf();
    try {
        bool isJson = path.size() > 5 && path.compare(path.size() - 5, 5, ".json") == 0;
        return fromJson(isJson ? Json::parse(ss.str()) : parseYaml(ss.str()));
    } catch (const CoreFlowError& e) {
        throw CoreFlowError(path + ": " + e.what());
    }
}

void Config::validate() const {
    std::vector<std::string> errs;
    if (verification.mode != "auto" && verification.mode != "exhaustive" && verification.mode != "random")
        errs.push_back("verification.mode must be one of: auto, exhaustive, random");
    if (optimization.maxQmInputs > 16) errs.push_back("optimization.max_qm_inputs must be <= 16");
    if (verification.exhaustiveLimit > 30) errs.push_back("verification.exhaustive_limit must be <= 30");
    if (!errs.empty()) {
        std::string msg = "invalid configuration:";
        for (const auto& e : errs) msg += "\n  - " + e;
        throw CoreFlowError(msg);
    }
}

Json Config::toJson() const {
    Json j = Json::object();
    Json d = Json::object();
    d["name"] = design.name;
    d["top"] = design.top;
    Json srcs = Json::array();
    for (const auto& s : design.sources) srcs.push(s);
    d["sources"] = std::move(srcs);
    if (!design.defines.empty()) {
        Json defs = Json::array();
        for (const auto& s : design.defines) defs.push(s);
        d["defines"] = std::move(defs);
    }
    if (!design.includeDirs.empty()) {
        Json dirs = Json::array();
        for (const auto& s : design.includeDirs) dirs.push(s);
        d["include_dirs"] = std::move(dirs);
    }
    if (design.ignoreInitial) d["ignore_initial"] = true;
    if (design.xAsZero) d["x_as_zero"] = true;
    j["design"] = std::move(d);
    Json s = Json::object();
    s["strategy"] = toString(synthesis.strategy);
    s["objective"] = toString(synthesis.objective);
    s["max_iterations"] = synthesis.maxIterations;
    s["allow_latches"] = synthesis.allowLatches;
    j["synthesis"] = std::move(s);
    Json o = Json::object();
    for (const auto& k : kPassKeys) o[k] = optimization.passEnabled(k);
    o["bdd"] = optimization.useBdd;
    o["aig"] = optimization.useAig;
    o["max_bdd_nodes"] = optimization.maxBddNodes;
    o["max_qm_inputs"] = optimization.maxQmInputs;
    o["max_bdd_cone_inputs"] = optimization.maxBddConeInputs;
    o["bdd_time_limit_seconds"] = optimization.bddTimeLimitSeconds;
    o["cone_time_budget_seconds"] = optimization.coneTimeBudgetSeconds;
    j["optimization"] = std::move(o);
    Json t = Json::object();
    t["library"] = technology.library;
    if (!technology.dontUse.empty()) {
        Json du = Json::array();
        for (const auto& pat : technology.dontUse) du.push(pat);
        t["dont_use"] = std::move(du);
    }
    j["technology"] = std::move(t);
    Json v = Json::object();
    v["enabled"] = verification.enabled;
    v["mode"] = verification.mode;
    v["random_vectors"] = verification.randomVectors;
    v["seed"] = verification.seed;
    v["exhaustive_limit"] = verification.exhaustiveLimit;
    v["formal"] = verification.formal;
    v["sat"] = verification.sat;
    v["sat_decision_limit"] = verification.satDecisionLimit;
    v["rtl_time_budget_seconds"] = verification.rtlTimeBudgetSeconds;
    j["verification"] = std::move(v);
    Json out = Json::object();
    out["directory"] = output.directory;
    out["generate_graphs"] = output.generateGraphs;
    out["generate_html"] = output.generateHtml;
    {
        Json em = Json::array();
        for (const auto& fmt : output.emit) em.push(fmt);
        out["emit"] = std::move(em);
    }
    j["output"] = std::move(out);
    return j;
}

}  // namespace coreflow
