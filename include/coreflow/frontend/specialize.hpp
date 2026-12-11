#pragma once
// Specializer: expands a parsed (surface) module for concrete parameter values into the core AST.
//
// It evaluates parameters and constant expressions, unrolls generate and procedural loops, inlines functions
// and tasks, resolves typedefs/enums/packed structs/packages, flattens memories and multi-dimensional arrays
// into individual signals, lowers variable bit/part selects into multiplexer/decoder chains, and rewrites
// SystemVerilog conveniences (inside, casts, assignment patterns, ++/+=, ...) into the Verilog-2005
// constructs plus the small set of core extensions understood by the elaborator and the RTL interpreter
// (signed arithmetic, Cast, wildcards).
//
// The result contains no parameters, generate constructs, loops, calls or typedef references.
#include <map>
#include <memory>
#include <string>

#include "coreflow/frontend/ast.hpp"

namespace coreflow::frontend {

class Specializer {
  public:
    Specializer(const ast::Design& design, Diagnostics& diag);
    ~Specializer();
    Specializer(const Specializer&) = delete;
    Specializer& operator=(const Specializer&) = delete;

    /// Core-AST version of `m` for the given parameter overrides (name -> value). The reference stays valid
    /// for the lifetime of the Specializer. Errors are reported through the Diagnostics given at
    /// construction.
    const ast::Module& specialize(const ast::Module& m, const std::map<std::string, int64_t>& overrides);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace coreflow::frontend
