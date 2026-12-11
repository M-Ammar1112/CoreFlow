#include "coreflow/synthesis/aig.hpp"

#include <algorithm>
#include <queue>

#include "coreflow/ir/builder.hpp"

namespace coreflow {

Aig::Aig() {
    nodes_.push_back({0, 0, 0, true});
}  // variable 0: constant

Lit Aig::addInput(std::string name) {
    ANode n;
    n.isInput = true;
    nodes_.push_back(n);
    auto v = static_cast<uint32_t>(nodes_.size() - 1);
    inputs_.push_back(v);
    inputNames_.push_back(std::move(name));
    return v << 1;
}

Lit Aig::mkAnd(Lit a, Lit b) {
    if (a > b) std::swap(a, b);
    if (a == kLitFalse) return kLitFalse;
    if (a == kLitTrue) return b;
    if (a == b) return a;
    if (a == litNot(b)) return kLitFalse;

    // ---- two-level local rewriting (operands are single AND nodes or their complements)
    auto isAndLit = [&](Lit l) { return isAnd(litVar(l)); };
    for (int pass = 0; pass < 2; ++pass) {
        Lit x = pass == 0 ? a : b;  // the operand being opened up
        Lit o = pass == 0 ? b : a;  // the other operand
        if (!isAndLit(x)) continue;
        Lit p = nodes_[litVar(x)].f0, q = nodes_[litVar(x)].f1;
        if (!litIsCompl(x)) {
            if (o == p || o == q) return x;                          // (p&q)&p = p&q
            if (o == litNot(p) || o == litNot(q)) return kLitFalse;  // (p&q)&~p = 0
        } else {
            if (o == p) return mkAnd(o, litNot(q));  // ~(p&q)&p = p&~q
            if (o == q) return mkAnd(o, litNot(p));
            if (o == litNot(p) || o == litNot(q)) return o;  // ~(p&q)&~p = ~p
        }
    }
    if (isAndLit(a) && isAndLit(b)) {
        Lit ap = nodes_[litVar(a)].f0, aq = nodes_[litVar(a)].f1, bp = nodes_[litVar(b)].f0,
            bq = nodes_[litVar(b)].f1;
        bool ac = litIsCompl(a), bc = litIsCompl(b);
        if (!ac && !bc) {
            if (ap == litNot(bp) || ap == litNot(bq) || aq == litNot(bp) || aq == litNot(bq))
                return kLitFalse;
            // (x&y)&(x&z) -> (x&y)&z
            if (ap == bp) return mkAnd(a, bq);
            if (ap == bq) return mkAnd(a, bp);
            if (aq == bp) return mkAnd(a, bq);
            if (aq == bq) return mkAnd(a, bp);
        } else if (!ac && bc) {  // (x&y) & ~(p&q): if x or y is one of p,q the rest is negated
            if (ap == bp) return mkAnd(a, litNot(bq));
            if (ap == bq) return mkAnd(a, litNot(bp));
            if (aq == bp) return mkAnd(a, litNot(bq));
            if (aq == bq) return mkAnd(a, litNot(bp));
        } else if (ac && !bc) {
            if (bp == ap) return mkAnd(b, litNot(aq));
            if (bp == aq) return mkAnd(b, litNot(ap));
            if (bq == ap) return mkAnd(b, litNot(aq));
            if (bq == aq) return mkAnd(b, litNot(ap));
        }
    }

    auto key = std::make_pair(a, b);
    if (auto it = hash_.find(key); it != hash_.end()) return it->second << 1;
    ANode n;
    n.f0 = a;
    n.f1 = b;
    n.level = 1 + std::max(nodes_[litVar(a)].level, nodes_[litVar(b)].level);
    nodes_.push_back(n);
    auto v = static_cast<uint32_t>(nodes_.size() - 1);
    hash_.emplace(key, v);
    return v << 1;
}

unsigned Aig::depth() const {
    unsigned d = 0;
    for (const auto& o : outputs_) d = std::max(d, nodes_[litVar(o.lit)].level);
    return d;
}

AigStats Aig::stats() const {
    return {numInputs(), numAnds(), outputs_.size(), depth()};
}

std::vector<uint32_t> Aig::fanoutCounts() const {
    std::vector<uint32_t> fo(nodes_.size(), 0);
    for (uint32_t v = 1; v < nodes_.size(); ++v)
        if (!nodes_[v].isInput) {
            ++fo[litVar(nodes_[v].f0)];
            ++fo[litVar(nodes_[v].f1)];
        }
    for (const auto& o : outputs_) ++fo[litVar(o.lit)];
    return fo;
}

Aig Aig::fromNetwork(const Network& net) {
    Aig g;
    g.moduleName = net.moduleName();
    g.ports = net.ports();
    g.registers = net.registers();
    std::vector<Lit> lit(net.size(), kLitFalse);
    for (NodeId in : net.inputs()) lit[in] = g.addInput(std::string(net.name(in)));
    for (NodeId id : net.topologicalOrder()) {
        const Node& n = net.node(id);
        auto f = [&](unsigned i) { return lit[n.fanin[i]]; };
        switch (n.type) {
            case NodeType::Input:
                break;
            case NodeType::Constant:
                lit[id] = n.constValue ? kLitTrue : kLitFalse;
                break;
            case NodeType::Output:
            case NodeType::Buffer:
                lit[id] = f(0);
                break;
            case NodeType::Not:
                lit[id] = litNot(f(0));
                break;
            case NodeType::And:
                lit[id] = g.mkAnd(f(0), f(1));
                break;
            case NodeType::Or:
                lit[id] = g.mkOr(f(0), f(1));
                break;
            case NodeType::Nand:
                lit[id] = litNot(g.mkAnd(f(0), f(1)));
                break;
            case NodeType::Nor:
                lit[id] = litNot(g.mkOr(f(0), f(1)));
                break;
            case NodeType::Xor:
                lit[id] = g.mkXor(f(0), f(1));
                break;
            case NodeType::Xnor:
                lit[id] = litNot(g.mkXor(f(0), f(1)));
                break;
            case NodeType::Mux:
                lit[id] = g.mkMux(f(0), f(1), f(2));
                break;
        }
    }
    for (NodeId o : net.outputs()) g.addOutput(std::string(net.name(o)), lit[o]);
    return g;
}

Network Aig::toNetwork() const {
    Network out;
    out.setModuleName(moduleName);
    out.ports() = ports;
    out.registers() = registers;
    RuleSet rs;
    rs.constFold = rs.doubleNeg = rs.strash = true;
    NetBuilder b(out, rs);
    std::vector<NodeId> val(nodes_.size(), kInvalidNode);  // node for the positive literal of each variable
    val[0] = out.addConst(false);
    for (size_t i = 0; i < inputs_.size(); ++i) val[inputs_[i]] = out.addInput(inputNames_[i]);
    auto fo = fanoutCounts();
    auto sig = [&](Lit l) { return litIsCompl(l) ? b.mkNot(val[litVar(l)]) : val[litVar(l)]; };

    // reachable set (dead AND nodes are skipped)
    std::vector<uint8_t> live(nodes_.size(), 0);
    std::vector<uint32_t> stack;
    for (const auto& o : outputs_) stack.push_back(litVar(o.lit));
    while (!stack.empty()) {
        uint32_t v = stack.back();
        stack.pop_back();
        if (live[v]) continue;
        live[v] = 1;
        if (isAnd(v)) {
            stack.push_back(litVar(nodes_[v].f0));
            stack.push_back(litVar(nodes_[v].f1));
        }
    }
    std::vector<uint8_t> absorbed(nodes_.size(), 0);  // AND nodes folded into an XOR/MUX pattern
    // pass 1: find patterns n = AND(~x, ~y), x = AND(s, a), y = AND(~s, b), both used only by n
    struct Pat {
        bool ok = false;
        Lit s = 0, d1 = 0, d0 = 0;
    };
    std::vector<Pat> pat(nodes_.size());
    for (uint32_t v = 1; v < nodes_.size(); ++v) {
        if (!live[v] || !isAnd(v)) continue;
        Lit l0 = nodes_[v].f0, l1 = nodes_[v].f1;
        if (!litIsCompl(l0) || !litIsCompl(l1)) continue;
        uint32_t xv = litVar(l0), yv = litVar(l1);
        if (!isAnd(xv) || !isAnd(yv) || xv == yv || fo[xv] != 1 || fo[yv] != 1) continue;
        Lit xs[2] = {nodes_[xv].f0, nodes_[xv].f1}, ys[2] = {nodes_[yv].f0, nodes_[yv].f1};
        for (int i = 0; i < 2 && !pat[v].ok; ++i)
            for (int j = 0; j < 2; ++j)
                if (xs[i] == litNot(ys[j])) {
                    pat[v] = {true, xs[i], xs[1 - i], ys[1 - j]};
                    absorbed[xv] = absorbed[yv] = 1;
                    break;
                }
    }
    for (uint32_t v = 1; v < nodes_.size(); ++v) {
        if (!live[v] || !isAnd(v) || absorbed[v]) continue;
        if (pat[v].ok) {
            Lit s = pat[v].s, d1 = pat[v].d1, d0 = pat[v].d0;
            if (d1 == litNot(d0)) {  // n = s ^ d1
                NodeId x = b.mkXor(val[litVar(s)], val[litVar(d1)]);
                val[v] = (litIsCompl(s) ^ litIsCompl(d1)) ? b.mkNot(x) : x;
            } else {  // n = ~(s ? d1 : d0)
                val[v] = b.mkNot(b.mkMux(sig(s), sig(d0), sig(d1)));
            }
        } else {
            val[v] = b.mkAnd(sig(nodes_[v].f0), sig(nodes_[v].f1));
        }
    }
    for (const auto& o : outputs_) out.addOutput(o.name, sig(o.lit));
    out.eliminateDead();
    return out.compacted();
}

Aig Aig::rewritten(int maxRounds) const {
    Aig cur = *this;
    for (int r = 0; r < maxRounds; ++r) {
        Aig next;
        next.moduleName = cur.moduleName;
        next.ports = cur.ports;
        next.registers = cur.registers;
        std::vector<Lit> map(cur.nodes_.size(), kLitFalse);
        for (size_t i = 0; i < cur.inputs_.size(); ++i)
            map[cur.inputs_[i]] = next.addInput(cur.inputNames_[i]);
        auto m = [&](Lit l) { return map[litVar(l)] ^ (l & 1u); };
        for (uint32_t v = 1; v < cur.nodes_.size(); ++v)
            if (cur.isAnd(v)) map[v] = next.mkAnd(m(cur.nodes_[v].f0), m(cur.nodes_[v].f1));
        for (const auto& o : cur.outputs_) next.addOutput(o.name, m(o.lit));
        // drop unreachable nodes by one more rebuild from the outputs only
        Aig swept;
        swept.moduleName = next.moduleName;
        swept.ports = next.ports;
        swept.registers = next.registers;
        std::vector<Lit> map2(next.nodes_.size(), kLitFalse);
        std::vector<uint8_t> need(next.nodes_.size(), 0);
        std::vector<uint32_t> st;
        for (const auto& o : next.outputs_) st.push_back(litVar(o.lit));
        while (!st.empty()) {
            uint32_t v = st.back();
            st.pop_back();
            if (need[v]) continue;
            need[v] = 1;
            if (next.isAnd(v)) {
                st.push_back(litVar(next.nodes_[v].f0));
                st.push_back(litVar(next.nodes_[v].f1));
            }
        }
        for (size_t i = 0; i < next.inputs_.size(); ++i)
            map2[next.inputs_[i]] = swept.addInput(next.inputNames_[i]);
        auto m2 = [&](Lit l) { return map2[litVar(l)] ^ (l & 1u); };
        for (uint32_t v = 1; v < next.nodes_.size(); ++v)
            if (need[v] && next.isAnd(v)) map2[v] = swept.mkAnd(m2(next.nodes_[v].f0), m2(next.nodes_[v].f1));
        for (const auto& o : next.outputs_) swept.addOutput(o.name, m2(o.lit));
        bool same = swept.numAnds() == cur.numAnds();
        cur = std::move(swept);
        if (same && r > 0) break;
    }
    return cur;
}

Aig Aig::balanced() const {
    Aig out;
    out.moduleName = moduleName;
    out.ports = ports;
    out.registers = registers;
    auto fo = fanoutCounts();
    std::vector<Lit> map(nodes_.size(), kLitFalse);
    std::vector<uint8_t> done(nodes_.size(), 0);
    for (size_t i = 0; i < inputs_.size(); ++i) {
        map[inputs_[i]] = out.addInput(inputNames_[i]);
        done[inputs_[i]] = 1;
    }
    done[0] = 1;

    // collect the leaves of the AND super-gate rooted at `root` (positive edges into single-fanout ANDs are
    // expanded)
    auto collect = [&](uint32_t root, std::vector<Lit>& leaves) {
        std::vector<Lit> st{nodes_[root].f1, nodes_[root].f0};
        while (!st.empty()) {
            Lit l = st.back();
            st.pop_back();
            uint32_t v = litVar(l);
            if (!litIsCompl(l) && isAnd(v) && fo[v] == 1) {
                st.push_back(nodes_[v].f1);
                st.push_back(nodes_[v].f0);
            } else
                leaves.push_back(l);
        }
    };
    // iterative DFS so that leaves are built before the node that uses them
    for (uint32_t top = 1; top < nodes_.size(); ++top) {
        if (!isAnd(top) || done[top]) continue;
        std::vector<uint32_t> stack{top};
        while (!stack.empty()) {
            uint32_t v = stack.back();
            if (done[v]) {
                stack.pop_back();
                continue;
            }
            std::vector<Lit> leaves;
            collect(v, leaves);
            bool ready = true;
            for (Lit l : leaves)
                if (!done[litVar(l)]) {
                    stack.push_back(litVar(l));
                    ready = false;
                }
            if (!ready) continue;
            using Item = std::pair<unsigned, Lit>;  // (level, literal in `out`)
            std::priority_queue<Item, std::vector<Item>, std::greater<>> pq;
            for (Lit l : leaves) {
                Lit ml = map[litVar(l)] ^ (l & 1u);
                pq.push({out.nodes_[litVar(ml)].level, ml});
            }
            while (pq.size() > 1) {
                Lit a = pq.top().second;
                pq.pop();
                Lit b = pq.top().second;
                pq.pop();
                Lit r = out.mkAnd(a, b);
                pq.push({out.nodes_[litVar(r)].level, r});
            }
            map[v] = pq.top().second;
            done[v] = 1;
            stack.pop_back();
        }
    }
    for (const auto& o : outputs_) out.addOutput(o.name, map[litVar(o.lit)] ^ (o.lit & 1u));
    return out.rewritten(1);
}

}  // namespace coreflow
