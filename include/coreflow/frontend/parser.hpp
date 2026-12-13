#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "coreflow/frontend/ast.hpp"

namespace coreflow::frontend {

/// Source-level options shared by every file that is parsed.
struct ParseOptions {
    std::vector<std::string> defines;      ///< "NAME" or "NAME=VALUE" (like -D)
    std::vector<std::string> includeDirs;  ///< extra `include search directories (like -I)
    bool xAsZero = false;                  ///< resolve x/z bits in expressions to 0 (with a warning)
    bool ignoreInitial = false;  ///< skip `initial` blocks (with a warning) instead of rejecting them
};

/// Parses one source text, appending its modules to `design`.
/// Syntax errors and explicitly unsupported constructs are reported to `diag` and throw FrontendError.
void parseSource(std::string_view source, const std::string& fileName, Diagnostics& diag, ast::Design& design,
                 const ParseOptions& opts = {});

/// Reads and parses a file (throws CoreFlowError when it cannot be read).
void parseFile(const std::string& path, Diagnostics& diag, ast::Design& design,
               const ParseOptions& opts = {});

}  // namespace coreflow::frontend
