#pragma once
// Quine-McCluskey exact two-level minimisation for small functions.
#include <cstdint>
#include <vector>

#include "coreflow/ir/builder.hpp"
#include "coreflow/ir/network.hpp"

namespace coreflow {

/// A product term over n variables: for each bit, `mask` = 1 means "don't care"; otherwise the
/// variable appears in true form when `value` = 1 and complemented when `value` = 0.
struct Implicant {
    uint32_t value = 0;
    uint32_t mask = 0;
    bool operator==(const Implicant& o) const { return value == o.value && mask == o.mask; }
    bool operator<(const Implicant& o) const { return mask != o.mask ? mask < o.mask : value < o.value; }
    [[nodiscard]] bool covers(uint32_t minterm) const { return ((minterm ^ value) & ~mask) == 0; }
    [[nodiscard]] unsigned literals(unsigned nvars) const;
};

struct QmResult {
    std::vector<Implicant> primes;
    std::vector<Implicant> essentials;
    std::vector<Implicant> cover;  // selected sum-of-products
    bool exactCover = true;        // false when the covering step fell back to the greedy heuristic
    size_t literals = 0;
};

/// Minimises the function with on-set `minterms` (and optional don't-cares) over `nvars` <= 16 variables.
QmResult quineMcCluskey(unsigned nvars, const std::vector<uint32_t>& minterms,
                        const std::vector<uint32_t>& dontCares = {});

/// Truth table of the cone driving `root` over `support` (support[i] = variable i); bit m of the
/// result is the output for the assignment whose bit i is the value of support[i].
std::vector<uint64_t> coneTruthTable(const Network& net, NodeId root, const std::vector<NodeId>& support);
std::vector<uint32_t> mintermsOf(const std::vector<uint64_t>& table, unsigned nvars, bool value = true);

/// Builds the SOP as AND/OR gates over `vars` and returns the output node.
NodeId sopToNodes(NetBuilder& b, const std::vector<Implicant>& cover, const std::vector<NodeId>& vars);

/// Minimises `table` for both polarities (f and ~f) and builds the cheaper one. `info` receives the QM result
/// used.
NodeId buildMinimized(NetBuilder& b, const std::vector<uint64_t>& table, const std::vector<NodeId>& vars,
                      QmResult* info = nullptr);

}  // namespace coreflow
