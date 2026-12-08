#include "coreflow/ir/builder.hpp"

#include <algorithm>
#include <utility>

namespace coreflow {

bool NetBuilder::isNegation(NodeId a, NodeId b) const {
    return (isNot(a) && net_.fanin(a)[0] == b) || (isNot(b) && net_.fanin(b)[0] == a);
}

NodeId NetBuilder::emit(NodeType t, NodeId a, NodeId b, NodeId c, SourceLoc loc) {
    if (rules_.strash && isCommutative(t) && a > b) std::swap(a, b);
    Key key{{static_cast<uint32_t>(t), a, b, c}};
    if (rules_.strash) {
        auto it = hash_.find(key);
        if (it != hash_.end()) return it->second;
    }
    NodeId f[3] = {a, b, c};
    NodeId id = net_.addGate(t, std::span<const NodeId>(f, arity(t)), loc);
    if (rules_.strash) hash_.emplace(key, id);
    return id;
}

NodeId NetBuilder::simplifyAndOr(NodeType base, NodeId a, NodeId b, SourceLoc loc) {
    const bool isAnd = base == NodeType::And;
    const NodeType dual = isAnd ? NodeType::Or : NodeType::And;
    const bool absorbing = !isAnd;  // And: 0 absorbs, 1 is identity. Or: 1 absorbs, 0 is identity.
    if (rules_.constFold) {
        if (isConst(a, absorbing) || isConst(b, absorbing)) return constant(absorbing);
        if (isConst(a, !absorbing)) return b;
        if (isConst(b, !absorbing)) return a;
    }
    if (rules_.identities && a == b) return a;
    if (rules_.complement && isNegation(a, b)) return constant(absorbing);
    if (rules_.absorption) {
        auto contains = [&](NodeId n, NodeType t, NodeId x) {
            return net_.type(n) == t && (net_.fanin(n)[0] == x || net_.fanin(n)[1] == x);
        };
        if (contains(a, base, b)) return a;  // (x&y)&x = x&y
        if (contains(b, base, a)) return b;
        if (contains(a, dual, b)) return b;  // (x|y)&x = x
        if (contains(b, dual, a)) return a;
    }
    if (rules_.commonFactor && depth_ < 4 && net_.type(a) == dual && net_.type(b) == dual && a != b) {
        auto fa = net_.fanin(a), fb = net_.fanin(b);
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j)
                if (fa[i] == fb[j]) {
                    NodeId shared = fa[i], ra = fa[1 - i], rb = fb[1 - j];
                    ++depth_;
                    NodeId inner = mk(base, ra, rb, kInvalidNode, loc);
                    NodeId res = mk(dual, shared, inner, kInvalidNode, loc);
                    --depth_;
                    return res;
                }
    }
    return kInvalidNode;
}

NodeId NetBuilder::simplifyXor(NodeId a, NodeId b, SourceLoc loc) {
    if (rules_.constFold) {
        if (isConst(a) && isConst(b)) return constant(net_.node(a).constValue != net_.node(b).constValue);
        if (isConst(a, false)) return b;
        if (isConst(b, false)) return a;
        if (isConst(a, true)) return mkNot(b, loc);
        if (isConst(b, true)) return mkNot(a, loc);
    }
    if (rules_.identities && a == b) return constant(false);
    if (rules_.complement && isNegation(a, b)) return constant(true);
    return kInvalidNode;
}

NodeId NetBuilder::simplifyMux(NodeId s, NodeId d0, NodeId d1, SourceLoc loc) {
    if (rules_.constFold) {
        if (isConst(s)) return net_.node(s).constValue ? d1 : d0;
        if (isConst(d0) && isConst(d1) && net_.node(d0).constValue == net_.node(d1).constValue) return d0;
    }
    if (!rules_.muxSimplify) return kInvalidNode;
    if (d0 == d1) return d0;
    if (isConst(d0, false) && isConst(d1, true)) return s;
    if (isConst(d0, true) && isConst(d1, false)) return mkNot(s, loc);
    if (isConst(d0, false)) return mkAnd(s, d1, loc);
    if (isConst(d1, false)) return mkAnd(mkNot(s, loc), d0, loc);
    if (isConst(d1, true)) return mkOr(s, d0, loc);
    if (isConst(d0, true)) return mkOr(mkNot(s, loc), d1, loc);
    if (s == d1) return mkOr(s, d0, loc);   // s ? s : d0
    if (s == d0) return mkAnd(s, d1, loc);  // s ? d1 : s
    if (isNot(d1) && net_.fanin(d1)[0] == d0) return mkXor(s, d0, loc);
    if (isNot(d0) && net_.fanin(d0)[0] == d1) return mk(NodeType::Xnor, s, d1, kInvalidNode, loc);
    if (isNot(s)) return mkMux(net_.fanin(s)[0], d1, d0, loc);  // normalise inverted select
    return kInvalidNode;
}

NodeId NetBuilder::mk(NodeType t, NodeId a, NodeId b, NodeId c, SourceLoc loc) {
    switch (t) {
        case NodeType::Buffer:
            if (rules_.bypassBuffers || rules_.identities) return a;
            return emit(t, a, kInvalidNode, kInvalidNode, loc);
        case NodeType::Not:
            if (rules_.constFold && isConst(a)) return constant(!net_.node(a).constValue);
            if (rules_.doubleNeg && isNot(a)) return net_.fanin(a)[0];
            return emit(t, a, kInvalidNode, kInvalidNode, loc);
        case NodeType::And:
        case NodeType::Or: {
            NodeId r = simplifyAndOr(t, a, b, loc);
            return r != kInvalidNode ? r : emit(t, a, b, kInvalidNode, loc);
        }
        case NodeType::Xor: {
            NodeId r = simplifyXor(a, b, loc);
            return r != kInvalidNode ? r : emit(t, a, b, kInvalidNode, loc);
        }
        case NodeType::Nand:
        case NodeType::Nor: {
            NodeType base = t == NodeType::Nand ? NodeType::And : NodeType::Or;
            NodeId r = simplifyAndOr(base, a, b, loc);
            if (r != kInvalidNode) return mkNot(r, loc);
            return emit(t, a, b, kInvalidNode, loc);
        }
        case NodeType::Xnor: {
            NodeId r = simplifyXor(a, b, loc);
            if (r != kInvalidNode) return mkNot(r, loc);
            return emit(t, a, b, kInvalidNode, loc);
        }
        case NodeType::Mux: {
            NodeId r = simplifyMux(a, b, c, loc);
            return r != kInvalidNode ? r : emit(t, a, b, c, loc);
        }
        default:
            return kInvalidNode;
    }
}

Network rebuild(const Network& src, RuleSet rules) {
    Network dst;
    dst.setModuleName(src.moduleName());
    dst.ports() = src.ports();
    NetBuilder b(dst, rules);
    std::vector<NodeId> map(src.size(), kInvalidNode);
    for (NodeId in : src.inputs()) map[in] = dst.addInput(std::string(src.name(in)), src.node(in).loc);
    for (NodeId id : src.topologicalOrder()) {
        const Node& n = src.node(id);
        switch (n.type) {
            case NodeType::Input:
                break;
            case NodeType::Constant:
                map[id] = dst.addConst(n.constValue);
                break;
            case NodeType::Output:
                break;
            default: {
                NodeId f[3] = {kInvalidNode, kInvalidNode, kInvalidNode};
                for (unsigned i = 0; i < n.nfanin; ++i) f[i] = map[n.fanin[i]];
                map[id] = b.mk(n.type, f[0], f[1], f[2], n.loc);
            }
        }
    }
    for (NodeId o : src.outputs())
        dst.addOutput(std::string(src.name(o)), map[src.driverOf(o)], src.node(o).loc);
    dst.eliminateDead();
    return dst.compacted();
}

Network structuralHash(const Network& src) {
    RuleSet r;
    r.strash = true;
    return rebuild(src, r);
}

Network bypassBuffers(const Network& src) {
    RuleSet r;
    r.bypassBuffers = true;
    return rebuild(src, r);
}

}  // namespace coreflow
