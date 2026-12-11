#pragma once
// And-Inverter Graph: two-input AND nodes with complemented edges (Kuehlmann et al.; Mishchenko et al.).
// A literal is 2*variable + complement bit. Variable 0 is the constant FALSE.
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "coreflow/ir/network.hpp"

namespace coreflow {

using Lit = uint32_t;
inline constexpr Lit kLitFalse = 0;
inline constexpr Lit kLitTrue = 1;
inline Lit litNot(Lit l) {
    return l ^ 1u;
}
inline uint32_t litVar(Lit l) {
    return l >> 1;
}
inline bool litIsCompl(Lit l) {
    return l & 1u;
}

struct AigStats {
    size_t inputs = 0, ands = 0, outputs = 0;
    unsigned depth = 0;
};

class Aig {
  public:
    Aig();

    Lit addInput(std::string name);
    void addOutput(std::string name, Lit l) { outputs_.push_back({std::move(name), l}); }

    /// AND with structural hashing, constant propagation and two-level local rewriting.
    Lit mkAnd(Lit a, Lit b);
    Lit mkOr(Lit a, Lit b) { return litNot(mkAnd(litNot(a), litNot(b))); }
    Lit mkXor(Lit a, Lit b) { return mkOr(mkAnd(a, litNot(b)), mkAnd(litNot(a), b)); }
    Lit mkMux(Lit s, Lit d0, Lit d1) { return mkOr(mkAnd(s, d1), mkAnd(litNot(s), d0)); }

    [[nodiscard]] size_t numInputs() const { return inputs_.size(); }
    [[nodiscard]] size_t numAnds() const { return nodes_.size() - 1 - inputs_.size(); }
    [[nodiscard]] size_t numVars() const { return nodes_.size(); }
    [[nodiscard]] unsigned depth() const;
    [[nodiscard]] AigStats stats() const;
    [[nodiscard]] bool isAnd(uint32_t var) const { return var != 0 && !nodes_[var].isInput; }
    [[nodiscard]] Lit fanin0(uint32_t var) const { return nodes_[var].f0; }
    [[nodiscard]] Lit fanin1(uint32_t var) const { return nodes_[var].f1; }
    [[nodiscard]] unsigned level(uint32_t var) const { return nodes_[var].level; }
    [[nodiscard]] const std::vector<uint32_t>& inputVars() const { return inputs_; }
    struct Output {
        std::string name;
        Lit lit;
    };
    [[nodiscard]] const std::vector<Output>& outputs() const { return outputs_; }
    [[nodiscard]] const std::string& inputName(size_t i) const { return inputNames_[i]; }

    /// Module interface carried through the AIG so it can be converted back.
    std::string moduleName = "top";
    std::vector<PortInfo> ports;
    std::vector<Register> registers;  // state metadata carried through to toNetwork()

    static Aig fromNetwork(const Network& net);
    /// Gate network; XOR/XNOR/MUX structures are recovered from AND patterns, so the result is not a bare
    /// AND/NOT graph.
    [[nodiscard]] Network toNetwork() const;
    /// Rebuilds through mkAnd until the structure stops changing (local rewriting + redundant-node sweep).
    [[nodiscard]] Aig rewritten(int maxRounds = 4) const;
    /// AND-tree balancing: multi-input AND super-gates are rebuilt as level-balanced trees.
    [[nodiscard]] Aig balanced() const;

  private:
    struct ANode {
        Lit f0 = 0, f1 = 0;
        unsigned level = 0;
        bool isInput = false;
    };
    struct PairHash {
        size_t operator()(const std::pair<Lit, Lit>& p) const {
            return (static_cast<size_t>(p.first) << 32) ^ p.second ^
                   (static_cast<size_t>(p.first) * 0x9E3779B97F4A7C15ull);
        }
    };
    [[nodiscard]] std::vector<uint32_t> fanoutCounts() const;
    std::vector<ANode> nodes_;
    std::vector<uint32_t> inputs_;
    std::vector<std::string> inputNames_;
    std::vector<Output> outputs_;
    std::unordered_map<std::pair<Lit, Lit>, uint32_t, PairHash> hash_;
};

}  // namespace coreflow
