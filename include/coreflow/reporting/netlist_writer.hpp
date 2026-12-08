#pragma once
#include <string>

#include "coreflow/mapping/netlist.hpp"

namespace coreflow {

/// Structural Verilog: original module interface, wires, explicit cell instances (no behavioural RTL).
std::string writeVerilog(const MappedNetlist& nl);
/// Self-checking-free testbench printing all input/output values (exhaustive up to 16 input bits, else seeded
/// random).
std::string writeTestbench(const MappedNetlist& nl);
std::string writeDot(const MappedNetlist& nl);
std::string writeDot(const Network& net, const std::string& title);
Json networkToJson(const Network& net);

}  // namespace coreflow
