#pragma once
// Synthesis strategies: basic, bdd, aig, qm, hybrid. Every candidate is technology-mapped and costed;
// a candidate that does not strictly improve the selected objective is rejected.
#include <map>
#include <string>
#include <vector>

#include "coreflow/optimization/pass_manager.hpp"
#include "coreflow/synthesis/aig.hpp"
#include "coreflow/synthesis/bdd.hpp"
#include "coreflow/synthesis/qm.hpp"
#include "coreflow/utils/logger.hpp"

namespace coreflow {

enum class Strategy { Basic, Bdd, Aig, Qm, Hybrid };
const char* toString(Strategy s);
Strategy strategyFromString(const std::string& s);  // throws CoreFlowError

struct OptimizationOptions {
    std::map<std::string, bool> passes;  // pass name -> enabled (missing = enabled)
    bool useBdd = true;                  // allow BDD steps (bdd strategy always uses them)
    bool useAig = true;                  // allow AIG steps in the hybrid strategy
    size_t maxBddNodes = 100000;
    double bddTimeLimitSeconds = 10.0;
    unsigned maxQmInputs = 8;
    double coneTimeBudgetSeconds =
        60.0;  // total time for per-cone QM/BDD resynthesis (each try re-maps the design)
    unsigned maxBddConeInputs = 12;  // hybrid: BDD resynthesis only for cones with at most this many inputs
    int maxIterations = 10;
    [[nodiscard]] bool passEnabled(const std::string& n) const {
        auto it = passes.find(n);
        return it == passes.end() || it->second;
    }
};

struct SynthesisStats {
    Strategy strategy = Strategy::Basic;
    Objective objective = Objective::Area;
    Cost initial, final;
    size_t gatesInitial = 0, gatesFinal = 0;
    unsigned depthInitial = 0, depthFinal = 0;
    int iterations = 0;
    std::vector<PassRecord> passRecords;
    std::vector<std::string> events;  // human-readable decisions, in order

    struct BddInfo {
        bool executed = false, limitHit = false, accepted = false;
        std::string ordering;  // chosen variable order
        size_t sharedNodes = 0, managerNodes = 0, cacheHits = 0, cacheLookups = 0;
        struct Try {
            std::string ordering;
            bool ok = false;
            size_t nodes = 0;
            std::string note;
        };
        std::vector<Try> tries;
        size_t conesTried = 0, conesReplaced = 0;  // hybrid cone-level BDD resynthesis
        Json dump;
    } bdd;
    struct AigInfo {
        bool executed = false, accepted = false;
        size_t andsBefore = 0, andsAfter = 0;
        unsigned depthBefore = 0, depthAfter = 0;
        Json dump;
    } aig;
    struct QmInfo {
        bool executed = false;
        size_t conesTried = 0, conesReplaced = 0, conesSkippedTooLarge = 0;
        size_t primes = 0, essentials = 0;
        Json cones = Json::array();
    } qm;
    std::string fallback;  // non-empty when the requested strategy fell back to another one
};

/// Runs a strategy on a lowered network and returns the (never costlier) optimised network.
Network synthesize(const Network& lowered, Strategy strategy, const OptimizationOptions& opts,
                   const CostFn& cost, Objective objective, SynthesisStats& stats, Logger* log = nullptr);

Json toJson(const SynthesisStats& s);

}  // namespace coreflow
