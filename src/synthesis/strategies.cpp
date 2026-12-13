#include "coreflow/synthesis/strategies.hpp"

#include <algorithm>
#include <unordered_map>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

const char* toString(Strategy s) {
    switch (s) {
        case Strategy::Basic:
            return "basic";
        case Strategy::Bdd:
            return "bdd";
        case Strategy::Aig:
            return "aig";
        case Strategy::Qm:
            return "qm";
        case Strategy::Hybrid:
            return "hybrid";
    }
    return "?";
}

Strategy strategyFromString(const std::string& s) {
    for (Strategy t : {Strategy::Basic, Strategy::Bdd, Strategy::Aig, Strategy::Qm, Strategy::Hybrid})
        if (s == toString(t)) return t;
    throw CoreFlowError("unknown strategy '" + s + "' (expected basic, bdd, aig, qm or hybrid)");
}

namespace {

class Engine {
  public:
    Engine(const OptimizationOptions& o, const CostFn& c, Objective obj, SynthesisStats& s, Logger* l)
        : opts_(o), cost_(c), obj_(obj), st_(s), log_(l) {}

    void event(const std::string& msg) {
        st_.events.push_back(msg);
        if (log_) log_->info(msg, "synthesis");
    }

    // ---------------------------------------------------------------- basic
    bool basic(Network& net, Cost& cur) {
        std::vector<PassSpec> passes;
        for (const PassSpec& p : allPasses())
            if (opts_.passEnabled(p.name)) passes.push_back(p);
        return runPasses(net, cur, passes, opts_.maxIterations);
    }
    /// Minimal tidy-up used after structural conversions (cost-gated like every other pass).
    bool cleanup(Network& net, Cost& cur) {
        std::vector<PassSpec> passes;
        for (const PassSpec& p : allPasses())
            if (p.name == "double_negation" || p.name == "structural_hashing" || p.name == "demorgan" ||
                p.name == "dead_logic")
                passes.push_back(p);
        return runPasses(net, cur, passes, 3);
    }
    bool runPasses(Network& net, Cost& cur, const std::vector<PassSpec>& passes, int maxIt) {
        Cost before = cur;
        PassManager pm(passes);
        auto r = pm.run(net, cost_, obj_, maxIt);
        st_.iterations = std::max(st_.iterations, r.iterations);
        st_.passRecords.insert(st_.passRecords.end(), r.records.begin(), r.records.end());
        cur = cost_(net);
        return isBetter(cur, before, obj_);
    }

    bool accept(Network& net, Cost& cur, Network cand, const std::string& what) {
        Cost c = cost_(cand);
        bool ok = isBetter(c, cur, obj_);
        event(what + ": area " + fixed(c.area) + " delay " + fixed(c.delay) + " cells " +
              std::to_string(c.gates) + (ok ? " -> accepted" : " -> rejected (not better than current)"));
        if (ok) {
            net = std::move(cand);
            cur = c;
        }
        return ok;
    }
    static std::string fixed(double v) {
        char b[32];
        std::snprintf(b, sizeof b, "%.2f", v);
        return b;
    }

    // ---------------------------------------------------------------- AIG
    /// Tries rewriting and balancing; returns true when the network improved.
    bool aigStep(Network& net, Cost& cur) {
        st_.aig.executed = true;
        Aig g = Aig::fromNetwork(net);
        if (st_.aig.andsBefore == 0) {
            st_.aig.andsBefore = g.numAnds();
            st_.aig.depthBefore = g.depth();
        }
        Aig rw = g.rewritten();
        Aig bal = rw.balanced();
        event("AIG: " + std::to_string(g.numAnds()) + " ANDs (depth " + std::to_string(g.depth()) +
              ") -> rewritten " + std::to_string(rw.numAnds()) + " (depth " + std::to_string(rw.depth()) +
              "), balanced " + std::to_string(bal.numAnds()) + " (depth " + std::to_string(bal.depth()) +
              ")");
        bool any = false;
        const Aig* best = &g;
        for (const Aig* cand : {&rw, &bal}) {
            Network n = cand->toNetwork();
            Cost cc = cost_(n);
            Cost cl = cc;
            cleanup(n, cl);
            if (accept(net, cur, std::move(n),
                       std::string("AIG candidate (") + (cand == &rw ? "rewritten" : "balanced") + ")")) {
                any = true;
                best = cand;
            }
        }
        if (any) {
            st_.aig.accepted = true;
            st_.aig.andsAfter = best->numAnds();
            st_.aig.depthAfter = best->depth();
            Json d = Json::object();
            Json nodes = Json::array();
            for (uint32_t v = 1; v < best->numVars() && v < 20000; ++v) {
                Json n = Json::object();
                n["id"] = v;
                if (best->isAnd(v)) {
                    n["fanin0"] = best->fanin0(v);
                    n["fanin1"] = best->fanin1(v);
                    n["level"] = best->level(v);
                } else
                    n["input"] = best->inputName(
                        static_cast<size_t>(std::find(best->inputVars().begin(), best->inputVars().end(), v) -
                                            best->inputVars().begin()));
                nodes.push(std::move(n));
            }
            d["literal_encoding"] = "literal = 2*id + complement";
            d["nodes"] = std::move(nodes);
            Json outs = Json::array();
            for (const auto& o : best->outputs()) {
                Json e = Json::object();
                e["name"] = o.name;
                e["literal"] = o.lit;
                outs.push(std::move(e));
            }
            d["outputs"] = std::move(outs);
            st_.aig.dump = std::move(d);
        } else if (st_.aig.andsAfter == 0) {
            st_.aig.andsAfter = st_.aig.andsBefore;
            st_.aig.depthAfter = st_.aig.depthBefore;
        }
        return any;
    }

    // ---------------------------------------------------------------- BDD (whole network)
    bool bddStep(Network& net, Cost& cur) {
        st_.bdd.executed = true;
        BddLimits lim{opts_.maxBddNodes, opts_.bddTimeLimitSeconds};
        struct Best {
            VarOrder order;
            size_t nodes = ~size_t{0};
            std::vector<size_t> levelToInput;
        } best{};
        for (VarOrder vo : {VarOrder::Natural, VarOrder::Reverse, VarOrder::Dependency}) {
            SynthesisStats::BddInfo::Try t;
            t.ordering = toString(vo);
            auto order = variableOrder(net, vo);
            try {
                Bdd mgr(static_cast<unsigned>(net.inputs().size()), lim);
                NetworkBdds nb = buildBdds(net, mgr, order);
                t.ok = true;
                t.nodes = mgr.sharedSize(nb.outputs);
                if (t.nodes < best.nodes) best = {vo, t.nodes, order};
            } catch (const BddLimitExceeded& e) {
                t.note = e.what();
                st_.bdd.limitHit = true;
            }
            st_.bdd.tries.push_back(t);
            event(std::string("BDD ordering '") + t.ordering +
                  "': " + (t.ok ? std::to_string(t.nodes) + " shared nodes" : t.note));
        }
        if (best.nodes == ~size_t{0}) return false;
        // rebuild the chosen manager and convert it to a MUX network
        Bdd mgr(static_cast<unsigned>(net.inputs().size()), lim);
        NetworkBdds nb = buildBdds(net, mgr, best.levelToInput);
        st_.bdd.ordering = toString(best.order);
        st_.bdd.sharedNodes = best.nodes;
        st_.bdd.managerNodes = mgr.nodeCount();
        st_.bdd.cacheHits = mgr.cacheHits();
        st_.bdd.cacheLookups = mgr.cacheLookups();
        Network cand;
        cand.copyInterfaceFrom(net);
        RuleSet rs;
        rs.constFold = rs.muxSimplify = rs.strash = rs.doubleNeg = true;
        NetBuilder b(cand, rs);
        std::vector<NodeId> levelNode(net.inputs().size());
        std::vector<NodeId> inNodes;
        for (NodeId in : net.inputs())
            inNodes.push_back(cand.addInput(std::string(net.name(in)), net.node(in).loc));
        for (size_t l = 0; l < levelNode.size(); ++l) levelNode[l] = inNodes[best.levelToInput[l]];
        std::unordered_map<BddRef, NodeId> memo;
        for (size_t i = 0; i < net.outputs().size(); ++i)
            cand.addOutput(std::string(net.name(net.outputs()[i])),
                           bddToNodes(b, mgr, nb.outputs[i], levelNode, memo));
        cand.eliminateDead();
        cand = cand.compacted();
        Cost cc = cost_(cand);
        cleanup(cand, cc);
        // dump (only when the diagram is small enough to be useful)
        if (best.nodes <= 5000) {
            Json d = Json::object();
            Json order = Json::array();
            for (size_t l = 0; l < best.levelToInput.size(); ++l)
                order.push(std::string(net.name(net.inputs()[best.levelToInput[l]])));
            d["variable_order"] = std::move(order);
            Json nodes = Json::array();
            std::vector<BddRef> stack(nb.outputs.begin(), nb.outputs.end());
            std::vector<uint8_t> seen(mgr.nodeCount() + 2, 0);
            while (!stack.empty()) {
                BddRef f = stack.back();
                stack.pop_back();
                if (f <= kBddTrue || seen[f]) continue;
                seen[f] = 1;
                Json n = Json::object();
                n["id"] = f;
                n["var"] = std::string(net.name(net.inputs()[best.levelToInput[mgr.level(f)]]));
                n["low"] = mgr.low(f);
                n["high"] = mgr.high(f);
                nodes.push(std::move(n));
                stack.push_back(mgr.low(f));
                stack.push_back(mgr.high(f));
            }
            d["terminals"] = "0 = false, 1 = true";
            d["nodes"] = std::move(nodes);
            Json roots = Json::array();
            for (size_t i = 0; i < nb.outputs.size(); ++i) {
                Json e = Json::object();
                e["output"] = std::string(net.name(net.outputs()[i]));
                e["root"] = nb.outputs[i];
                roots.push(std::move(e));
            }
            d["outputs"] = std::move(roots);
            st_.bdd.dump = std::move(d);
        }
        bool ok = accept(net, cur, std::move(cand),
                         std::string("BDD candidate (order ") + st_.bdd.ordering + ", " +
                             std::to_string(best.nodes) + " nodes)");
        st_.bdd.accepted = ok;
        return ok;
    }

    // ---------------------------------------------------------------- cone-level resynthesis
    static Network withDriver(
        const Network& cur, size_t outIdx,
        const std::function<NodeId(Network&, const std::vector<NodeId>&, NodeId)>& build) {
        Network n = cur;
        NodeId out = n.outputs()[outIdx];
        NodeId drv = n.driverOf(out);
        std::vector<NodeId> support = n.supportOf(drv);
        NodeId root = build(n, support, drv);
        n.setOutputDriver(out, root);
        n.eliminateDead();
        return n.compacted();
    }

    /// Every cone attempt maps the whole design to price the change, so the total time spent on cones is
    /// capped.
    struct ConeTimer {
        explicit ConeTimer(Engine& e) : e_(e), t0_(e.coneClock_.seconds()) {}
        ~ConeTimer() { e_.coneSpent_ += e_.coneClock_.seconds() - t0_; }
        Engine& e_;
        double t0_;
    };
    bool coneBudgetExhausted(const char* what) {
        if (coneSpent_ <= opts_.coneTimeBudgetSeconds) return false;
        if (!coneBudgetReported_) {
            coneBudgetReported_ = true;
            event(std::string("cone resynthesis (QM/BDD) stopped after ") + fixed(coneSpent_) +
                  " s: time budget reached (" + what +
                  "); raise optimization.cone_time_budget_seconds to continue");
        }
        return true;
    }
    Stopwatch coneClock_;
    double coneSpent_ = 0;
    bool coneBudgetReported_ = false;

    bool qmCones(Network& net, Cost& cur) {
        st_.qm.executed = true;
        bool any = false;
        for (size_t oi = 0; oi < net.outputs().size(); ++oi) {
            if (coneBudgetExhausted("QM")) break;
            ConeTimer coneTimer(*this);
            NodeId drv = net.driverOf(net.outputs()[oi]);
            if (!isGate(net.type(drv))) continue;
            auto support = net.supportOf(drv);
            if (support.size() > opts_.maxQmInputs) {
                ++st_.qm.conesSkippedTooLarge;
                continue;
            }
            ++st_.qm.conesTried;
            QmResult info;
            Network cand = withDriver(net, oi, [&](Network& n, const std::vector<NodeId>& sup, NodeId d) {
                RuleSet rs;
                rs.constFold = rs.doubleNeg = rs.strash = true;
                NetBuilder b(n, rs);
                return buildMinimized(b, coneTruthTable(n, d, sup), sup, &info);
            });
            Json rec = Json::object();
            rec["output"] = std::string(net.name(net.outputs()[oi]));
            rec["inputs"] = support.size();
            rec["prime_implicants"] = info.primes.size();
            rec["essential_primes"] = info.essentials.size();
            rec["cover_terms"] = info.cover.size();
            rec["cover_literals"] = info.literals;
            rec["exact_cover"] = info.exactCover;
            Json terms = Json::array();
            for (const auto& t : info.cover) {
                std::string s;
                for (size_t i = 0; i < support.size(); ++i) {
                    if ((t.mask >> i) & 1) continue;
                    s += std::string(net.name(support[i])) + (((t.value >> i) & 1) ? "" : "'") + " ";
                }
                if (!s.empty()) s.pop_back();
                terms.push(s.empty() ? std::string("1") : s);
            }
            rec["terms"] = std::move(terms);
            st_.qm.primes += info.primes.size();
            st_.qm.essentials += info.essentials.size();
            bool ok = accept(net, cur, std::move(cand),
                             "QM cone '" + std::string(net.name(net.outputs()[oi])) + "' (" +
                                 std::to_string(support.size()) + " inputs, " +
                                 std::to_string(info.primes.size()) + " primes)");
            rec["accepted"] = ok;
            st_.qm.cones.push(std::move(rec));
            if (ok) {
                ++st_.qm.conesReplaced;
                any = true;
            }
        }
        return any;
    }

    bool bddCones(Network& net, Cost& cur) {
        st_.bdd.executed = true;
        bool any = false;
        BddLimits lim{std::min<size_t>(opts_.maxBddNodes, 50000), std::min(opts_.bddTimeLimitSeconds, 2.0)};
        for (size_t oi = 0; oi < net.outputs().size(); ++oi) {
            if (coneBudgetExhausted("BDD")) break;
            ConeTimer coneTimer(*this);
            NodeId drv = net.driverOf(net.outputs()[oi]);
            if (!isGate(net.type(drv))) continue;
            auto support = net.supportOf(drv);
            if (support.size() > opts_.maxBddConeInputs || support.empty()) continue;
            ++st_.bdd.conesTried;
            try {
                Network cand = withDriver(net, oi, [&](Network& n, const std::vector<NodeId>& sup, NodeId d) {
                    const unsigned k = static_cast<unsigned>(sup.size());
                    NodeId best = kInvalidNode;
                    size_t bestSize = ~size_t{0};
                    // try natural and reverse order, keep the smaller diagram
                    for (int rev = 0; rev < 2; ++rev) {
                        Bdd mgr(k, lim);
                        std::vector<BddRef> val(n.size(), kBddFalse);
                        for (unsigned i = 0; i < k; ++i) val[sup[i]] = mgr.var(rev ? k - 1 - i : i);
                        for (NodeId id : n.faninCone(d)) {
                            const Node& nd = n.node(id);
                            if (nd.type == NodeType::Input) continue;
                            if (nd.type == NodeType::Constant) {
                                val[id] = nd.constValue ? kBddTrue : kBddFalse;
                                continue;
                            }
                            val[id] = mgr.apply(nd.type, val[nd.fanin[0]],
                                                nd.nfanin > 1 ? val[nd.fanin[1]] : kBddFalse,
                                                nd.nfanin > 2 ? val[nd.fanin[2]] : kBddFalse);
                        }
                        size_t sz = mgr.sharedSize({val[d]});
                        if (sz >= bestSize) continue;
                        bestSize = sz;
                        RuleSet rs;
                        rs.constFold = rs.muxSimplify = rs.doubleNeg = rs.strash = true;
                        // build into a scratch builder lazily: only the best diagram is materialised
                        NetBuilder b(n, rs);
                        std::vector<NodeId> levelNode(k);
                        for (unsigned i = 0; i < k; ++i) levelNode[rev ? k - 1 - i : i] = sup[i];
                        std::unordered_map<BddRef, NodeId> memo;
                        best = bddToNodes(b, mgr, val[d], levelNode, memo);
                    }
                    return best;
                });
                if (accept(net, cur, std::move(cand),
                           "BDD cone '" + std::string(net.name(net.outputs()[oi])) + "' (" +
                               std::to_string(support.size()) + " inputs)")) {
                    ++st_.bdd.conesReplaced;
                    any = true;
                }
            } catch (const BddLimitExceeded&) {
                st_.bdd.limitHit = true;
                event("BDD cone '" + std::string(net.name(net.outputs()[oi])) + "' skipped: limit exceeded");
            }
        }
        return any;
    }

  private:
    const OptimizationOptions& opts_;
    const CostFn& cost_;
    Objective obj_;
    SynthesisStats& st_;
    Logger* log_;
};

}  // namespace

Network synthesize(const Network& lowered, Strategy strategy, const OptimizationOptions& opts,
                   const CostFn& cost, Objective objective, SynthesisStats& stats, Logger* log) {
    stats.strategy = strategy;
    stats.objective = objective;
    Network net = lowered;
    Cost cur = cost(net);
    stats.initial = cur;
    stats.gatesInitial = net.gateCount();
    stats.depthInitial = net.depth();
    Engine e(opts, cost, objective, stats, log);
    e.event(std::string("strategy '") + toString(strategy) + "', objective '" + toString(objective) +
            "', initial cost: area " + Engine::fixed(cur.area) + ", delay " + Engine::fixed(cur.delay) +
            ", cells " + std::to_string(cur.gates));

    auto fallbackBasic = [&](const std::string& why) {
        stats.fallback = why + "; fell back to the basic strategy";
        e.event(stats.fallback);
        e.basic(net, cur);
    };

    switch (strategy) {
        case Strategy::Basic:
            e.basic(net, cur);
            break;
        case Strategy::Aig:
            if (!e.aigStep(net, cur)) fallbackBasic("AIG optimisation did not improve the cost");
            break;
        case Strategy::Bdd:
            if (!e.bddStep(net, cur)) {
                if (stats.bdd.limitHit && stats.bdd.sharedNodes == 0) {
                    stats.fallback = "BDD size limit exceeded; fell back to the AIG strategy";
                    e.event(stats.fallback);
                    if (!e.aigStep(net, cur)) fallbackBasic("AIG fallback did not improve the cost");
                } else {
                    fallbackBasic("BDD result was not better than the input network");
                }
            }
            break;
        case Strategy::Qm:
            if (!e.qmCones(net, cur)) fallbackBasic("Quine-McCluskey found no improving cone");
            break;
        case Strategy::Hybrid: {
            e.basic(net, cur);
            for (int it = 0; it < std::max(1, opts.maxIterations); ++it) {
                Cost before = cur;
                if (opts.useAig) e.aigStep(net, cur);
                e.qmCones(net, cur);
                if (opts.useBdd) e.bddCones(net, cur);
                e.basic(net, cur);
                if (!isBetter(cur, before, objective)) break;
            }
            break;
        }
    }
    stats.final = cur;
    stats.gatesFinal = net.gateCount();
    stats.depthFinal = net.depth();
    e.event("final cost: area " + Engine::fixed(cur.area) + ", delay " + Engine::fixed(cur.delay) +
            ", cells " + std::to_string(cur.gates));
    return net;
}

Json toJson(const SynthesisStats& s) {
    Json j = Json::object();
    j["strategy"] = toString(s.strategy);
    j["objective"] = toString(s.objective);
    j["initial"] = toJson(s.initial);
    j["final"] = toJson(s.final);
    j["boolean_gates_initial"] = s.gatesInitial;
    j["boolean_gates_final"] = s.gatesFinal;
    j["iterations"] = s.iterations;
    if (!s.fallback.empty()) j["fallback"] = s.fallback;
    Json passes = Json::array();
    for (const auto& r : s.passRecords) {
        Json p = Json::object();
        p["pass"] = r.pass;
        p["iteration"] = r.iteration;
        p["accepted"] = r.accepted;
        p["area_before"] = r.before.area;
        p["area_after"] = r.after.area;
        p["gates_before"] = r.nodesBefore;
        p["gates_after"] = r.nodesAfter;
        passes.push(std::move(p));
    }
    j["passes"] = std::move(passes);
    if (s.bdd.executed) {
        Json b = Json::object();
        b["limit_hit"] = s.bdd.limitHit;
        b["accepted"] = s.bdd.accepted;
        b["chosen_ordering"] = s.bdd.ordering;
        b["shared_nodes"] = s.bdd.sharedNodes;
        b["manager_nodes"] = s.bdd.managerNodes;
        b["cache_hits"] = s.bdd.cacheHits;
        b["cache_lookups"] = s.bdd.cacheLookups;
        b["cones_tried"] = s.bdd.conesTried;
        b["cones_replaced"] = s.bdd.conesReplaced;
        Json t = Json::array();
        for (const auto& x : s.bdd.tries) {
            Json e = Json::object();
            e["ordering"] = x.ordering;
            e["completed"] = x.ok;
            e["nodes"] = x.nodes;
            if (!x.note.empty()) e["note"] = x.note;
            t.push(std::move(e));
        }
        b["orderings_tried"] = std::move(t);
        j["bdd"] = std::move(b);
    }
    if (s.aig.executed) {
        Json a = Json::object();
        a["accepted"] = s.aig.accepted;
        a["ands_before"] = s.aig.andsBefore;
        a["ands_after"] = s.aig.andsAfter;
        a["depth_before"] = s.aig.depthBefore;
        a["depth_after"] = s.aig.depthAfter;
        j["aig"] = std::move(a);
    }
    if (s.qm.executed) {
        Json q = Json::object();
        q["cones_tried"] = s.qm.conesTried;
        q["cones_replaced"] = s.qm.conesReplaced;
        q["cones_skipped_too_many_inputs"] = s.qm.conesSkippedTooLarge;
        q["prime_implicants"] = s.qm.primes;
        q["essential_primes"] = s.qm.essentials;
        j["qm"] = std::move(q);
    }
    Json ev = Json::array();
    for (const auto& e : s.events) ev.push(e);
    j["events"] = std::move(ev);
    return j;
}

}  // namespace coreflow
