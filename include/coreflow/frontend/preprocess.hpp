#pragma once
// Verilog/SystemVerilog text preprocessor: `define / `undef / `ifdef / `ifndef / `elsif / `else / `endif /
// `include and macro expansion. Line structure is preserved (directive lines become blank lines), so
// diagnostics keep pointing at the right source line.
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow::frontend {

struct Macro {
    std::vector<std::string> params;  // empty for object-like macros
    bool functionLike = false;
    std::string body;
};
using MacroTable = std::map<std::string, Macro>;

/// Expands directives in `source`. `file` is used to resolve relative `include paths (and, with
/// `includeDirs`, extra search directories). Problems are reported as errors through `diag` (FrontendError is
/// thrown).
std::string preprocess(std::string_view source, const std::string& file, Diagnostics& diag,
                       MacroTable& macros, const std::vector<std::string>& includeDirs = {});

}  // namespace coreflow::frontend
