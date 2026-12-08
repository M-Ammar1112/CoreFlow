#pragma once
// Rule-driven construction of gates into a Network. Each rule family can be switched on
// independently, which is how the individual optimisation passes are implemented.
#include <unordered_map>

#include "coreflow/ir/network.hpp"

namespace coreflow {

struct RuleSet {
    bool constFold = false;      // constant propagation / folding
    bool identities = false;     // idempotence (x&x = x), buffer removal
    bool complement = false;     // complement elimination (x&~x = 0, x|~x = 1, x^~x = 1)
    bool doubleNeg = false;      // ~~x = x
    bool absorption = false;     // x&(x|y) = x, x|(x&y) = x, x&(x&y) = x&y
    bool muxSimplify = false;    // mux with equal/constant/complementary data or inverted select
    bool commonFactor = false;   // (a&b)|(a&c) = a&(b|c) and dual
    bool strash = false;         // structural hashing (common subexpression elimination)
    bool bypassBuffers = false;  // drop BUFFER nodes

    static RuleSet none() { return {}; }
    static RuleSet all() { return {true, true, true, true, true, true, true, true, true}; }
    /// Rules used when lowering RTL: constants are folded, nothing else is touched.
    static RuleSet lowering() {
        RuleSet r;
        r.constFold = true;
        r.bypassBuffers = true;
        return r;
    }
};

class NetBuilder {
  public:
    NetBuilder(Network& dst, RuleSet rules) : net_(dst), rules_(rules) {}

    /// Creates (or finds / simplifies to) a node computing `type` of the operands.
    NodeId mk(NodeType type, NodeId a, NodeId b = kInvalidNode, NodeId c = kInvalidNode, SourceLoc loc = {});
    NodeId mkNot(NodeId a, SourceLoc loc = {}) {
        return mk(NodeType::Not, a, kInvalidNode, kInvalidNode, loc);
    }
    NodeId mkAnd(NodeId a, NodeId b, SourceLoc loc = {}) {
        return mk(NodeType::And, a, b, kInvalidNode, loc);
    }
    NodeId mkOr(NodeId a, NodeId b, SourceLoc loc = {}) { return mk(NodeType::Or, a, b, kInvalidNode, loc); }
    NodeId mkXor(NodeId a, NodeId b, SourceLoc loc = {}) {
        return mk(NodeType::Xor, a, b, kInvalidNode, loc);
    }
    NodeId mkMux(NodeId s, NodeId d0, NodeId d1, SourceLoc loc = {}) {
        return mk(NodeType::Mux, s, d0, d1, loc);
    }
    NodeId constant(bool v) { return net_.addConst(v); }

    Network& net() { return net_; }
    [[nodiscard]] const RuleSet& rules() const { return rules_; }

  private:
    [[nodiscard]] bool isConst(NodeId n) const { return net_.type(n) == NodeType::Constant; }
    [[nodiscard]] bool isConst(NodeId n, bool v) const { return isConst(n) && net_.node(n).constValue == v; }
    [[nodiscard]] bool isNot(NodeId n) const { return net_.type(n) == NodeType::Not; }
    [[nodiscard]] bool isNegation(NodeId a, NodeId b) const;
    NodeId simplifyAndOr(NodeType base, NodeId a, NodeId b,
                         SourceLoc loc);  // kInvalidNode = no simplification
    NodeId simplifyXor(NodeId a, NodeId b, SourceLoc loc);
    NodeId simplifyMux(NodeId s, NodeId d0, NodeId d1, SourceLoc loc);
    NodeId emit(NodeType t, NodeId a, NodeId b, NodeId c, SourceLoc loc);

    struct Key {
        uint32_t v[4];
        bool operator==(const Key& o) const {
            return v[0] == o.v[0] && v[1] == o.v[1] && v[2] == o.v[2] && v[3] == o.v[3];
        }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            size_t h = 1469598103934665603ull;
            for (uint32_t x : k.v) {
                h ^= x;
                h *= 1099511628211ull;
            }
            return h;
        }
    };
    Network& net_;
    RuleSet rules_;
    std::unordered_map<Key, NodeId, KeyHash> hash_;
    int depth_ = 0;
};

/// Copies `src` into a fresh network through a builder with the given rules (inputs, ports and
/// output names are preserved). Dead logic is not copied.
Network rebuild(const Network& src, RuleSet rules);

/// Structural hashing as a standalone graph operation (merges structurally identical nodes).
Network structuralHash(const Network& src);

/// Replaces BUFFER nodes by their drivers. Throws FrontendError-free: callers should have checked for cycles.
Network bypassBuffers(const Network& src);

}  // namespace coreflow
