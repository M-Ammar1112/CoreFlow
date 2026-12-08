#include "coreflow/synthesis/cost.hpp"

namespace coreflow {

CostFn makeMappedCostFn(std::shared_ptr<const Library> lib, Objective objective) {
    return [lib = std::move(lib), objective](const Network& n) {
        MapOptions o;
        o.objective = objective;
        MapResult r = mapNetwork(n, lib, o);
        return computeCost(r.netlist);
    };
}

}  // namespace coreflow
