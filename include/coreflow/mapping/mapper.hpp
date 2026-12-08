#pragma once
// Technology mapping: library-driven decomposition, 3-input cut enumeration, truth-table matching,
// area-flow / arrival-time cost selection and cover extraction.
#include <memory>

#include "coreflow/mapping/netlist.hpp"

namespace coreflow {

struct MapOptions {
    Objective objective = Objective::Area;
};

struct MapStats {
    std::string chosenMode;   // "cut" or "direct"
    bool decomposed = false;  // the library lacked some gate types and the network was decomposed first
    size_t gatesBeforeLegalize = 0, gatesAfterLegalize = 0;
    Cost directCost, cutCost;  // both mapping modes are evaluated; the better one is kept
};

struct MapResult {
    MappedNetlist netlist;
    MapStats stats;
};

/// Rewrites `net` so that every gate type has a (possibly tied-input) cell in `lib`.
/// Throws CoreFlowError when the library is not functionally complete.
Network legalizeForLibrary(const Network& net, const Library& lib, bool* changed = nullptr);

MapResult mapNetwork(const Network& net, const std::shared_ptr<const Library>& lib,
                     const MapOptions& opts = {});

}  // namespace coreflow
