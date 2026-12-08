#pragma once
// Independently switchable Boolean optimisation passes and an iterative, cost-gated pass manager.
#include <functional>
#include <string>
#include <vector>

#include "coreflow/ir/network.hpp"
#include "coreflow/utils/json.hpp"

namespace coreflow {

enum class Objective { Area, Delay, Balanced };
const char* toString(Objective o);
Objective objectiveFromString(const std::string& s);  // throws CoreFlowError

/// Cost of a candidate network, measured after technology mapping with the selected library.
struct Cost {
    double area = 0;
    double delay = 0;  // estimated critical-path delay
    size_t gates = 0;  // mapped cells
    unsigned depth = 0;
};
/// True when `a` is strictly better than `b` for the objective (lexicographic, tolerance 1e-9).
bool isBetter(const Cost& a, const Cost& b, Objective obj);
Json toJson(const Cost& c);

using CostFn = std::function<Cost(const Network&)>;

// ---- individual passes (each is a full rebuild applying exactly one family of rules)
Network passConstantFolding(const Network& n);
Network passBooleanIdentities(const Network& n);  // idempotence + complement elimination
Network passDoubleNegation(const Network& n);
Network passAbsorption(const Network& n);
Network passMuxSimplification(const Network& n);
Network passCommonFactor(const Network& n);
Network passStructuralHashing(const Network& n);  // also common-subexpression elimination
Network passDeMorgan(const Network& n);           // inverter absorption into NAND/NOR/XNOR and back
Network passDeadLogic(const Network& n);

struct PassSpec {
    std::string name;
    std::function<Network(const Network&)> run;
};

/// Pass-name -> implementation in canonical execution order.
const std::vector<PassSpec>& allPasses();

struct PassRecord {
    std::string pass;
    int iteration = 0;
    Cost before, after;
    size_t nodesBefore = 0, nodesAfter = 0;
    bool accepted = false;
};

struct PassManagerResult {
    std::vector<PassRecord> records;
    int iterations = 0;
    bool converged = false;
};

class PassManager {
  public:
    explicit PassManager(std::vector<PassSpec> passes) : passes_(std::move(passes)) {}
    /// Runs the passes round-robin until a full round yields no strict cost improvement (or maxIterations).
    /// A pass result is adopted only if it is strictly better than the current network.
    PassManagerResult run(Network& net, const CostFn& cost, Objective obj, int maxIterations) const;

  private:
    std::vector<PassSpec> passes_;
};

}  // namespace coreflow
