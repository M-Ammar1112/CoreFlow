#pragma once
#include <memory>

#include "coreflow/mapping/mapper.hpp"

namespace coreflow {

/// Cost function that technology-maps a candidate with `lib` and returns the mapped cost.
CostFn makeMappedCostFn(std::shared_ptr<const Library> lib, Objective objective);

}  // namespace coreflow
