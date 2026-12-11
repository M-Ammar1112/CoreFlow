#pragma once
// Lightweight combinational area / timing analysis. Not sign-off timing: nominal per-cell delays only,
// no wire load, slew, or fan-out dependence. Library values are illustrative estimates.
#include <map>
#include <string>
#include <vector>

#include "coreflow/mapping/netlist.hpp"

namespace coreflow {

struct PathStep {
    std::string instance;  // instance name, or the input port for the first step
    std::string cellType;  // empty for primary inputs
    std::string net;
    double delay = 0;    // cell delay contributed by this step
    double arrival = 0;  // arrival time at the net
};

struct NetlistAnalysis {
    size_t cellCount = 0;  // combinational cells + registers
    size_t registerCount = 0;
    double registerArea = 0;
    std::map<std::string, size_t> cellsByType;
    std::map<std::string, double> areaByType;
    double totalArea = 0;
    unsigned maxDepth = 0;
    double avgFanout = 0;
    size_t maxFanout = 0;
    double criticalDelay = 0;
    std::string criticalOutput;
    std::vector<PathStep> criticalPath;  // from input to output
    std::vector<double> arrival;         // per net
    std::vector<unsigned> cellLevel;     // per cell
    size_t numInputBits = 0, numOutputBits = 0;
};

NetlistAnalysis analyze(const MappedNetlist& nl);
Json toJson(const NetlistAnalysis& a, bool includeArrivals = false);

struct NetworkStats {
    size_t inputs = 0, outputs = 0, gates = 0;
    unsigned depth = 0;
    std::map<std::string, size_t> byType;
};
NetworkStats analyzeNetwork(const Network& n);
Json toJson(const NetworkStats& s);

}  // namespace coreflow
