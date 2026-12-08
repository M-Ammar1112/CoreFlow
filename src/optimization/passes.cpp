#include "coreflow/ir/builder.hpp"
#include "coreflow/optimization/pass_manager.hpp"

namespace coreflow {

Network passConstantFolding(const Network& n) {
    RuleSet r;
    r.constFold = true;
    return rebuild(n, r);
}
Network passBooleanIdentities(const Network& n) {
    RuleSet r;
    r.identities = true;
    r.complement = true;
    return rebuild(n, r);
}
Network passDoubleNegation(const Network& n) {
    RuleSet r;
    r.doubleNeg = true;
    return rebuild(n, r);
}
Network passAbsorption(const Network& n) {
    RuleSet r;
    r.absorption = true;
    return rebuild(n, r);
}
Network passMuxSimplification(const Network& n) {
    RuleSet r;
    r.muxSimplify = true;
    return rebuild(n, r);
}
Network passCommonFactor(const Network& n) {
    RuleSet r;
    r.commonFactor = true;
    return rebuild(n, r);
}
Network passStructuralHashing(const Network& n) {
    return structuralHash(n);
}
Network passDeadLogic(const Network& n) {
    return rebuild(n, RuleSet::none());
}

namespace {
NodeType invertedType(NodeType t) {
    switch (t) {
        case NodeType::And:
            return NodeType::Nand;
        case NodeType::Nand:
            return NodeType::And;
        case NodeType::Or:
            return NodeType::Nor;
        case NodeType::Nor:
            return NodeType::Or;
        case NodeType::Xor:
            return NodeType::Xnor;
        case NodeType::Xnor:
            return NodeType::Xor;
        default:
            return t;
    }
}
// De Morgan dual used when both operands are inverters: AND(~a,~b) = NOR(a,b), OR(~a,~b) = NAND(a,b), ...
NodeType deMorganDual(NodeType t) {
    switch (t) {
        case NodeType::And:
            return NodeType::Nor;
        case NodeType::Or:
            return NodeType::Nand;
        case NodeType::Nand:
            return NodeType::Or;
        case NodeType::Nor:
            return NodeType::And;
        default:
            return t;
    }
}
}  // namespace

Network passDeMorgan(const Network& src) {
    Network dst;
    dst.setModuleName(src.moduleName());
    dst.ports() = src.ports();
    std::vector<NodeId> map(src.size(), kInvalidNode);
    for (NodeId in : src.inputs()) map[in] = dst.addInput(std::string(src.name(in)), src.node(in).loc);
    auto single = [&](NodeId id) { return src.fanoutCount(id) == 1; };
    for (NodeId id : src.topologicalOrder()) {
        const Node& n = src.node(id);
        if (n.type == NodeType::Input || n.type == NodeType::Output) continue;
        if (n.type == NodeType::Constant) {
            map[id] = dst.addConst(n.constValue);
            continue;
        }
        if (n.type == NodeType::Not) {
            const Node& c = src.node(n.fanin[0]);
            bool invertible = c.type == NodeType::And || c.type == NodeType::Or || c.type == NodeType::Xor ||
                              c.type == NodeType::Nand || c.type == NodeType::Nor || c.type == NodeType::Xnor;
            if (invertible && single(n.fanin[0])) {
                map[id] = dst.addGate(invertedType(c.type), map[c.fanin[0]], map[c.fanin[1]]);
                continue;
            }
        }
        if (n.type == NodeType::And || n.type == NodeType::Or || n.type == NodeType::Nand ||
            n.type == NodeType::Nor) {
            NodeId a = n.fanin[0], b = n.fanin[1];
            if (a != b && src.type(a) == NodeType::Not && src.type(b) == NodeType::Not && single(a) &&
                single(b)) {
                map[id] = dst.addGate(deMorganDual(n.type), map[src.fanin(a)[0]], map[src.fanin(b)[0]]);
                continue;
            }
        }
        NodeId f[3];
        for (unsigned i = 0; i < n.nfanin; ++i) f[i] = map[n.fanin[i]];
        map[id] = dst.addGate(n.type, std::span<const NodeId>(f, n.nfanin), n.loc);
    }
    for (NodeId o : src.outputs())
        dst.addOutput(std::string(src.name(o)), map[src.driverOf(o)], src.node(o).loc);
    dst.eliminateDead();
    return dst.compacted();
}

const std::vector<PassSpec>& allPasses() {
    static const std::vector<PassSpec> passes = {
        {"constant_folding", passConstantFolding},
        {"boolean_identities", passBooleanIdentities},
        {"double_negation", passDoubleNegation},
        {"absorption", passAbsorption},
        {"mux_simplification", passMuxSimplification},
        {"common_factor", passCommonFactor},
        {"structural_hashing", passStructuralHashing},
        {"demorgan", passDeMorgan},
        {"dead_logic", passDeadLogic},
    };
    return passes;
}

}  // namespace coreflow
