#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow::frontend {

enum class TokKind : uint8_t { Identifier, Keyword, Number, Symbol, String, End };

struct Token {
    TokKind kind = TokKind::End;
    std::string text;  // identifier / keyword / symbol spelling
    SourceLoc loc;
    // numeric literals
    uint64_t value = 0;
    int width = 0;          // 0 = unsized (self-determined 32 bits)
    bool hasXz = false;     // x/z/? digits present
    uint64_t xzMask = 0;    // the bits that are x/z/? (wildcards)
    bool fill = false;      // '0 / '1 (value = 0 or 1)
    bool isSigned = false;  // 's' base flag
    bool sized = false;
};

/// Tokenises Verilog source. Lexical problems are reported through `diag` (and throw FrontendError).
std::vector<Token> lex(std::string_view source, uint32_t fileId, Diagnostics& diag);

}  // namespace coreflow::frontend
