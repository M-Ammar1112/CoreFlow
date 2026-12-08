#pragma once
#include <string>
#include <string_view>

#include "coreflow/frontend/ast.hpp"

namespace coreflow::frontend {

/// Parses one source text, appending its modules to `design`.
/// Syntax errors and explicitly unsupported constructs are reported to `diag` and throw FrontendError.
void parseSource(std::string_view source, const std::string& fileName, Diagnostics& diag,
                 ast::Design& design);

/// Reads and parses a file (throws CoreFlowError when it cannot be read).
void parseFile(const std::string& path, Diagnostics& diag, ast::Design& design);

}  // namespace coreflow::frontend
