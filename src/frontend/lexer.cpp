#include "coreflow/frontend/lexer.hpp"

#include <cctype>
#include <unordered_set>

namespace coreflow::frontend {
namespace {

const std::unordered_set<std::string_view>& keywords() {
    static const std::unordered_set<std::string_view> k = {
        "module",     "endmodule",   "input",        "output",      "inout",        "wire",     "reg",
        "assign",     "always",      "always_ff",    "always_comb", "always_latch", "begin",    "end",
        "if",         "else",        "case",         "casez",       "casex",        "endcase",  "default",
        "parameter",  "localparam",  "signed",       "unsigned",    "integer",      "initial",  "posedge",
        "negedge",    "or",          "generate",     "endgenerate", "genvar",       "for",      "while",
        "function",   "endfunction", "task",         "endtask",     "tri",          "supply0",  "supply1",
        "real",       "time",        "defparam",     "repeat",      "forever",      "fork",     "join",
        "wait",       "logic",       "bit",          "byte",        "shortint",     "int",      "longint",
        "typedef",    "enum",        "struct",       "union",       "packed",       "package",  "endpackage",
        "import",     "automatic",   "static",       "return",      "break",        "continue", "unique",
        "unique0",    "priority",    "inside",       "iff",         "var",          "const",    "void",
        "foreach",    "interface",   "endinterface", "modport",     "class",        "endclass", "program",
        "endprogram", "type",        "do",           "final",       "wand",         "wor",      "assert",
        "assume",     "cover",       "property",     "sequence",    "string",       "chandle",  "event",
        "shortreal",  "ref",         "export"};
    return k;
}

class Lexer {
  public:
    Lexer(std::string_view src, uint32_t file, Diagnostics& diag) : s_(src), file_(file), diag_(diag) {}

    std::vector<Token> run() {
        std::vector<Token> out;
        for (;;) {
            skipTrivia();
            if (pos_ >= s_.size()) break;
            out.push_back(next());
        }
        Token end;
        end.kind = TokKind::End;
        end.loc = here();
        out.push_back(end);
        return out;
    }

  private:
    SourceLoc here() const { return {file_, line_, col_}; }
    char peek(size_t k = 0) const { return pos_ + k < s_.size() ? s_[pos_ + k] : '\0'; }
    char get() {
        char c = s_[pos_++];
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else
            ++col_;
        return c;
    }
    [[noreturn]] void fail(SourceLoc loc, const std::string& msg) {
        diag_.error(loc, msg);
        throw FrontendError(diag_.format(diag_.all().back()));
    }

    void skipTrivia() {
        for (;;) {
            char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                get();
                continue;
            }
            if (c == '/' && peek(1) == '/') {
                while (pos_ < s_.size() && peek() != '\n') get();
                continue;
            }
            if (c == '/' && peek(1) == '*') {
                SourceLoc loc = here();
                get();
                get();
                while (pos_ < s_.size() && !(peek() == '*' && peek(1) == '/')) get();
                if (pos_ >= s_.size()) fail(loc, "unterminated block comment");
                get();
                get();
                continue;
            }
            if (c == '`') {  // compiler directive: ignored line, but never silently
                SourceLoc loc = here();
                std::string line;
                while (pos_ < s_.size() && peek() != '\n') line += get();
                if (line.rfind("`timescale", 0) != 0)
                    diag_.warning(loc, "compiler directive '" + line + "' is ignored");
                continue;
            }
            if (c == '(' && peek(1) == '*' && peek(2) != ')') {  // attribute (* ... *)
                SourceLoc loc = here();
                get();
                get();
                while (pos_ < s_.size() && !(peek() == '*' && peek(1) == ')')) get();
                if (pos_ >= s_.size()) fail(loc, "unterminated attribute");
                get();
                get();
                diag_.warning(loc, "attribute is ignored");
                continue;
            }
            return;
        }
    }

    static bool isIdStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
    static bool isIdChar(char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
    }

    Token next() {
        Token t;
        t.loc = here();
        char c = peek();
        if (isIdStart(c) || (c == '\\')) {
            if (c == '\\') {  // escaped identifier: up to whitespace
                get();
                while (pos_ < s_.size() && !std::isspace(static_cast<unsigned char>(peek()))) t.text += get();
            } else {
                while (isIdChar(peek())) t.text += get();
            }
            t.kind = (c != '\\' && keywords().count(t.text)) ? TokKind::Keyword : TokKind::Identifier;
            return t;
        }
        if (c == '$') {  // system task / function names
            t.kind = TokKind::Identifier;
            while (isIdChar(peek())) t.text += get();
            return t;
        }
        if (c == '\'' &&
            (peek(1) == '0' || peek(1) == '1' || peek(1) == 'x' || peek(1) == 'X' || peek(1) == 'z' ||
             peek(1) == 'Z') &&
            !std::isalnum(static_cast<unsigned char>(peek(2))) &&
            peek(2) != '_') {  // '0 '1 'x 'z fill literals
            get();
            char d = get();
            t.kind = TokKind::Number;
            t.fill = true;
            if (d == '0' || d == '1') {
                t.value = d == '1' ? 1u : 0u;
            } else {
                t.hasXz = true;
                t.xzMask = ~uint64_t{0};
            }
            return t;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '\'' && std::isalpha(static_cast<unsigned char>(peek(1)))))
            return number(t);
        if (c == '"') {  // string literal (only meaningful in ignored system tasks)
            get();
            while (pos_ < s_.size() && peek() != '"') {
                if (peek() == '\\' && pos_ + 1 < s_.size()) get();
                t.text += get();
            }
            if (pos_ >= s_.size()) fail(t.loc, "unterminated string literal");
            get();
            t.kind = TokKind::String;
            return t;
        }
        return symbol(t);
    }

    Token number(Token t) {
        t.kind = TokKind::Number;
        std::string sizeDigits;
        while (std::isdigit(static_cast<unsigned char>(peek())) || (peek() == '_' && !sizeDigits.empty())) {
            char ch = get();
            if (ch != '_') sizeDigits += ch;
        }
        if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1))))
            fail(t.loc, "real-valued literals are not supported");
        // allow "8 'hFF" (spaces) only when directly followed by a quote after blanks
        size_t save = pos_;
        uint32_t sl = line_, sc = col_;
        while (peek() == ' ' || peek() == '\t') get();
        if (peek() != '\'' || sizeDigits.empty()) {
            pos_ = save;
            line_ = sl;
            col_ = sc;
        }
        if (peek() != '\'' || peek(1) == '(') {  // plain decimal (also `4'(expr)`: size cast)
            if (sizeDigits.size() > 20) fail(t.loc, "decimal literal too large (limit: 64 bits)");
            unsigned long long v = std::stoull(sizeDigits);
            t.value = v;
            int bits = 0;
            for (unsigned long long x = v; x; x >>= 1) ++bits;
            t.width = 0;
            t.sized = false;
            t.isSigned =
                bits < 32;  // an unbased decimal literal is a signed integer (unless it needs 32+ bits)
            if (bits > 32) {
                t.width = bits;
            }
            return t;
        }
        get();  // quote
        if (peek() == 's' || peek() == 'S') {
            get();
            t.isSigned = true;
        }
        char base = static_cast<char>(std::tolower(static_cast<unsigned char>(get())));
        int radixBits = 0;
        switch (base) {
            case 'b':
                radixBits = 1;
                break;
            case 'o':
                radixBits = 3;
                break;
            case 'h':
                radixBits = 4;
                break;
            case 'd':
                radixBits = 0;
                break;
            default:
                fail(t.loc, std::string("invalid number base '") + base + "'");
        }
        while (peek() == ' ' || peek() == '\t') get();
        std::string digits;
        while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_' || peek() == '?') {
            char ch = get();
            if (ch != '_') digits += ch;
        }
        if (digits.empty()) fail(t.loc, "number literal has no digits");
        int declWidth = sizeDigits.empty() ? 0 : std::stoi(sizeDigits);
        if (!sizeDigits.empty() && declWidth == 0) fail(t.loc, "zero-width literal");
        if (declWidth > 64) fail(t.loc, "literals wider than 64 bits are not supported");
        t.sized = !sizeDigits.empty();
        uint64_t v = 0;
        int usedBits = 0;
        if (radixBits == 0) {
            for (char ch : digits) {
                if (ch == 'x' || ch == 'X' || ch == 'z' || ch == 'Z' || ch == '?') {
                    t.hasXz = true;
                    continue;
                }
                if (!std::isdigit(static_cast<unsigned char>(ch)))
                    fail(t.loc, "invalid decimal digit in literal");
                v = v * 10 + static_cast<uint64_t>(ch - '0');
            }
            for (uint64_t x = v; x; x >>= 1) ++usedBits;
        } else {
            for (char ch : digits) {
                int d;
                bool xzDigit = false;
                if (ch == 'x' || ch == 'X' || ch == 'z' || ch == 'Z' || ch == '?') {
                    t.hasXz = true;
                    xzDigit = true;
                    d = 0;
                } else if (std::isdigit(static_cast<unsigned char>(ch)))
                    d = ch - '0';
                else if (std::isxdigit(static_cast<unsigned char>(ch)))
                    d = std::tolower(static_cast<unsigned char>(ch)) - 'a' + 10;
                else
                    fail(t.loc, "invalid digit in literal");
                if (d >= (1 << radixBits)) fail(t.loc, "digit out of range for the literal's base");
                if (usedBits + radixBits > 64 && v >> (64 - radixBits))
                    fail(t.loc, "literal wider than 64 bits");
                v = (v << radixBits) | static_cast<uint64_t>(d);
                t.xzMask = (t.xzMask << radixBits) | (xzDigit ? ((uint64_t{1} << radixBits) - 1) : 0);
                usedBits += radixBits;
            }
        }
        t.width = declWidth;
        if (declWidth > 0 && declWidth < 64) {
            uint64_t mask = (1ull << declWidth) - 1;
            if (v & ~mask)
                diag_.warning(t.loc, "literal value does not fit in " + std::to_string(declWidth) +
                                         " bits and is truncated");
            v &= mask;
            t.xzMask &= mask;
        }
        t.value = v;
        return t;
    }

    Token symbol(Token t) {
        t.kind = TokKind::Symbol;
        static const char* four[] = {"<<<=", ">>>="};
        static const char* three[] = {"===", "!==", "<<<", ">>>", "==?", "!=?", "<<=", ">>="};
        static const char* two[] = {"<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "~&", "~|",
                                    "~^", "^~", "**", "+:", "-:", "++", "--", "+=", "-=", "*=",
                                    "/=", "%=", "&=", "|=", "^=", "::", "->", "'{"};
        for (const char* s : four)
            if (s_.substr(pos_, 4) == s) {
                t.text = s;
                for (int i = 0; i < 4; ++i) get();
                return t;
            }
        for (const char* s : three)
            if (s_.substr(pos_, 3) == s) {
                t.text = s;
                get();
                get();
                get();
                return t;
            }
        for (const char* s : two)
            if (s_.substr(pos_, 2) == s) {
                t.text = s;
                get();
                get();
                return t;
            }
        char c = peek();
        if (std::string_view("()[]{}.,;:#@=?+-*/%&|^~!<>'$").find(c) == std::string_view::npos)
            fail(t.loc, std::string("unexpected character '") + c + "'");
        t.text = std::string(1, get());
        return t;
    }

    std::string_view s_;
    uint32_t file_;
    Diagnostics& diag_;
    size_t pos_ = 0;
    uint32_t line_ = 1, col_ = 1;
};

}  // namespace

std::vector<Token> lex(std::string_view source, uint32_t fileId, Diagnostics& diag) {
    return Lexer(source, fileId, diag).run();
}

}  // namespace coreflow::frontend
