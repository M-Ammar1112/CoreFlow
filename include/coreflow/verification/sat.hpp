#pragma once
// Small DPLL SAT solver (two-watched-literal propagation, chronological backtracking).
// Intended for miter checks of small/medium circuits; gives up (Unknown) at a decision limit.
#include <cstdint>
#include <vector>

namespace coreflow {

struct SatResult {
    enum class Status { Sat, Unsat, Unknown } status = Status::Unknown;
    std::vector<bool> model;  // index = variable (1-based; index 0 unused), valid when Sat
    uint64_t decisions = 0;
};

/// Clauses use DIMACS-style literals (+v / -v, v >= 1).
SatResult solveSat(int numVars, const std::vector<std::vector<int>>& clauses, uint64_t decisionLimit,
                   int firstDecisionVars);

}  // namespace coreflow
