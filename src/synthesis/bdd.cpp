#include "coreflow/synthesis/bdd.hpp"

#include <algorithm>
#include <numeric>

namespace coreflow {

Bdd::Bdd(unsigned numVars, BddLimits limits) : numVars_(numVars), limits_(limits) {
    nodes_.push_back({numVars, 0, 0});  // false terminal sits below every variable
    nodes_.push_back({numVars, 1, 1});  // true terminal
}

void Bdd::checkLimits() {
    if (nodes_.size() > limits_.maxNodes + 2)
        throw BddLimitExceeded("BDD node limit of " + std::to_string(limits_.maxNodes) + " exceeded");
    if ((++ticks_ & 0x3FF) == 0 && clock_.seconds() > limits_.maxSeconds)
        throw BddLimitExceeded("BDD runtime limit of " + std::to_string(limits_.maxSeconds) + " s exceeded");
}

BddRef Bdd::mk(unsigned level, BddRef lo, BddRef hi) {
    if (lo == hi) return lo;  // reduction rule
    Key3 key{level, lo, hi};
    auto it = unique_.find(key);
    if (it != unique_.end()) return it->second;
    checkLimits();
    nodes_.push_back({level, lo, hi});
    auto ref = static_cast<BddRef>(nodes_.size() - 1);
    unique_.emplace(key, ref);
    return ref;
}

BddRef Bdd::var(unsigned level) {
    return mk(level, kBddFalse, kBddTrue);
}

BddRef Bdd::ite(BddRef f, BddRef g, BddRef h) {
    if (f == kBddTrue) return g;
    if (f == kBddFalse) return h;
    if (g == h) return g;
    if (g == kBddTrue && h == kBddFalse) return f;
    Key3 key{f, g, h};
    ++cacheLookups_;
    if (auto it = cache_.find(key); it != cache_.end()) {
        ++cacheHits_;
        return it->second;
    }
    checkLimits();
    unsigned top = std::min({nodes_[f].level, nodes_[g].level, nodes_[h].level});
    auto cof = [&](BddRef x, bool hiBranch) {
        return nodes_[x].level == top ? (hiBranch ? nodes_[x].hi : nodes_[x].lo) : x;
    };
    BddRef t = ite(cof(f, true), cof(g, true), cof(h, true));
    BddRef e = ite(cof(f, false), cof(g, false), cof(h, false));
    BddRef r = mk(top, e, t);
    cache_.emplace(key, r);
    return r;
}

BddRef Bdd::apply(NodeType op, BddRef f, BddRef g, BddRef h) {
    switch (op) {
        case NodeType::Buffer:
        case NodeType::Output:
            return f;
        case NodeType::Not:
            return notOp(f);
        case NodeType::And:
            return andOp(f, g);
        case NodeType::Or:
            return orOp(f, g);
        case NodeType::Xor:
            return xorOp(f, g);
        case NodeType::Nand:
            return notOp(andOp(f, g));
        case NodeType::Nor:
            return notOp(orOp(f, g));
        case NodeType::Xnor:
            return notOp(xorOp(f, g));
        case NodeType::Mux:
            return ite(f, h, g);  // fanin order: select, data0, data1
        default:
            return kBddFalse;
    }
}

bool Bdd::eval(BddRef f, const std::vector<bool>& byLevel) const {
    while (f > kBddTrue) f = byLevel[nodes_[f].level] ? nodes_[f].hi : nodes_[f].lo;
    return f == kBddTrue;
}

std::optional<std::vector<bool>> Bdd::anySat(BddRef f) const {
    if (f == kBddFalse) return std::nullopt;
    std::vector<bool> a(numVars_, false);
    while (f > kBddTrue) {
        const BNode& n = nodes_[f];
        if (n.hi != kBddFalse) {
            a[n.level] = true;
            f = n.hi;
        } else
            f = n.lo;
    }
    return a;
}

size_t Bdd::sharedSize(const std::vector<BddRef>& roots) const {
    std::vector<uint8_t> seen(nodes_.size(), 0);
    std::vector<BddRef> stack;
    size_t count = 0;
    for (BddRef r : roots) stack.push_back(r);
    while (!stack.empty()) {
        BddRef f = stack.back();
        stack.pop_back();
        if (f <= kBddTrue || seen[f]) continue;
        seen[f] = 1;
        ++count;
        stack.push_back(nodes_[f].lo);
        stack.push_back(nodes_[f].hi);
    }
    return count;
}

const char* toString(VarOrder o) {
    switch (o) {
        case VarOrder::Natural:
            return "natural";
        case VarOrder::Reverse:
            return "reverse";
        case VarOrder::Dependency:
            return "dependency";
    }
    return "?";
}

std::vector<size_t> variableOrder(const Network& net, VarOrder order) {
    const size_t n = net.inputs().size();
    std::vector<size_t> lv(n);
    std::iota(lv.begin(), lv.end(), size_t{0});
    if (order == VarOrder::Natural) return lv;
    if (order == VarOrder::Reverse) {
        std::reverse(lv.begin(), lv.end());
        return lv;
    }
    // Dependency-based: depth-first walk from each output, inputs are placed in order of first encounter.
    std::vector<size_t> inputIndex(net.size(), n);
    for (size_t i = 0; i < n; ++i) inputIndex[net.inputs()[i]] = i;
    std::vector<uint8_t> seenNode(net.size(), 0), placed(n, 0);
    std::vector<size_t> result;
    for (NodeId o : net.outputs()) {
        std::vector<NodeId> stack{o};
        while (!stack.empty()) {
            NodeId id = stack.back();
            stack.pop_back();
            if (seenNode[id]) continue;
            seenNode[id] = 1;
            if (net.type(id) == NodeType::Input) {
                size_t idx = inputIndex[id];
                if (!placed[idx]) {
                    placed[idx] = 1;
                    result.push_back(idx);
                }
                continue;
            }
            auto fi = net.fanin(id);
            for (size_t k = fi.size(); k-- > 0;) stack.push_back(fi[k]);  // first fan-in is visited first
        }
    }
    for (size_t i = 0; i < n; ++i)
        if (!placed[i]) result.push_back(i);
    return result;
}

NetworkBdds buildBdds(const Network& net, Bdd& mgr, const std::vector<size_t>& levelToInput) {
    NetworkBdds r;
    r.levelToInput = levelToInput;
    r.inputToLevel.assign(net.inputs().size(), 0);
    for (size_t l = 0; l < levelToInput.size(); ++l)
        r.inputToLevel[levelToInput[l]] = static_cast<unsigned>(l);
    std::vector<BddRef> val(net.size(), kBddFalse);
    for (size_t i = 0; i < net.inputs().size(); ++i) val[net.inputs()[i]] = mgr.var(r.inputToLevel[i]);
    for (NodeId id : net.topologicalOrder()) {
        const Node& n = net.node(id);
        switch (n.type) {
            case NodeType::Input:
                break;
            case NodeType::Constant:
                val[id] = n.constValue ? kBddTrue : kBddFalse;
                break;
            default: {
                BddRef a = val[n.fanin[0]];
                BddRef b = n.nfanin > 1 ? val[n.fanin[1]] : kBddFalse;
                BddRef c = n.nfanin > 2 ? val[n.fanin[2]] : kBddFalse;
                val[id] = mgr.apply(n.type, a, b, c);
            }
        }
    }
    for (NodeId o : net.outputs()) r.outputs.push_back(val[o]);
    return r;
}

NodeId bddToNodes(NetBuilder& b, const Bdd& mgr, BddRef root, const std::vector<NodeId>& levelNode,
                  std::unordered_map<BddRef, NodeId>& memo) {
    if (root == kBddFalse) return b.constant(false);
    if (root == kBddTrue) return b.constant(true);
    if (auto it = memo.find(root); it != memo.end()) return it->second;
    // iterative post-order to avoid deep recursion on long chains
    std::vector<BddRef> stack{root};
    while (!stack.empty()) {
        BddRef f = stack.back();
        if (f <= kBddTrue || memo.count(f)) {
            stack.pop_back();
            continue;
        }
        BddRef lo = mgr.low(f), hi = mgr.high(f);
        bool ready = true;
        for (BddRef ch : {lo, hi})
            if (ch > kBddTrue && !memo.count(ch)) {
                stack.push_back(ch);
                ready = false;
            }
        if (!ready) continue;
        auto get = [&](BddRef x) {
            return x == kBddFalse ? b.constant(false) : x == kBddTrue ? b.constant(true) : memo[x];
        };
        memo[f] = b.mkMux(levelNode[mgr.level(f)], get(lo), get(hi));
        stack.pop_back();
    }
    return memo[root];
}

}  // namespace coreflow
