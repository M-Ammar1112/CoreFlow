#pragma once
// Bit-parallel (64 patterns per word) simulation of Boolean networks and mapped netlists.
#include <cstdint>
#include <vector>

#include "coreflow/ir/network.hpp"
#include "coreflow/mapping/netlist.hpp"

namespace coreflow {

/// `inputWords[i]` holds 64 patterns for input i. Returns one word per output.
std::vector<uint64_t> simulate(const Network& net, const std::vector<uint64_t>& inputWords);
std::vector<uint64_t> simulate(const MappedNetlist& nl, const std::vector<uint64_t>& inputWords);

}  // namespace coreflow
