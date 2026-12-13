#pragma once
// Functional equivalence checking. Statuses are explicit about their strength:
//   PROVEN_EQUIVALENT  formal proof (BDD or SAT) or exhaustive enumeration
//   SIMULATION_PASSED  randomised simulation only: evidence, NOT a proof
#include <string>
#include <vector>

#include "coreflow/ir/network.hpp"
#include "coreflow/synthesis/bdd.hpp"
#include "coreflow/utils/json.hpp"
#include "coreflow/verification/rtl_eval.hpp"

namespace coreflow {

enum class EquivStatus { ProvenEquivalent, SimulationPassed, NotEquivalent, Inconclusive, NotRun };
const char* toString(EquivStatus s);

struct Counterexample {
    bool valid = false;
    std::vector<std::pair<std::string, bool>> inputs;  // bit-level assignment
    std::string output;                                // first differing output bit
    bool expected = false, actual = false;
    [[nodiscard]] std::string describe() const;
    [[nodiscard]] Json toJson() const;
};

struct EquivResult {
    EquivStatus status = EquivStatus::NotRun;
    std::string method;  // "bdd", "sat", "exhaustive-simulation", "random-simulation"
    std::string detail;
    uint64_t vectors = 0;
    bool exhaustive = false;
    Counterexample cex;
    double seconds = 0;
    [[nodiscard]] Json toJson() const;
};

struct SimOptions {
    std::string mode = "auto";      // auto | exhaustive | random
    unsigned exhaustiveLimit = 18;  // auto: exhaustive when the design has at most this many input bits
    uint64_t randomVectors = 1000;
    uint64_t seed = 42;
    double rtlTimeBudgetSeconds = 60;  // stop the RTL interpreter loop after this long (0 = no limit)
};

/// Formal check by ROBDDs built in one shared manager; inputs and outputs are matched by name.
EquivResult checkEquivalenceBdd(const Network& ref, const Network& impl, BddLimits limits);
/// Formal check by miter + DPLL SAT (requires COREFLOW_ENABLE_SAT).
EquivResult checkEquivalenceSat(const Network& ref, const Network& impl, uint64_t decisionLimit);
/// Network-vs-network simulation (exhaustive or seeded random).
EquivResult simulateEquivalence(const Network& ref, const Network& impl, const SimOptions& opts);
/// Independent RTL interpreter vs. a gate-level network (ports of `impl` must come from the same RTL).
EquivResult simulateAgainstRtl(const RtlEvaluator& rtl, const Network& impl, const SimOptions& opts);

}  // namespace coreflow
