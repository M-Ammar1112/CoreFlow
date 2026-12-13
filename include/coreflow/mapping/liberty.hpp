#pragma once
// Reader for Synopsys Liberty (.lib) cell libraries.
//
// What is read: `cell` groups with an `area`, single-output combinational cells (the `function` of their
// output pin, 1 to 6 inputs), and simple sequential cells: a rising-edge `ff` with optional active-low
// asynchronous clear or preset, and an active-high `latch`. Delay is *estimated* as the mean of all
// `cell_rise` / `cell_fall` table entries of the output pin's timing arcs (converted to ns); setup as the
// mean of the `*_constraint` tables. Nothing here is a timing signoff: there is no slew/load interpolation
// yet.
//
// What is skipped (and reported in `Library::notes`): multi-output, bus, tri-state and clock-gating cells,
// scan flip-flops, cells with falling-edge clocks or active-high resets, multi-bit cells, cells whose
// function is not a plain Boolean expression, tie cells, and anything marked `dont_use` or matching a
// `--dont-use` pattern.
#include <string>
#include <vector>

#include "coreflow/mapping/library.hpp"

namespace coreflow {

/// Parses Liberty text. `fileName` is only used in error messages. `dontUse`: glob patterns (`*`, `?`).
/// Throws CoreFlowError ("file:line: error: ...") on syntax errors or when no usable cell remains.
Library parseLiberty(const std::string& text, const std::string& fileName,
                     const std::vector<std::string>& dontUse = {});

/// Glob match with `*` and `?` (used for dont-use patterns).
bool globMatch(const std::string& pattern, const std::string& text);

/// Converts a Liberty function (`!A`, `A'`, `A*B`, `A B`, `A+B`, `A^B`, `(...)`, 0/1) to CoreFlow's
/// cell-function syntax (`~ & | ^`). Throws CoreFlowError for anything else.
std::string libertyFunctionToExpr(const std::string& fn);

}  // namespace coreflow
