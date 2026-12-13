#include "coreflow/ir/network.hpp"

#include <algorithm>
#include <cassert>
#include <functional>
#include <queue>

namespace coreflow {

std::vector<bool> Network::pseudoInputMask() const {
    std::vector<bool> m(inputs_.size(), false);
    for (const Register& r : registers_)
        if (r.qIn >= 0) m[static_cast<size_t>(r.qIn)] = true;
    return m;
}

std::vector<bool> Network::pseudoOutputMask() const {
    std::vector<bool> m(outputs_.size(), false);
    for (const Register& r : registers_) {
        if (r.dOut >= 0) m[static_cast<size_t>(r.dOut)] = true;
        for (const SigRef* s : {&r.clk, &r.rst})
            if (s->valid() && s->viaOutput) m[static_cast<size_t>(s->idx)] = true;
    }
    return m;
}

void Network::copyInterfaceFrom(const Network& src) {
    moduleName_ = src.moduleName_;
    ports_ = src.ports_;
    registers_ = src.registers_;
}

const char* toString(NodeType t) {
    switch (t) {
        case NodeType::Input:
            return "INPUT";
        case NodeType::Output:
            return "OUTPUT";
        case NodeType::Constant:
            return "CONSTANT";
        case NodeType::Buffer:
            return "BUFFER";
        case NodeType::Not:
            return "NOT";
        case NodeType::And:
            return "AND";
        case NodeType::Or:
            return "OR";
        case NodeType::Xor:
            return "XOR";
        case NodeType::Nand:
            return "NAND";
        case NodeType::Nor:
            return "NOR";
        case NodeType::Xnor:
            return "XNOR";
        case NodeType::Mux:
            return "MUX";
    }
    return "?";
}

std::optional<NodeType> nodeTypeFromString(std::string_view s) {
    for (NodeType t : {NodeType::Input, NodeType::Output, NodeType::Constant, NodeType::Buffer, NodeType::Not,
                       NodeType::And, NodeType::Or, NodeType::Xor, NodeType::Nand, NodeType::Nor,
                       NodeType::Xnor, NodeType::Mux})
        if (s == toString(t)) return t;
    return std::nullopt;
}

unsigned arity(NodeType t) {
    switch (t) {
        case NodeType::Input:
        case NodeType::Constant:
            return 0;
        case NodeType::Output:
        case NodeType::Buffer:
        case NodeType::Not:
            return 1;
        case NodeType::Mux:
            return 3;
        default:
            return 2;
    }
}
bool isCommutative(NodeType t) {
    return t == NodeType::And || t == NodeType::Or || t == NodeType::Xor || t == NodeType::Nand ||
           t == NodeType::Nor || t == NodeType::Xnor;
}
bool isGate(NodeType t) {
    return t != NodeType::Input && t != NodeType::Output && t != NodeType::Constant;
}

bool evalGate(NodeType t, bool a, bool b, bool c) {
    switch (t) {
        case NodeType::Buffer:
        case NodeType::Output:
            return a;
        case NodeType::Not:
            return !a;
        case NodeType::And:
            return a && b;
        case NodeType::Or:
            return a || b;
        case NodeType::Xor:
            return a != b;
        case NodeType::Nand:
            return !(a && b);
        case NodeType::Nor:
            return !(a || b);
        case NodeType::Xnor:
            return a == b;
        case NodeType::Mux:
            return a ? c : b;
        default:
            return false;
    }
}
uint64_t evalGateWord(NodeType t, uint64_t a, uint64_t b, uint64_t c) {
    switch (t) {
        case NodeType::Buffer:
        case NodeType::Output:
            return a;
        case NodeType::Not:
            return ~a;
        case NodeType::And:
            return a & b;
        case NodeType::Or:
            return a | b;
        case NodeType::Xor:
            return a ^ b;
        case NodeType::Nand:
            return ~(a & b);
        case NodeType::Nor:
            return ~(a | b);
        case NodeType::Xnor:
            return ~(a ^ b);
        case NodeType::Mux:
            return (a & c) | (~a & b);
        default:
            return 0;
    }
}

Network::Network() {
    names_.emplace_back();
}

NodeId Network::push(Node n) {
    nodes_.push_back(n);
    invalidate();
    return static_cast<NodeId>(nodes_.size() - 1);
}

std::string_view Network::name(NodeId id) const {
    return names_[nodes_[id].nameIdx];
}

void Network::setName(NodeId id, std::string name) {
    if (name.empty()) {
        nodes_[id].nameIdx = 0;
        return;
    }
    names_.push_back(std::move(name));
    nodes_[id].nameIdx = static_cast<uint32_t>(names_.size() - 1);
}

NodeId Network::addInput(std::string name, SourceLoc loc) {
    Node n;
    n.type = NodeType::Input;
    n.loc = loc;
    NodeId id = push(n);
    setName(id, std::move(name));
    inputs_.push_back(id);
    return id;
}

NodeId Network::addConst(bool value) {
    NodeId& slot = const_[value ? 1 : 0];
    if (slot != kInvalidNode && !nodes_[slot].dead) return slot;
    Node n;
    n.type = NodeType::Constant;
    n.constValue = value;
    slot = push(n);
    return slot;
}

NodeId Network::addGate(NodeType type, std::span<const NodeId> fanin, SourceLoc loc) {
    assert(isGate(type) && fanin.size() == arity(type));
    Node n;
    n.type = type;
    n.loc = loc;
    n.nfanin = static_cast<uint8_t>(fanin.size());
    for (size_t i = 0; i < fanin.size(); ++i) n.fanin[i] = fanin[i];
    return push(n);
}

NodeId Network::addOutput(std::string name, NodeId driver, SourceLoc loc) {
    Node n;
    n.type = NodeType::Output;
    n.nfanin = 1;
    n.fanin[0] = driver;
    n.loc = loc;
    NodeId id = push(n);
    setName(id, std::move(name));
    outputs_.push_back(id);
    return id;
}

void Network::setFanin(NodeId node, unsigned idx, NodeId fanin) {
    assert(idx < nodes_[node].nfanin || (nodes_[node].type == NodeType::Buffer && idx == 0));
    if (nodes_[node].type == NodeType::Buffer) nodes_[node].nfanin = 1;
    nodes_[node].fanin[idx] = fanin;
    invalidate();
}

void Network::replaceNode(NodeId from, NodeId to) {
    for (auto& n : nodes_) {
        if (n.dead) continue;
        for (unsigned i = 0; i < n.nfanin; ++i)
            if (n.fanin[i] == from) n.fanin[i] = to;
    }
    invalidate();
}

const std::vector<std::vector<NodeId>>& Network::fanouts() const {
    if (!fanoutValid_) {
        fanouts_.assign(nodes_.size(), {});
        for (NodeId id = 0; id < nodes_.size(); ++id) {
            const Node& n = nodes_[id];
            if (n.dead) continue;
            for (unsigned i = 0; i < n.nfanin; ++i)
                if (n.fanin[i] != kInvalidNode &&
                    (fanouts_[n.fanin[i]].empty() || fanouts_[n.fanin[i]].back() != id))
                    fanouts_[n.fanin[i]].push_back(id);
        }
        fanoutValid_ = true;
    }
    return fanouts_;
}

bool Network::topologicalOrder(std::vector<NodeId>& order) const {
    // Kahn's algorithm over live nodes; the smallest ready id goes first for determinism.
    order.clear();
    std::vector<uint8_t> pending(nodes_.size(), 0);
    const auto& fo = fanouts();
    std::priority_queue<NodeId, std::vector<NodeId>, std::greater<>> ready;
    size_t live = 0;
    for (NodeId id = 0; id < nodes_.size(); ++id) {
        const Node& n = nodes_[id];
        if (n.dead) continue;
        ++live;
        pending[id] = n.nfanin;
        if (n.nfanin == 0) ready.push(id);
    }
    while (!ready.empty()) {
        NodeId id = ready.top();
        ready.pop();
        order.push_back(id);
        for (NodeId u : fo[id]) {  // fan-out lists hold each user once
            const Node& un = nodes_[u];
            unsigned cnt = 0;  // a user may list `id` in several fan-in slots
            for (unsigned i = 0; i < un.nfanin; ++i) cnt += un.fanin[i] == id;
            pending[u] = static_cast<uint8_t>(pending[u] - cnt);
            if (pending[u] == 0) ready.push(u);
        }
    }
    return order.size() == live;
}

std::vector<NodeId> Network::topologicalOrder() const {
    std::vector<NodeId> o;
    if (!topologicalOrder(o)) throw CoreFlowError("network contains a combinational cycle");
    return o;
}

bool Network::hasCycle() const {
    std::vector<NodeId> o;
    return !topologicalOrder(o);
}

std::vector<NodeId> Network::findCycle() const {
    // Iterative DFS with colouring over fan-in edges.
    enum : uint8_t { White, Grey, Black };
    std::vector<uint8_t> color(nodes_.size(), White);
    std::vector<NodeId> parentStack;
    for (NodeId start = 0; start < nodes_.size(); ++start) {
        if (nodes_[start].dead || color[start] != White) continue;
        std::vector<std::pair<NodeId, unsigned>> stack{{start, 0}};
        color[start] = Grey;
        while (!stack.empty()) {
            auto& [id, idx] = stack.back();
            if (idx < nodes_[id].nfanin) {
                NodeId f = nodes_[id].fanin[idx++];
                if (f == kInvalidNode || nodes_[f].dead) continue;
                if (color[f] == Grey) {
                    std::vector<NodeId> cyc;
                    size_t k = stack.size();
                    while (k > 0 && stack[k - 1].first != f) --k;
                    for (size_t i = k - 1; i < stack.size(); ++i) cyc.push_back(stack[i].first);
                    std::reverse(cyc.begin(), cyc.end());  // fan-in direction -> signal-flow direction
                    return cyc;
                }
                if (color[f] == White) {
                    color[f] = Grey;
                    stack.emplace_back(f, 0);
                }
            } else {
                color[id] = Black;
                stack.pop_back();
            }
        }
    }
    return {};
}

std::vector<NodeId> Network::faninCone(NodeId root) const {
    NodeId r[] = {root};
    return faninCone(r);
}

std::vector<NodeId> Network::faninCone(std::span<const NodeId> roots) const {
    std::vector<uint8_t> seen(nodes_.size(), 0);
    std::vector<NodeId> post;
    for (NodeId r : roots) {
        if (seen[r]) continue;
        std::vector<std::pair<NodeId, unsigned>> stack{{r, 0}};
        seen[r] = 1;
        while (!stack.empty()) {
            auto& [id, idx] = stack.back();
            if (idx < nodes_[id].nfanin) {
                NodeId f = nodes_[id].fanin[idx++];
                if (f != kInvalidNode && !seen[f]) {
                    seen[f] = 1;
                    stack.emplace_back(f, 0);
                }
            } else {
                post.push_back(id);
                stack.pop_back();
            }
        }
    }
    return post;  // DFS post-order is a topological order (fan-ins first)
}

std::vector<NodeId> Network::fanoutCone(NodeId root) const {
    const auto& fo = fanouts();
    std::vector<uint8_t> seen(nodes_.size(), 0);
    std::vector<NodeId> stack{root}, cone;
    seen[root] = 1;
    while (!stack.empty()) {
        NodeId id = stack.back();
        stack.pop_back();
        cone.push_back(id);
        for (NodeId u : fo[id])
            if (!seen[u]) {
                seen[u] = 1;
                stack.push_back(u);
            }
    }
    std::sort(cone.begin(), cone.end());  // ids are creation-ordered; sort for determinism
    std::vector<NodeId> topo;
    if (topologicalOrder(topo)) {
        std::vector<NodeId> out;
        for (NodeId id : topo)
            if (seen[id]) out.push_back(id);
        return out;
    }
    return cone;
}

std::vector<NodeId> Network::supportOf(NodeId root) const {
    std::vector<uint8_t> inCone(nodes_.size(), 0);
    for (NodeId id : faninCone(root)) inCone[id] = 1;
    std::vector<NodeId> s;
    for (NodeId in : inputs_)
        if (inCone[in]) s.push_back(in);
    return s;
}

size_t Network::eliminateDead() {
    std::vector<uint8_t> alive(nodes_.size(), 0);
    for (NodeId id : faninCone(std::span<const NodeId>(outputs_))) alive[id] = 1;
    size_t removed = 0;
    for (NodeId id = 0; id < nodes_.size(); ++id) {
        Node& n = nodes_[id];
        if (n.dead || alive[id] || n.type == NodeType::Input || n.type == NodeType::Output) continue;
        n.dead = true;
        ++removed;
    }
    if (removed) invalidate();
    return removed;
}

Network Network::compacted() const {
    Network out;
    out.copyInterfaceFrom(*this);
    std::vector<NodeId> map(nodes_.size(), kInvalidNode);
    for (NodeId in : inputs_) map[in] = out.addInput(std::string(name(in)), nodes_[in].loc);
    std::vector<NodeId> order = topologicalOrder();
    for (NodeId id : order) {
        const Node& n = nodes_[id];
        if (n.type == NodeType::Input || n.type == NodeType::Output) continue;
        if (n.type == NodeType::Constant) {
            map[id] = out.addConst(n.constValue);
            continue;
        }
        NodeId f[3];
        for (unsigned i = 0; i < n.nfanin; ++i) f[i] = map[n.fanin[i]];
        map[id] = out.addGate(n.type, std::span<const NodeId>(f, n.nfanin), n.loc);
        if (n.nameIdx) out.setName(map[id], std::string(name(id)));
    }
    for (NodeId o : outputs_) out.addOutput(std::string(name(o)), map[nodes_[o].fanin[0]], nodes_[o].loc);
    return out;
}

size_t Network::gateCount() const {
    size_t c = 0;
    for (const Node& n : nodes_)
        if (!n.dead && isGate(n.type) && n.type != NodeType::Buffer) ++c;
    return c;
}

size_t Network::liveCount() const {
    size_t c = 0;
    for (const Node& n : nodes_) c += !n.dead;
    return c;
}

std::vector<unsigned> Network::levels() const {
    std::vector<unsigned> lvl(nodes_.size(), 0);
    for (NodeId id : topologicalOrder()) {
        const Node& n = nodes_[id];
        unsigned m = 0;
        for (unsigned i = 0; i < n.nfanin; ++i) m = std::max(m, lvl[n.fanin[i]]);
        lvl[id] =
            (n.type == NodeType::Output || n.type == NodeType::Buffer) ? m : (isGate(n.type) ? m + 1 : 0);
    }
    return lvl;
}

unsigned Network::depth() const {
    auto l = levels();
    unsigned d = 0;
    for (NodeId o : outputs_) d = std::max(d, l[o]);
    return d;
}

std::vector<bool> Network::evaluate(const std::vector<bool>& inputValues) const {
    assert(inputValues.size() == inputs_.size());
    std::vector<uint8_t> val(nodes_.size(), 0);
    for (size_t i = 0; i < inputs_.size(); ++i) val[inputs_[i]] = inputValues[i];
    for (NodeId id : topologicalOrder()) {
        const Node& n = nodes_[id];
        if (n.type == NodeType::Constant)
            val[id] = n.constValue;
        else if (isGate(n.type) || n.type == NodeType::Output)
            val[id] = evalGate(n.type, val[n.fanin[0]], n.nfanin > 1 ? val[n.fanin[1]] : false,
                               n.nfanin > 2 ? val[n.fanin[2]] : false);
    }
    std::vector<bool> out;
    for (NodeId o : outputs_) out.push_back(val[o]);
    return out;
}

Network pruneDeadRegisters(const Network& n, size_t* removed) {
    if (removed) *removed = 0;
    if (n.registers().empty()) return n;
    const auto pseudoOut = n.pseudoOutputMask();
    std::vector<uint8_t> seen(n.size(), 0);
    auto addCone = [&](NodeId root) {
        std::vector<NodeId> stack{root};
        while (!stack.empty()) {
            NodeId id = stack.back();
            stack.pop_back();
            if (seen[id]) continue;
            seen[id] = 1;
            for (NodeId f : n.fanin(id)) stack.push_back(f);
        }
    };
    for (size_t o = 0; o < n.outputs().size(); ++o)
        if (!pseudoOut[o]) addCone(n.outputs()[o]);
    auto outputsOf = [](const Register& r) {
        std::vector<size_t> v{static_cast<size_t>(r.dOut)};
        for (const SigRef* s : {&r.clk, &r.rst})
            if (s->valid() && s->viaOutput) v.push_back(static_cast<size_t>(s->idx));
        return v;
    };
    // a register is live when its Q reaches a real output or the inputs of another live register
    std::vector<uint8_t> live(n.registers().size(), 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < live.size(); ++i) {
            const Register& r = n.registers()[i];
            if (live[i] || !seen[n.inputs()[static_cast<size_t>(r.qIn)]]) continue;
            live[i] = 1;
            changed = true;
            for (size_t o : outputsOf(r)) addCone(n.outputs()[o]);
        }
    }
    size_t dead = 0;
    for (uint8_t l : live) dead += l ? 0 : 1;
    if (removed) *removed = dead;
    if (dead == 0) return n;

    std::vector<uint8_t> keepIn(n.inputs().size(), 1), keepOut(n.outputs().size(), 1);
    for (size_t i = 0; i < live.size(); ++i)
        if (!live[i]) {
            keepIn[static_cast<size_t>(n.registers()[i].qIn)] = 0;
            keepOut[static_cast<size_t>(n.registers()[i].dOut)] = 0;
        }
    std::vector<uint8_t> derivedUsed(n.outputs().size(), 0);
    for (size_t i = 0; i < live.size(); ++i)
        if (live[i])
            for (size_t o : outputsOf(n.registers()[i])) derivedUsed[o] = 1;
    for (size_t o = 0; o < n.outputs().size(); ++o)
        if (pseudoOut[o] && !derivedUsed[o]) keepOut[o] = 0;

    Network out;
    out.setModuleName(n.moduleName());
    out.ports() = n.ports();
    std::vector<NodeId> map(n.size(), kInvalidNode);
    std::vector<int> inMap(n.inputs().size(), -1), outMap(n.outputs().size(), -1);
    int ni = 0;
    for (size_t i = 0; i < n.inputs().size(); ++i)
        if (keepIn[i]) {
            const NodeId in = n.inputs()[i];
            map[in] = out.addInput(std::string(n.name(in)), n.node(in).loc);
            inMap[i] = ni++;
        }
    std::vector<uint8_t> needed(n.size(), 0);
    std::vector<NodeId> stack;
    for (size_t o = 0; o < n.outputs().size(); ++o)
        if (keepOut[o]) stack.push_back(n.driverOf(n.outputs()[o]));
    while (!stack.empty()) {
        NodeId id = stack.back();
        stack.pop_back();
        if (needed[id]) continue;
        needed[id] = 1;
        for (NodeId f : n.fanin(id)) stack.push_back(f);
    }
    for (NodeId id : n.topologicalOrder()) {
        const Node& nd = n.node(id);
        if (!needed[id] || nd.type == NodeType::Input || nd.type == NodeType::Output) continue;
        if (nd.type == NodeType::Constant) {
            map[id] = out.addConst(nd.constValue);
            continue;
        }
        NodeId f[3];
        for (unsigned k = 0; k < nd.nfanin; ++k) f[k] = map[nd.fanin[k]];
        map[id] = out.addGate(nd.type, std::span<const NodeId>(f, nd.nfanin), nd.loc);
        if (nd.nameIdx) out.setName(map[id], std::string(n.name(id)));
    }
    int no = 0;
    for (size_t o = 0; o < n.outputs().size(); ++o)
        if (keepOut[o]) {
            const NodeId old = n.outputs()[o];
            out.addOutput(std::string(n.name(old)), map[n.driverOf(old)], n.node(old).loc);
            outMap[o] = no++;
        }
    for (size_t i = 0; i < live.size(); ++i) {
        if (!live[i]) continue;
        Register r = n.registers()[i];
        r.qIn = inMap[static_cast<size_t>(r.qIn)];
        r.dOut = outMap[static_cast<size_t>(r.dOut)];
        for (SigRef* s : {&r.clk, &r.rst})
            if (s->valid())
                s->idx =
                    s->viaOutput ? outMap[static_cast<size_t>(s->idx)] : inMap[static_cast<size_t>(s->idx)];
        out.registers().push_back(r);
    }
    return out;
}

}  // namespace coreflow
