#include "coreflow/verification/equivalence.hpp"

#include <algorithm>
#include <map>
#include <random>

#include "coreflow/utils/logger.hpp"
#include "coreflow/verification/sat.hpp"
#include "coreflow/verification/simulator.hpp"

namespace coreflow {

const char* toString(EquivStatus s) {
    switch (s) {
        case EquivStatus::ProvenEquivalent:
            return "PROVEN_EQUIVALENT";
        case EquivStatus::SimulationPassed:
            return "SIMULATION_PASSED";
        case EquivStatus::NotEquivalent:
            return "NOT_EQUIVALENT";
        case EquivStatus::Inconclusive:
            return "INCONCLUSIVE";
        case EquivStatus::NotRun:
            return "NOT_RUN";
    }
    return "?";
}

std::string Counterexample::describe() const {
    if (!valid) return "(none)";
    std::string s = "inputs:";
    for (const auto& [n, v] : inputs) s += " " + n + "=" + (v ? "1" : "0");
    s += "; output " + output + ": expected " + (expected ? "1" : "0") + ", actual " + (actual ? "1" : "0");
    return s;
}

Json Counterexample::toJson() const {
    Json j = Json::object();
    Json in = Json::object();
    for (const auto& [n, v] : inputs) in[n] = v ? 1 : 0;
    j["inputs"] = std::move(in);
    j["output"] = output;
    j["expected"] = expected ? 1 : 0;
    j["actual"] = actual ? 1 : 0;
    return j;
}

Json EquivResult::toJson() const {
    Json j = Json::object();
    j["status"] = coreflow::toString(status);
    j["method"] = method;
    j["detail"] = detail;
    j["vectors"] = vectors;
    j["exhaustive"] = exhaustive;
    j["seconds"] = seconds;
    if (cex.valid) j["counterexample"] = cex.toJson();
    return j;
}

namespace {

struct Interface {
    std::vector<size_t> inMap;   // impl input index for each ref input index
    std::vector<size_t> outMap;  // impl output index for each ref output index
    std::string error;
};

Interface matchInterfaces(const Network& ref, const Network& impl) {
    Interface m;
    std::map<std::string, size_t> in, out;
    for (size_t i = 0; i < impl.inputs().size(); ++i) in[std::string(impl.name(impl.inputs()[i]))] = i;
    for (size_t i = 0; i < impl.outputs().size(); ++i) out[std::string(impl.name(impl.outputs()[i]))] = i;
    if (ref.inputs().size() != impl.inputs().size() || ref.outputs().size() != impl.outputs().size()) {
        m.error = "interface mismatch: " + std::to_string(ref.inputs().size()) + "/" +
                  std::to_string(ref.outputs().size()) + " vs " + std::to_string(impl.inputs().size()) + "/" +
                  std::to_string(impl.outputs().size()) + " input/output bits";
        return m;
    }
    for (NodeId id : ref.inputs()) {
        auto it = in.find(std::string(ref.name(id)));
        if (it == in.end()) {
            m.error = "input '" + std::string(ref.name(id)) + "' missing in the implementation";
            return m;
        }
        m.inMap.push_back(it->second);
    }
    for (NodeId id : ref.outputs()) {
        auto it = out.find(std::string(ref.name(id)));
        if (it == out.end()) {
            m.error = "output '" + std::string(ref.name(id)) + "' missing in the implementation";
            return m;
        }
        m.outMap.push_back(it->second);
    }
    return m;
}

EquivResult interfaceFailure(const std::string& method, const std::string& err) {
    EquivResult r;
    r.status = EquivStatus::NotEquivalent;
    r.method = method;
    r.detail = err;
    return r;
}

Counterexample makeCex(const Network& ref, const Network& impl, const Interface& m,
                       const std::vector<bool>& refInputs, size_t outIdx) {
    Counterexample c;
    c.valid = true;
    for (size_t i = 0; i < ref.inputs().size(); ++i)
        c.inputs.emplace_back(std::string(ref.name(ref.inputs()[i])), refInputs[i]);
    std::vector<bool> implIn(impl.inputs().size());
    for (size_t i = 0; i < refInputs.size(); ++i) implIn[m.inMap[i]] = refInputs[i];
    c.output = std::string(ref.name(ref.outputs()[outIdx]));
    c.expected = ref.evaluate(refInputs)[outIdx];
    c.actual = impl.evaluate(implIn)[m.outMap[outIdx]];
    return c;
}

}  // namespace

EquivResult checkEquivalenceBdd(const Network& ref, const Network& impl, BddLimits limits) {
    Stopwatch sw;
    EquivResult r;
    r.method = "bdd";
    Interface m = matchInterfaces(ref, impl);
    if (!m.error.empty()) return interfaceFailure("bdd", m.error);
    try {
        // one manager, one variable order (taken from the reference), shared by both networks
        auto order = variableOrder(ref, VarOrder::Dependency);
        Bdd mgr(static_cast<unsigned>(ref.inputs().size()), limits);
        NetworkBdds a = buildBdds(ref, mgr, order);
        // order for impl: same variables, mapped through the input-name matching
        std::vector<size_t> implOrder(order.size());
        for (size_t l = 0; l < order.size(); ++l) implOrder[l] = m.inMap[order[l]];
        NetworkBdds b = buildBdds(impl, mgr, implOrder);
        for (size_t o = 0; o < a.outputs.size(); ++o) {
            BddRef fa = a.outputs[o], fb = b.outputs[m.outMap[o]];
            if (fa == fb) continue;  // canonicity: equal functions have identical nodes
            BddRef diff = mgr.xorOp(fa, fb);
            auto sat = mgr.anySat(diff);
            std::vector<bool> assign(ref.inputs().size(), false);
            for (size_t l = 0; l < order.size(); ++l) assign[order[l]] = sat ? (*sat)[l] : false;
            r.status = EquivStatus::NotEquivalent;
            r.cex = makeCex(ref, impl, m, assign, o);
            r.detail = "output '" + r.cex.output + "' differs";
            r.seconds = sw.seconds();
            return r;
        }
        r.status = EquivStatus::ProvenEquivalent;
        r.detail = "all " + std::to_string(a.outputs.size()) + " outputs have identical canonical BDDs (" +
                   std::to_string(mgr.nodeCount()) + " nodes)";
    } catch (const BddLimitExceeded& e) {
        r.status = EquivStatus::Inconclusive;
        r.detail = std::string("BDD check abandoned: ") + e.what();
    }
    r.seconds = sw.seconds();
    return r;
}

namespace {
// Tseitin encoding of a network; returns the literal of each output.
std::vector<int> encode(const Network& net, std::vector<std::vector<int>>& cnf, int& nextVar,
                        const std::vector<int>& inputVars) {
    std::vector<int> v(net.size(), 0);
    for (size_t i = 0; i < net.inputs().size(); ++i) v[net.inputs()[i]] = inputVars[i];
    for (NodeId id : net.topologicalOrder()) {
        const Node& n = net.node(id);
        if (n.type == NodeType::Input) continue;
        if (n.type == NodeType::Constant) {
            int z = nextVar++;
            cnf.push_back({n.constValue ? z : -z});
            v[id] = z;
            continue;
        }
        if (n.type == NodeType::Output || n.type == NodeType::Buffer) {
            v[id] = v[n.fanin[0]];
            continue;
        }
        int a = v[n.fanin[0]], b = n.nfanin > 1 ? v[n.fanin[1]] : 0, c = n.nfanin > 2 ? v[n.fanin[2]] : 0;
        if (n.type == NodeType::Not) {
            v[id] = -a;
            continue;
        }
        int z = nextVar++;
        auto andG = [&](int zz, int x, int y) {
            cnf.push_back({-zz, x});
            cnf.push_back({-zz, y});
            cnf.push_back({zz, -x, -y});
        };
        auto xorG = [&](int zz, int x, int y) {
            cnf.push_back({-x, -y, -zz});
            cnf.push_back({x, y, -zz});
            cnf.push_back({x, -y, zz});
            cnf.push_back({-x, y, zz});
        };
        switch (n.type) {
            case NodeType::And:
                andG(z, a, b);
                v[id] = z;
                break;
            case NodeType::Nand:
                andG(z, a, b);
                v[id] = -z;
                break;
            case NodeType::Or:
                andG(z, -a, -b);
                v[id] = -z;
                break;
            case NodeType::Nor:
                andG(z, -a, -b);
                v[id] = z;
                break;
            case NodeType::Xor:
                xorG(z, a, b);
                v[id] = z;
                break;
            case NodeType::Xnor:
                xorG(z, a, b);
                v[id] = -z;
                break;
            case NodeType::Mux:  // z = a ? c : b
                cnf.push_back({-a, -c, z});
                cnf.push_back({-a, c, -z});
                cnf.push_back({a, -b, z});
                cnf.push_back({a, b, -z});
                v[id] = z;
                break;
            default:
                break;
        }
    }
    std::vector<int> out;
    for (NodeId o : net.outputs()) out.push_back(v[o]);
    return out;
}
}  // namespace

EquivResult checkEquivalenceSat(const Network& ref, const Network& impl, uint64_t decisionLimit) {
    Stopwatch sw;
    EquivResult r;
    r.method = "sat";
#if !COREFLOW_ENABLE_SAT_CHECK
    (void)ref;
    (void)impl;
    (void)decisionLimit;
    r.status = EquivStatus::NotRun;
    r.detail = "SAT support was disabled at build time (COREFLOW_ENABLE_SAT=OFF)";
    return r;
#else
    Interface m = matchInterfaces(ref, impl);
    if (!m.error.empty()) return interfaceFailure("sat", m.error);
    std::vector<std::vector<int>> cnf;
    int next = 1;
    std::vector<int> inVars, implIn(impl.inputs().size());
    for (size_t i = 0; i < ref.inputs().size(); ++i) inVars.push_back(next++);
    for (size_t i = 0; i < inVars.size(); ++i) implIn[m.inMap[i]] = inVars[i];
    auto oa = encode(ref, cnf, next, inVars);
    auto ob = encode(impl, cnf, next, implIn);
    std::vector<int> diffs;
    for (size_t o = 0; o < oa.size(); ++o) {
        int a = oa[o], b = ob[m.outMap[o]], d = next++;
        cnf.push_back({-a, -b, -d});
        cnf.push_back({a, b, -d});
        cnf.push_back({a, -b, d});
        cnf.push_back({-a, b, d});
        diffs.push_back(d);
    }
    if (diffs.empty()) {
        r.status = EquivStatus::ProvenEquivalent;
        r.detail = "no outputs";
        return r;
    }
    cnf.push_back(diffs);
    SatResult s = solveSat(next - 1, cnf, decisionLimit, static_cast<int>(inVars.size()));
    r.seconds = sw.seconds();
    r.vectors = s.decisions;
    switch (s.status) {
        case SatResult::Status::Unsat:
            r.status = EquivStatus::ProvenEquivalent;
            r.detail = "miter is UNSAT (" + std::to_string(s.decisions) + " decisions)";
            break;
        case SatResult::Status::Sat: {
            std::vector<bool> assign;
            for (int v : inVars) assign.push_back(s.model[static_cast<size_t>(v)]);
            r.status = EquivStatus::NotEquivalent;
            std::vector<bool> implAssign(impl.inputs().size());
            for (size_t i = 0; i < assign.size(); ++i) implAssign[m.inMap[i]] = assign[i];
            const std::vector<bool> refOut = ref.evaluate(assign), implOut = impl.evaluate(implAssign);
            for (size_t o = 0; o < oa.size(); ++o) {
                if (refOut[o] != implOut[m.outMap[o]]) {
                    r.cex = makeCex(ref, impl, m, assign, o);
                    break;
                }
            }
            r.detail = "miter is SAT";
            break;
        }
        default:
            r.status = EquivStatus::Inconclusive;
            r.detail = "SAT decision limit (" + std::to_string(decisionLimit) + ") reached";
    }
    return r;
#endif
}

namespace {
bool useExhaustive(const SimOptions& o, size_t nInputs) {
    if (o.mode == "exhaustive") return nInputs <= 30;
    if (o.mode == "random") return false;
    return nInputs <= o.exhaustiveLimit;
}

// Produces input words for patterns [base, base+64) either exhaustively (pattern index = counter) or
// randomly.
void fillWords(std::vector<uint64_t>& words, size_t nIn, uint64_t base, bool exhaustive, std::mt19937_64& rng,
               uint64_t& lanes, uint64_t total) {
    lanes = std::min<uint64_t>(64, total - base);
    for (size_t i = 0; i < nIn; ++i) {
        uint64_t w = 0;
        if (exhaustive) {
            for (uint64_t l = 0; l < lanes; ++l) w |= (((base + l) >> i) & 1ull) << l;
        } else {
            w = rng();
            if (base == 0) {
                w &= ~3ull;
                w |= 2ull;
            }  // lane 0: all zeros, lane 1: all ones
        }
        words[i] = w;
    }
}
}  // namespace

EquivResult simulateEquivalence(const Network& ref, const Network& impl, const SimOptions& opts) {
    Stopwatch sw;
    EquivResult r;
    Interface m = matchInterfaces(ref, impl);
    if (!m.error.empty()) return interfaceFailure("simulation", m.error);
    const size_t n = ref.inputs().size();
    r.exhaustive = useExhaustive(opts, n);
    r.method = r.exhaustive ? "exhaustive-simulation" : "random-simulation";
    uint64_t total = r.exhaustive ? (uint64_t{1} << n) : opts.randomVectors;
    std::mt19937_64 rng(opts.seed);
    std::vector<uint64_t> wa(n), wb(n);
    for (uint64_t base = 0; base < total; base += 64) {
        uint64_t lanes;
        fillWords(wa, n, base, r.exhaustive, rng, lanes, total);
        for (size_t i = 0; i < n; ++i) wb[m.inMap[i]] = wa[i];
        auto oa = simulate(ref, wa), ob = simulate(impl, wb);
        uint64_t laneMask = lanes >= 64 ? ~0ull : ((1ull << lanes) - 1);
        for (size_t o = 0; o < oa.size(); ++o) {
            uint64_t diff = (oa[o] ^ ob[m.outMap[o]]) & laneMask;
            if (!diff) continue;
            unsigned lane = static_cast<unsigned>(__builtin_ctzll(diff));
            std::vector<bool> assign(n);
            for (size_t i = 0; i < n; ++i) assign[i] = (wa[i] >> lane) & 1;
            r.status = EquivStatus::NotEquivalent;
            r.cex = makeCex(ref, impl, m, assign, o);
            r.vectors = base + lane + 1;
            r.detail = "output '" + r.cex.output + "' differs";
            r.seconds = sw.seconds();
            return r;
        }
    }
    r.vectors = total;
    r.status = r.exhaustive ? EquivStatus::ProvenEquivalent : EquivStatus::SimulationPassed;
    r.detail = r.exhaustive ? "all " + std::to_string(total) + " input combinations compared"
                            : std::to_string(total) + " seeded random vectors compared (not a proof)";
    r.seconds = sw.seconds();
    return r;
}

EquivResult simulateAgainstRtl(const RtlEvaluator& rtl, const Network& impl, const SimOptions& opts) {
    Stopwatch sw;
    EquivResult r;
    // Map impl bit positions to (port, offset) using the port list recorded at elaboration.
    struct Bit {
        size_t port;
        int off;
    };
    std::vector<Bit> inBits, outBits;
    std::map<std::string, size_t> inPort, outPort;
    for (size_t i = 0; i < rtl.inputs().size(); ++i) inPort[rtl.inputs()[i].name] = i;
    for (size_t i = 0; i < rtl.outputs().size(); ++i) outPort[rtl.outputs()[i].name] = i;
    for (const PortInfo& p : impl.ports())
        for (int o = 0; o < p.width; ++o)
            (p.isInput ? inBits : outBits).push_back({(p.isInput ? inPort : outPort).at(p.name), o});
    const size_t n = inBits.size();
    if (n != impl.inputs().size() || outBits.size() != impl.outputs().size()) {
        r.status = EquivStatus::Inconclusive;
        r.method = "rtl-simulation";
        r.detail = "port/bit mapping between RTL and netlist is inconsistent";
        return r;
    }
    r.exhaustive = useExhaustive(opts, n);
    r.method = r.exhaustive ? "exhaustive-simulation" : "random-simulation";
    uint64_t total = r.exhaustive ? (uint64_t{1} << n) : opts.randomVectors;
    std::mt19937_64 rng(opts.seed);
    std::vector<uint64_t> words(n);
    bool truncated = false;
    uint64_t done = 0;
    for (uint64_t base = 0; base < total; base += 64) {
        uint64_t lanes;
        fillWords(words, n, base, r.exhaustive, rng, lanes, total);
        auto got = simulate(impl, words);
        std::vector<uint64_t> expect(outBits.size(), 0);
        for (uint64_t l = 0; l < lanes; ++l) {
            std::vector<uint64_t> in(rtl.inputs().size(), 0);
            for (size_t i = 0; i < n; ++i) in[inBits[i].port] |= ((words[i] >> l) & 1ull) << inBits[i].off;
            auto out = rtl.eval(in);
            for (size_t o = 0; o < outBits.size(); ++o)
                expect[o] |= ((out[outBits[o].port] >> outBits[o].off) & 1ull) << l;
            if (opts.rtlTimeBudgetSeconds > 0 && sw.seconds() > opts.rtlTimeBudgetSeconds) {
                lanes = l + 1;  // the interpreter is slow on this design: stop with the vectors done so far
                truncated = true;
                break;
            }
        }
        uint64_t laneMask = lanes >= 64 ? ~0ull : ((1ull << lanes) - 1);
        for (size_t o = 0; o < outBits.size(); ++o) {
            uint64_t diff = (got[o] ^ expect[o]) & laneMask;
            if (!diff) continue;
            unsigned lane = static_cast<unsigned>(__builtin_ctzll(diff));
            r.status = EquivStatus::NotEquivalent;
            r.cex.valid = true;
            for (size_t i = 0; i < n; ++i)
                r.cex.inputs.emplace_back(std::string(impl.name(impl.inputs()[i])), (words[i] >> lane) & 1);
            r.cex.output = std::string(impl.name(impl.outputs()[o]));
            r.cex.expected = (expect[o] >> lane) & 1;
            r.cex.actual = (got[o] >> lane) & 1;
            r.vectors = base + lane + 1;
            r.detail = "RTL interpreter and netlist disagree on output '" + r.cex.output + "'";
            r.seconds = sw.seconds();
            return r;
        }
        done = base + lanes;
        if (truncated) break;
    }
    if (truncated) {
        r.exhaustive = false;
        r.vectors = done;
        r.status = EquivStatus::SimulationPassed;
        r.detail = "only " + std::to_string(done) + " of " + std::to_string(total) +
                   " vectors compared against the RTL interpreter: it is slow on this design and hit the " +
                   std::to_string(static_cast<int>(opts.rtlTimeBudgetSeconds)) +
                   " s budget (not a proof; raise verification.rtl_time_budget_seconds for more)";
        r.seconds = sw.seconds();
        return r;
    }
    r.vectors = total;
    r.status = r.exhaustive ? EquivStatus::ProvenEquivalent : EquivStatus::SimulationPassed;
    r.detail = r.exhaustive ? "all " + std::to_string(total) +
                                  " input combinations compared against the RTL interpreter"
                            : std::to_string(total) +
                                  " seeded random vectors compared against the RTL interpreter (not a proof)";
    r.seconds = sw.seconds();
    return r;
}

}  // namespace coreflow
