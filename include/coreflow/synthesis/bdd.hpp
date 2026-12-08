#pragma once
// Reduced Ordered Binary Decision Diagrams (Bryant 1986), implemented from scratch.
// Terminals are 0 (false) and 1 (true). Variables are identified by their level (0 = top of the order).
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "coreflow/ir/builder.hpp"
#include "coreflow/ir/network.hpp"
#include "coreflow/utils/logger.hpp"

namespace coreflow {

using BddRef = uint32_t;
inline constexpr BddRef kBddFalse = 0;
inline constexpr BddRef kBddTrue = 1;

struct BddLimits {
    size_t maxNodes = 100000;
    double maxSeconds = 10.0;
};

/// Thrown when a configured node-count or runtime limit is exceeded.
class BddLimitExceeded : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class Bdd {
  public:
    explicit Bdd(unsigned numVars, BddLimits limits = {});

    [[nodiscard]] unsigned numVars() const { return numVars_; }
    BddRef var(unsigned level);
    BddRef notOp(BddRef f) { return ite(f, kBddFalse, kBddTrue); }
    BddRef andOp(BddRef f, BddRef g) { return ite(f, g, kBddFalse); }
    BddRef orOp(BddRef f, BddRef g) { return ite(f, kBddTrue, g); }
    BddRef xorOp(BddRef f, BddRef g) { return ite(f, notOp(g), g); }
    BddRef apply(NodeType op, BddRef f, BddRef g = kBddFalse, BddRef h = kBddFalse);  // gate-level apply
    BddRef ite(BddRef f, BddRef g, BddRef h);                                         // Shannon expansion

    [[nodiscard]] bool isTerminal(BddRef f) const { return f <= kBddTrue; }
    [[nodiscard]] unsigned level(BddRef f) const { return nodes_[f].level; }
    [[nodiscard]] BddRef low(BddRef f) const { return nodes_[f].lo; }
    [[nodiscard]] BddRef high(BddRef f) const { return nodes_[f].hi; }
    /// Evaluates under an assignment indexed by level.
    [[nodiscard]] bool eval(BddRef f, const std::vector<bool>& byLevel) const;
    /// One satisfying assignment indexed by level (unconstrained levels = false); nullopt for the constant 0.
    [[nodiscard]] std::optional<std::vector<bool>> anySat(BddRef f) const;
    /// Number of non-terminal nodes reachable from the given roots (shared nodes counted once).
    [[nodiscard]] size_t sharedSize(const std::vector<BddRef>& roots) const;
    /// All nodes allocated in the manager (non-terminal).
    [[nodiscard]] size_t nodeCount() const { return nodes_.size() - 2; }
    [[nodiscard]] size_t cacheHits() const { return cacheHits_; }
    [[nodiscard]] size_t cacheLookups() const { return cacheLookups_; }

  private:
    struct BNode {
        unsigned level;
        BddRef lo, hi;
    };
    struct Key3 {
        uint32_t a, b, c;
        bool operator==(const Key3& o) const { return a == o.a && b == o.b && c == o.c; }
    };
    struct Key3Hash {
        size_t operator()(const Key3& k) const {
            size_t h = k.a * 0x9E3779B97F4A7C15ull;
            h ^= (k.b + 0x7F4A7C15u + (h << 6) + (h >> 2));
            h ^= (k.c + 0x9E3779B9u + (h << 6) + (h >> 2));
            return h;
        }
    };
    BddRef mk(unsigned level, BddRef lo, BddRef hi);
    void checkLimits();
    unsigned numVars_;
    BddLimits limits_;
    Stopwatch clock_;
    std::vector<BNode> nodes_;
    std::unordered_map<Key3, BddRef, Key3Hash> unique_;
    std::unordered_map<Key3, BddRef, Key3Hash> cache_;
    size_t cacheHits_ = 0, cacheLookups_ = 0, ticks_ = 0;
};

enum class VarOrder { Natural, Reverse, Dependency };
const char* toString(VarOrder o);
/// Returns, for each level, the index (into net.inputs()) of the variable placed there.
std::vector<size_t> variableOrder(const Network& net, VarOrder order);

struct NetworkBdds {
    std::vector<size_t> levelToInput;
    std::vector<unsigned> inputToLevel;
    std::vector<BddRef> outputs;  // one per net.outputs()
};
/// Builds one BDD per primary output inside `mgr` (which must have net.inputs().size() variables).
/// Throws BddLimitExceeded.
NetworkBdds buildBdds(const Network& net, Bdd& mgr, const std::vector<size_t>& levelToInput);

/// Converts BDDs to a MUX network over `dst` (Shannon decomposition, shared nodes mapped once).
/// `levelNode[l]` is the dst node carrying variable level l.
NodeId bddToNodes(NetBuilder& b, const Bdd& mgr, BddRef root, const std::vector<NodeId>& levelNode,
                  std::unordered_map<BddRef, NodeId>& memo);

}  // namespace coreflow
