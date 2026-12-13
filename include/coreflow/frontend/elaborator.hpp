#pragma once
#include <string>
#include <vector>

#include "coreflow/frontend/ast.hpp"
#include "coreflow/ir/network.hpp"

namespace coreflow::frontend {

struct ElabOptions {
    bool allowLatches =
        true;  // infer level-sensitive latches for bits assigned on only some paths (else: error)
};

struct ElabResult {
    Network network;
    std::string top;
    size_t removedRegisters = 0;  // state bits that cannot influence any output (removed)
};

/// Name of the single module that is not instantiated by any other module.
/// Reports an error and throws FrontendError when it is not unique.
std::string findTopModule(const ast::Design& design, Diagnostics& diag);

/// Semantic validation + signal elaboration + bit-level lowering of `top` (hierarchy is flattened).
/// All problems (undeclared/undriven signals, multiple drivers, latches, loops, unsupported constructs)
/// are reported to `diag`; FrontendError is thrown when any error was found.
ElabResult elaborate(const ast::Design& design, const std::string& top, Diagnostics& diag,
                     const ElabOptions& opts = {});

/// Constant-evaluates an expression made of numbers and the given parameters (used by the RTL evaluator too).
}  // namespace coreflow::frontend
