#pragma once
// Shared helpers for the test-suite.
#include <map>
#include <random>
#include <string>

#include "coreflow/frontend/elaborator.hpp"
#include "coreflow/frontend/parser.hpp"
#include "coreflow/ir/builder.hpp"
#include "coreflow/verification/equivalence.hpp"

namespace cftest {
using namespace coreflow;

inline Network lower(const std::string& src, const std::string& top = "") {
    Diagnostics d;
    ast::Design des;
    frontend::parseSource(src, "test.v", d, des);
    std::string t = top.empty() ? frontend::findTopModule(des, d) : top;
    return frontend::elaborate(des, t, d).network;
}

inline Network lowerWith(const std::string& src, const frontend::ParseOptions& opts,
                         const std::string& top = "") {
    Diagnostics d;
    ast::Design des;
    frontend::parseSource(src, "test.v", d, des, opts);
    std::string t = top.empty() ? frontend::findTopModule(des, d) : top;
    return frontend::elaborate(des, t, d).network;
}

/// Evaluates a lowered network by port name (vectors as integers, LSB = bit 0).
inline std::map<std::string, uint64_t> evalPorts(const Network& n,
                                                 const std::map<std::string, uint64_t>& in) {
    std::vector<bool> bits;
    for (const PortInfo& p : n.ports())
        if (p.isInput)
            for (int o = 0; o < p.width; ++o) bits.push_back(((in.at(p.name) >> o) & 1) != 0);
    auto out = n.evaluate(bits);
    std::map<std::string, uint64_t> r;
    size_t k = 0;
    for (const PortInfo& p : n.ports())
        if (!p.isInput)
            for (int o = 0; o < p.width; ++o) r[p.name] |= static_cast<uint64_t>(out[k++]) << o;
    return r;
}

inline bool equivalent(const Network& a, const Network& b) {
    SimOptions so;
    so.mode = "exhaustive";
    return simulateEquivalence(a, b, so).status == EquivStatus::ProvenEquivalent;
}

/// Random combinational network with all gate types, for property-style tests.
inline Network randomNetwork(uint32_t seed, int nIn, int nGates, int nOut) {
    std::mt19937 rng(seed);
    Network n;
    std::vector<NodeId> pool;
    for (int i = 0; i < nIn; ++i) pool.push_back(n.addInput("i" + std::to_string(i)));
    pool.push_back(n.addConst(false));
    pool.push_back(n.addConst(true));
    const NodeType types[] = {NodeType::Not,  NodeType::And, NodeType::Or,   NodeType::Xor,
                              NodeType::Nand, NodeType::Nor, NodeType::Xnor, NodeType::Mux};
    auto pick = [&] { return pool[rng() % pool.size()]; };
    for (int g = 0; g < nGates; ++g) {
        NodeType t = types[rng() % 8];
        NodeId id;
        switch (arity(t)) {
            case 1: {
                NodeId x = pick();
                id = n.addGate(t, x);
                break;
            }
            case 2: {
                NodeId x = pick(), y = pick();
                id = n.addGate(t, x, y);
                break;
            }  // fixed evaluation order
            default: {
                NodeId x = pick(), y = pick(), z = pick();
                id = n.addGate(t, x, y, z);
            }
        }
        pool.push_back(id);
    }
    for (int o = 0; o < nOut; ++o)
        n.addOutput("o" + std::to_string(o),
                    pool[pool.size() - 1 - static_cast<size_t>(o) % static_cast<size_t>(nGates)]);
    return n;
}

}  // namespace cftest
