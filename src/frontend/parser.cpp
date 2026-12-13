#include "coreflow/frontend/parser.hpp"

#include <fstream>
#include <sstream>

#include "coreflow/frontend/lexer.hpp"
#include "coreflow/frontend/preprocess.hpp"

namespace coreflow::frontend {
using namespace ast;

namespace {

struct BinInfo {
    BinaryOp op;
    int prec;
};

class Parser {
  public:
    Parser(std::vector<Token> toks, Diagnostics& diag, Design& design, bool ignoreInitial = false)
        : t_(std::move(toks)), diag_(diag), design_(design), ignoreInitial_(ignoreInitial) {}

    void parseAll() {
        while (cur().kind != TokKind::End) {
            if (isKw("module"))
                design_.modules.push_back(parseModule());
            else if (isKw("package"))
                design_.packages.push_back(parsePackage());
            else if (isKw("interface") || isKw("program") || isKw("class"))
                unsupported(cur().loc, "'" + cur().text + "' declarations");
            else if (acceptSym(";"))
                continue;
            else if (isTimeDirective())
                skipToSemicolon();
            else
                parseItem(design_.unit, /*topLevel=*/true);
        }
    }

  private:
    // ------------------------------------------------------------------ token helpers
    const Token& cur() const { return t_[pos_]; }
    const Token& ahead(size_t k = 1) const { return t_[std::min(pos_ + k, t_.size() - 1)]; }
    void advance() {
        if (pos_ + 1 < t_.size()) ++pos_;
    }
    bool isSym(const char* s) const { return cur().kind == TokKind::Symbol && cur().text == s; }
    bool isKw(const char* s) const { return cur().kind == TokKind::Keyword && cur().text == s; }
    bool aheadSym(size_t k, const char* s) const {
        return ahead(k).kind == TokKind::Symbol && ahead(k).text == s;
    }
    bool acceptSym(const char* s) {
        if (isSym(s)) {
            advance();
            return true;
        }
        return false;
    }
    bool acceptKw(const char* s) {
        if (isKw(s)) {
            advance();
            return true;
        }
        return false;
    }
    [[noreturn]] void fail(SourceLoc loc, const std::string& msg) {
        diag_.error(loc, msg);
        throw FrontendError(diag_.format(diag_.all().back()));
    }
    [[noreturn]] void unsupported(SourceLoc loc, const std::string& what) {
        fail(loc, "unsupported construct: " + what + " (see docs/VERILOG_SUBSET.md)");
    }
    void expectSym(const char* s) {
        if (!acceptSym(s))
            fail(cur().loc, std::string("expected '") + s + "' but found '" + describe() + "'");
    }
    void expectKw(const char* s) {
        if (!acceptKw(s)) fail(cur().loc, std::string("expected '") + s + "' but found '" + describe() + "'");
    }
    std::string describe() const {
        return cur().kind == TokKind::End      ? "end of file"
               : cur().kind == TokKind::Number ? "number"
               : cur().kind == TokKind::String ? "string"
                                               : cur().text;
    }
    std::string expectIdent(const char* what) {
        if (cur().kind != TokKind::Identifier || cur().text[0] == '$')
            fail(cur().loc, std::string("expected ") + what + " but found '" + describe() + "'");
        std::string s = cur().text;
        advance();
        return s;
    }
    void optionalLabel() {  // `end : name`, `endmodule : name`
        if (isSym(":") && ahead().kind == TokKind::Identifier) {
            advance();
            advance();
        }
    }
    bool isTimeDirective() const {
        return cur().kind == TokKind::Identifier &&
               (cur().text == "timeunit" || cur().text == "timeprecision");
    }
    /// Skips tokens up to and including the next ';' outside parentheses.
    void skipToSemicolon() {
        int depth = 0;
        while (cur().kind != TokKind::End) {
            if (isSym("(") || isSym("{") || isSym("[")) ++depth;
            if (isSym(")") || isSym("}") || isSym("]")) --depth;
            if (isSym(";") && depth <= 0) {
                advance();
                return;
            }
            advance();
        }
    }

    // ------------------------------------------------------------------ helpers for building the AST
    ExprPtr mkExpr(ExprKind k, SourceLoc loc) {
        auto e = std::make_unique<Expr>();
        e->kind = k;
        e->loc = loc;
        return e;
    }
    ExprPtr mkNum(uint64_t v, SourceLoc loc, int width = 0) {
        auto e = mkExpr(ExprKind::Number, loc);
        e->value = v;
        e->width = width;
        e->isSigned = width == 0;
        return e;
    }
    ExprPtr mkBin(BinaryOp op, ExprPtr a, ExprPtr b, SourceLoc loc) {
        auto e = mkExpr(ExprKind::Binary, loc);
        e->bop = op;
        e->ops.push_back(std::move(a));
        e->ops.push_back(std::move(b));
        return e;
    }
    StmtPtr mkAssign(StmtKind k, ExprPtr lhs, ExprPtr rhs, SourceLoc loc) {
        auto s = std::make_unique<Stmt>();
        s->kind = k;
        s->loc = loc;
        s->lhs = std::move(lhs);
        s->rhs = std::move(rhs);
        return s;
    }
    static std::string baseName(const Expr& e) {
        const Expr* p = &e;
        while ((p->kind == ExprKind::Index || p->kind == ExprKind::RangeSel || p->kind == ExprKind::PlusSel ||
                p->kind == ExprKind::Member) &&
               !p->ops.empty())
            p = p->ops[0].get();
        return p->name;
    }

    // ------------------------------------------------------------------ module / package
    Module parseModule() {
        Module m;
        m.loc = cur().loc;
        expectKw("module");
        if (!acceptKw("automatic")) acceptKw("static");
        m.name = expectIdent("module name");
        while (isKw("import")) parseImport(m);
        if (acceptSym("#")) {
            expectSym("(");
            if (!isSym(")")) {
                bool local = false;
                for (;;) {
                    if (isKw("parameter") || isKw("localparam")) {
                        local = isKw("localparam");
                        advance();
                    }
                    ParamDecl p = parseParamTypeAndName(local);
                    m.params.push_back(std::move(p));
                    if (!acceptSym(",")) break;
                }
            }
            expectSym(")");
        }
        if (acceptSym("(")) {
            if (!isSym(")")) parsePortList(m);
            expectSym(")");
        }
        expectSym(";");
        while (!isKw("endmodule")) {
            if (cur().kind == TokKind::End) fail(cur().loc, "missing 'endmodule'");
            parseItem(m, false);
        }
        advance();
        optionalLabel();
        return m;
    }

    Package parsePackage() {
        Package p;
        p.loc = cur().loc;
        expectKw("package");
        if (!acceptKw("automatic")) acceptKw("static");
        p.name = expectIdent("package name");
        expectSym(";");
        while (!isKw("endpackage")) {
            if (cur().kind == TokKind::End) fail(cur().loc, "missing 'endpackage'");
            if (isTimeDirective()) {
                skipToSemicolon();
                continue;
            }
            parseItem(p, false);
        }
        advance();
        optionalLabel();
        return p;
    }

    void parseImport(Items& it) {
        expectKw("import");
        for (;;) {
            std::string pkg = expectIdent("package name");
            expectSym("::");
            if (!acceptSym("*")) expectIdent("imported name");
            it.imports.push_back(pkg);
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    // ------------------------------------------------------------------ data types
    bool isIntKw() const {
        return isKw("int") || isKw("integer") || isKw("byte") || isKw("shortint") || isKw("longint");
    }
    bool isBaseTypeKw() const {
        return isKw("logic") || isKw("bit") || isKw("reg") || isKw("wire") || isKw("tri") || isIntKw();
    }
    /// True when the tokens at the cursor start a data type (keyword types, enum/struct, or a typedef name
    /// that is followed by a declarator).
    bool atTypeStart() const {
        if (isBaseTypeKw() || isKw("enum") || isKw("struct") || isKw("union") || isKw("var") ||
            isKw("signed") || isKw("unsigned"))
            return true;
        return atTypedefName();
    }
    /// `name ident` or `pkg::name ident` (a typedef'd type followed by a declarator, not an instance).
    bool atTypedefName() const {
        if (cur().kind != TokKind::Identifier || cur().text[0] == '$') return false;
        size_t k = 1;
        if (aheadSym(1, "::")) k = 3;
        if (aheadSym(k, "[")) return false;  // an indexed identifier, not a type
        if (ahead(k).kind != TokKind::Identifier) return false;
        if (aheadSym(k + 1, "(")) return false;  // `type_or_module inst (` is an instance
        return true;
    }

    DataType parseDataType(Items& scope) {
        DataType t;
        acceptKw("var");
        if (isKw("wire") || isKw("tri")) {
            t.net = NetKind::Wire;
            t.hasType = true;
            advance();
            if (isKw("logic") || isKw("bit")) advance();  // `wire logic [3:0]`
        } else if (isKw("reg")) {
            t.net = NetKind::Reg;
            t.hasType = true;
            advance();
        } else if (isKw("logic") || isKw("bit")) {
            t.net = NetKind::Logic;
            t.hasType = true;
            advance();
        } else if (isIntKw()) {
            const std::string k = cur().text;
            int w = k == "byte" ? 8 : k == "shortint" ? 16 : k == "longint" ? 64 : 32;
            t.net = NetKind::Logic;
            t.hasType = true;
            t.isSigned = true;
            t.dims.push_back({mkNum(static_cast<uint64_t>(w - 1), cur().loc), mkNum(0, cur().loc)});
            advance();
        } else if (isKw("enum") || isKw("struct") || isKw("union")) {
            t.typeName = parseInlineType(scope);
            t.net = NetKind::Logic;  // user-defined types are variables (4-state logic)
            t.hasType = true;
        } else if (cur().kind == TokKind::Identifier && cur().text[0] != '$') {
            t.typeName = cur().text;
            advance();
            if (isSym("::")) {
                advance();
                t.typeName += "::" + expectIdent("type name");
            }
            t.net = NetKind::Logic;
            t.hasType = true;
        }
        if (acceptKw("signed"))
            t.isSigned = true;
        else if (acceptKw("unsigned"))
            t.isSigned = false;
        while (isSym("[")) {
            Range r = parseRange();
            t.dims.push_back(std::move(r));
        }
        return t;
    }

    Range parseRange() {
        Range r;
        expectSym("[");
        r.msb = parseExpr();
        expectSym(":");
        r.lsb = parseExpr();
        expectSym("]");
        return r;
    }

    /// Optional unpacked dimensions after a declarator name: `[N]` -> [0:N-1], `[a:b]`.
    std::vector<Range> parseUnpackedDims() {
        std::vector<Range> out;
        while (isSym("[")) {
            SourceLoc loc = cur().loc;
            advance();
            Range r;
            ExprPtr first = parseExpr();
            if (acceptSym(":")) {
                r.msb = std::move(first);
                r.lsb = parseExpr();
            } else {  // [N]: N elements, stored as [0 : N-1]
                r.msb = mkNum(0, loc);
                r.lsb = mkBin(BinaryOp::Sub, std::move(first), mkNum(1, loc), loc);
            }
            expectSym("]");
            out.push_back(std::move(r));
        }
        return out;
    }

    int anon_ = 0;

    /// `enum [base] {A, B=2}` / `struct packed {...}`: registers an anonymous typedef in `scope`.
    std::string parseInlineType(Items& scope) {
        TypeDef td;
        td.loc = cur().loc;
        td.name = "$anon" + std::to_string(anon_++);
        parseTypeBody(scope, td);
        std::string n = td.name;
        scope.typedefs.push_back(std::move(td));
        return n;
    }

    void parseTypeBody(Items& scope, TypeDef& td) {
        if (acceptKw("enum")) {
            td.kind = TypeDef::Kind::Enum;
            if (!isSym("{")) td.base = parseDataType(scope);
            expectSym("{");
            for (;;) {
                EnumItem it;
                it.name = expectIdent("enumeration name");
                if (isSym("[")) unsupported(cur().loc, "enumeration name ranges");
                if (acceptSym("=")) it.value = parseExpr();
                td.enumItems.push_back(std::move(it));
                if (!acceptSym(",")) break;
            }
            expectSym("}");
            return;
        }
        td.kind = TypeDef::Kind::Struct;
        td.isUnion = isKw("union");
        advance();  // struct / union
        const bool packed = acceptKw("packed");
        // an unpacked struct is laid out like a packed one (the difference is not observable in synthesis);
        // unpacked unions would alias storage differently and stay unsupported
        if (!packed && td.isUnion) unsupported(td.loc, "unpacked unions (use 'union packed')");
        if (acceptKw("signed"))
            td.base.isSigned = true;
        else
            acceptKw("unsigned");
        expectSym("{");
        while (!isSym("}")) {
            DataType ft = parseDataType(scope);
            if (!ft.hasType && ft.dims.empty()) fail(cur().loc, "expected a field type in the struct");
            for (;;) {
                StructField f;
                f.name = expectIdent("field name");
                f.type = cloneType(ft);
                if (isSym("[")) unsupported(cur().loc, "unpacked struct fields");
                td.fields.push_back(std::move(f));
                if (!acceptSym(",")) break;
            }
            expectSym(";");
        }
        expectSym("}");
    }

    void parseTypedef(Items& it) {
        expectKw("typedef");
        TypeDef td;
        td.loc = cur().loc;
        if (isKw("enum") || isKw("struct") || isKw("union")) {
            parseTypeBody(it, td);
            // optional packed dimensions on the new type name are not supported
            td.name = expectIdent("type name");
        } else {
            td.kind = TypeDef::Kind::Alias;
            td.base = parseDataType(it);
            td.name = expectIdent("type name");
        }
        if (isSym("[")) unsupported(cur().loc, "unpacked array typedefs");
        expectSym(";");
        it.typedefs.push_back(std::move(td));
    }

    // ------------------------------------------------------------------ parameters
    /// After `parameter`: optional type, then `name = expr`.
    ParamDecl parseParamTypeAndName(bool local) {
        ParamDecl p;
        p.isLocal = local;
        if (isKw("type")) {
            p.isType = true;
            advance();
        } else {
            // optional type: skip (the declared width/sign is applied by the specializer through a cast)
            if (isIntKw() || isKw("logic") || isKw("bit") || isKw("reg") || isKw("signed") ||
                isKw("unsigned") || isSym("[") || atTypedefName()) {
                Items dummy;
                p.type = parseDataType(dummy);
            }
        }
        p.loc = cur().loc;
        p.name = expectIdent("parameter name");
        if (isSym("[")) unsupported(cur().loc, "unpacked array parameters");
        expectSym("=");
        p.value = p.isType ? parseTypeExprAsIdent() : parseExpr();
        return p;
    }
    ExprPtr parseTypeExprAsIdent() {
        Items it;
        DataType t = parseDataType(it);
        auto e = mkExpr(ExprKind::Ident, cur().loc);
        e->name = t.typeName;
        return e;
    }

    void parseParam(Items& it) {
        const bool local = isKw("localparam");
        advance();
        for (;;) {
            ParamDecl p = parseParamTypeAndName(local);
            if (p.isType) unsupported(p.loc, "type parameters ('parameter type')");
            it.params.push_back(std::move(p));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    // ------------------------------------------------------------------ ports
    void parsePortList(Module& m) {
        bool ansi = isKw("input") || isKw("output") || isKw("inout");
        if (!ansi) {
            for (;;) {
                m.portOrder.push_back(expectIdent("port name"));
                if (!acceptSym(",")) break;
            }
            return;
        }
        Direction dir = Direction::None;
        DataType type;
        for (;;) {
            if (isKw("input") || isKw("output") || isKw("inout")) {
                dir = isKw("input")    ? Direction::Input
                      : isKw("output") ? Direction::Output
                                       : Direction::Inout;
                advance();
                type = DataType{};
                if (isKw("signed") || isKw("unsigned") || isSym("[") || atTypeStart())
                    type = parseDataType(m);
            }
            Decl d;
            d.loc = cur().loc;
            d.name = expectIdent("port name");
            d.dir = dir;
            applyType(d, type);
            if (isSym("[")) unsupported(cur().loc, "array ports");
            if (acceptSym("=")) fail(d.loc, "default values on ports are not supported");
            m.portOrder.push_back(d.name);
            m.decls.push_back(std::move(d));
            if (!acceptSym(",")) break;
        }
    }

    static void applyType(Decl& d, const DataType& t) {
        d.net = t.net;
        d.isSigned = t.isSigned;
        d.typeName = t.typeName;
        for (size_t i = 0; i < t.dims.size(); ++i) {
            Range r{clone(*t.dims[i].msb), clone(*t.dims[i].lsb)};
            if (i == 0) {
                d.msb = std::move(r.msb);
                d.lsb = std::move(r.lsb);
            } else {
                d.extraDims.push_back(std::move(r));
            }
        }
    }

    // ------------------------------------------------------------------ module items
    void parseItem(Items& it, bool topLevel) {
        const Token& t = cur();
        if (t.kind == TokKind::Keyword && t.text == "or" && isGatePrimitive()) return parseGatePrimitive(it);
        if (t.kind == TokKind::Keyword) {
            const std::string& k = t.text;
            if (k == "input" || k == "output" || k == "inout") return parseDeclItem(it);
            if (k == "wire" || k == "reg" || k == "tri" || k == "logic" || k == "bit" || k == "int" ||
                k == "integer" || k == "byte" || k == "shortint" || k == "longint" || k == "var" ||
                k == "enum" || k == "struct" || k == "union")
                return parseDeclItem(it);
            if (k == "const") {
                advance();
                return parseDeclItem(it);
            }
            if (k == "parameter" || k == "localparam") return parseParam(it);
            if (k == "typedef") return parseTypedef(it);
            if (k == "import") return parseImport(it);
            if (k == "export") return skipToSemicolon();
            if (k == "assign") return parseAssign(it);
            if (k == "always" || k == "always_ff" || k == "always_comb" || k == "always_latch")
                return parseAlways(it);
            if (k == "initial") {
                if (!ignoreInitial_)
                    fail(t.loc,
                         "unsupported construct: 'initial' blocks (power-up values are not synthesised; "
                         "use a reset, or pass --ignore-initial to skip them with a warning)");
                diag_.warning(t.loc, "'initial' block ignored: power-up values are not synthesised");
                advance();
                (void)parseStmt();
                return;
            }
            if (k == "final") unsupported(t.loc, "'final' blocks");
            if (k == "real" || k == "time" || k == "shortreal" || k == "string" || k == "event" ||
                k == "chandle")
                unsupported(t.loc, "'" + k + "' declarations");
            if (k == "function" || k == "task") return parseFunction(it);
            if (k == "generate") {
                advance();
                while (!isKw("endgenerate")) {
                    if (cur().kind == TokKind::End) fail(cur().loc, "missing 'endgenerate'");
                    parseItem(it, false);
                }
                advance();
                return;
            }
            if (k == "genvar") return parseGenvar(it);
            if (k == "for" || k == "if" || k == "case" || k == "casez" || k == "casex" || k == "begin") {
                if (topLevel) fail(t.loc, "'" + k + "' is not allowed outside a module");
                return parseGenerateConstruct(it);
            }
            if (k == "assert" || k == "assume" || k == "cover") {
                diag_.warning(t.loc, "'" + k + "' (assertion) is ignored for synthesis");
                return skipToSemicolon();
            }
            if (k == "property" || k == "sequence") unsupported(t.loc, "'" + k + "' declarations");
            if (k == "defparam") unsupported(t.loc, "'defparam'");
            if (k == "supply0" || k == "supply1") unsupported(t.loc, "supply nets");
            if (k == "wand" || k == "wor") unsupported(t.loc, "wired nets");
            if (k == "modport" || k == "interface") unsupported(t.loc, "interfaces");
            fail(t.loc, "unexpected keyword '" + k + "' in module body");
        }
        if (t.kind == TokKind::Identifier) {
            if (isTimeDirective()) return skipToSemicolon();
            if (t.text[0] == '$') {
                static const char* const kElabTasks[] = {"$error", "$fatal", "$warning", "$info"};
                bool known = false;
                for (const char* n : kElabTasks) known |= t.text == n;
                if (!known) unsupported(t.loc, "system task '" + t.text + "' at module level");
                ElabTask et;
                et.loc = t.loc;
                et.name = t.text;
                advance();
                if (acceptSym("(")) {
                    int depth = 1;
                    while (depth > 0 && cur().kind != TokKind::End) {
                        if (cur().kind == TokKind::String && et.message.empty()) et.message = cur().text;
                        if (isSym("(")) ++depth;
                        if (isSym(")")) --depth;
                        advance();
                    }
                }
                expectSym(";");
                it.elabTasks.push_back(std::move(et));
                return;
            }
            if (isGatePrimitive()) return parseGatePrimitive(it);
            if (atTypedefName()) return parseDeclItem(it);
            if (topLevel) fail(t.loc, "unexpected '" + t.text + "' at top level");
            return parseInstance(it);
        }
        if (isSym(";")) {
            advance();
            return;
        }
        fail(t.loc, "unexpected '" + describe() + "' in module body");
    }

    void parseGenvar(Items& it) {
        advance();
        for (;;) {
            it.genvars.push_back(expectIdent("genvar name"));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    void parseDeclItem(Items& it) {
        Direction dir = Direction::None;
        if (isKw("input"))
            dir = Direction::Input;
        else if (isKw("output"))
            dir = Direction::Output;
        else if (isKw("inout"))
            dir = Direction::Inout;
        if (dir != Direction::None) advance();
        DataType type;
        if (atTypeStart() || isKw("signed") || isKw("unsigned") || isSym("[")) type = parseDataType(it);
        for (;;) {
            Decl d;
            d.loc = cur().loc;
            d.name = expectIdent("signal name");
            d.dir = dir;
            applyType(d, type);
            d.udims = parseUnpackedDims();
            if (acceptSym("=")) {
                if (dir != Direction::None && dir != Direction::Output)
                    fail(d.loc, "initialiser on an input port");
                d.init = parseExpr();
            }
            it.decls.push_back(std::move(d));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    // ------------------------------------------------------------------ gate primitives
    /// `and g1 (y, a, b), g2 (z, c, d);`: built-in gates are desugared into continuous assignments.
    bool isGatePrimitive() const {
        static const char* const kGates[] = {"and", "nand", "or", "nor", "xor", "xnor", "not", "buf"};
        const std::string& n = cur().text;
        bool known = false;
        for (const char* g : kGates) known |= n == g;
        if (!known) return false;
        return aheadSym(1, "(") || (ahead(1).kind == TokKind::Identifier && aheadSym(2, "("));
    }

    void parseGatePrimitive(Items& it) {
        const std::string g = cur().text;
        advance();
        if (isSym("#")) unsupported(cur().loc, "delays on gate primitives");
        for (;;) {
            if (cur().kind == TokKind::Identifier) advance();  // optional instance name
            const SourceLoc loc = cur().loc;
            expectSym("(");
            std::vector<ExprPtr> terms;
            for (;;) {
                terms.push_back(parseExpr());
                if (!acceptSym(",")) break;
            }
            expectSym(")");
            const bool unary = g == "not" || g == "buf";
            if (terms.size() < (unary ? 2u : 3u))
                fail(loc,
                     "gate '" + g + "' needs " +
                         (unary ? "at least one output and one input" : "an output and at least two inputs"));
            auto make = [&](size_t from) -> ExprPtr {
                if (unary) return clone(*terms.back());
                BinaryOp op = (g == "and" || g == "nand") ? BinaryOp::BitAnd
                              : (g == "or" || g == "nor") ? BinaryOp::BitOr
                                                          : BinaryOp::BitXor;
                ExprPtr acc = clone(*terms[from]);
                for (size_t i = from + 1; i < terms.size(); ++i)
                    acc = mkBin(op, std::move(acc), clone(*terms[i]), loc);
                if (g == "nand" || g == "nor" || g == "xnor") {
                    auto n = mkExpr(ExprKind::Unary, loc);
                    n->uop = UnaryOp::BitNot;
                    n->ops.push_back(std::move(acc));
                    return n;
                }
                return acc;
            };
            const size_t nOut = unary ? terms.size() - 1 : 1;
            for (size_t o = 0; o < nOut; ++o) {
                ExprPtr rhs = make(unary ? 0 : 1);
                if (g == "not") {
                    auto n = mkExpr(ExprKind::Unary, loc);
                    n->uop = UnaryOp::BitNot;
                    n->ops.push_back(std::move(rhs));
                    rhs = std::move(n);
                }
                ContAssign a;
                a.loc = loc;
                a.lhs = clone(*terms[o]);
                a.rhs = std::move(rhs);
                it.assigns.push_back(std::move(a));
            }
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    void parseAssign(Items& it) {
        advance();
        if (isSym("#")) unsupported(cur().loc, "delays on continuous assignments");
        for (;;) {
            ContAssign a;
            a.loc = cur().loc;
            a.lhs = parsePrimary();
            expectSym("=");
            a.rhs = parseExpr();
            it.assigns.push_back(std::move(a));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    void parseAlways(Items& it) {
        AlwaysBlock ab;
        ab.loc = cur().loc;
        const std::string kw = cur().text;
        advance();
        if (kw == "always_comb" || kw == "always_latch") {
            ab.kind = kw == "always_comb" ? AlwaysKind::Comb : AlwaysKind::Latch;
            ab.star = true;
            if (isSym("@")) fail(cur().loc, "'" + kw + "' does not take an event control");
        } else {
            if (kw == "always_ff") ab.kind = AlwaysKind::FF;
            if (!isSym("@"))
                unsupported(cur().loc, "'always' without an event control (e.g. clock generation)");
            advance();
            if (acceptSym("*")) {
                ab.star = true;
            } else {
                expectSym("(");
                if (acceptSym("*"))
                    ab.star = true;
                else {
                    for (;;) {
                        bool edge = false, pos = true;
                        SourceLoc eloc = cur().loc;
                        if (acceptKw("posedge")) {
                            edge = true;
                        } else if (acceptKw("negedge")) {
                            edge = true;
                            pos = false;
                        }
                        ExprPtr e = parsePostfix();
                        if (e->kind != ExprKind::Ident && e->kind != ExprKind::Index &&
                            e->kind != ExprKind::RangeSel && e->kind != ExprKind::Member)
                            fail(e->loc, "unsupported expression in sensitivity list");
                        if (isKw("iff")) unsupported(cur().loc, "'iff' in a sensitivity list");
                        if (edge) {
                            if (e->kind == ExprKind::RangeSel)
                                fail(e->loc, "an edge event must name a single bit");
                            ab.hasEdge = true;
                            EdgeEvent ev;
                            ev.positive = pos;
                            ev.loc = eloc;
                            ev.signal = std::move(e);
                            ab.edges.push_back(std::move(ev));
                        } else {
                            ab.level.push_back(baseName(*e));
                        }
                        if (acceptKw("or") || acceptSym(",")) continue;
                        break;
                    }
                }
                expectSym(")");
            }
            if (ab.hasEdge && !ab.level.empty())
                fail(ab.loc, "a sensitivity list cannot mix edge events and level-sensitive signals");
        }
        ab.body = parseStmt();
        it.always.push_back(std::move(ab));
    }

    void parseInstance(Items& it) {
        Instance inst;
        inst.loc = cur().loc;
        inst.moduleName = cur().text;
        advance();
        if (acceptSym("#")) {
            expectSym("(");
            if (!isSym(")")) {
                for (;;) {
                    PortConn pc;
                    pc.loc = cur().loc;
                    if (acceptSym(".")) {
                        pc.name = expectIdent("parameter name");
                        expectSym("(");
                        pc.expr = parseExpr();
                        expectSym(")");
                    } else
                        pc.expr = parseExpr();
                    inst.params.push_back(std::move(pc));
                    if (!acceptSym(",")) break;
                }
            }
            expectSym(")");
        }
        for (;;) {
            Instance one;
            one.loc = inst.loc;
            one.moduleName = inst.moduleName;
            for (auto& p : inst.params) {
                PortConn c;
                c.name = p.name;
                c.loc = p.loc;
                c.expr = clone(*p.expr);
                one.params.push_back(std::move(c));
            }
            one.loc = cur().loc;
            one.instName = expectIdent("instance name");
            if (isSym("[")) unsupported(cur().loc, "arrays of instances");
            expectSym("(");
            if (!isSym(")")) {
                for (;;) {
                    PortConn pc;
                    pc.loc = cur().loc;
                    if (acceptSym(".")) {
                        if (acceptSym("*")) {
                            one.wildcard = true;
                        } else {
                            pc.name = expectIdent("port name");
                            if (acceptSym("(")) {
                                if (!isSym(")")) pc.expr = parseExpr();
                                expectSym(")");
                            } else {  // `.name` shorthand: connect to the signal of the same name
                                auto id = mkExpr(ExprKind::Ident, pc.loc);
                                id->name = pc.name;
                                pc.expr = std::move(id);
                            }
                            one.conns.push_back(std::move(pc));
                        }
                    } else {
                        pc.expr = parseExpr();
                        one.conns.push_back(std::move(pc));
                    }
                    if (!acceptSym(",")) break;
                }
            }
            expectSym(")");
            it.instances.push_back(std::move(one));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    // ------------------------------------------------------------------ generate constructs
    std::shared_ptr<Items> parseGenBody(std::string* label) {
        auto body = std::make_shared<Items>();
        if (isKw("begin")) {
            advance();
            if (acceptSym(":")) {
                std::string l = expectIdent("block label");
                if (label) *label = l;
            }
            while (!isKw("end")) {
                if (cur().kind == TokKind::End) fail(cur().loc, "missing 'end'");
                parseItem(*body, false);
            }
            advance();
            optionalLabel();
        } else {
            parseItem(*body, false);
        }
        return body;
    }

    void parseGenerateConstruct(Items& it) {
        GenConstruct g;
        g.loc = cur().loc;
        if (isKw("begin")) {
            g.kind = GenConstruct::Kind::Block;
            g.body = parseGenBody(&g.label);
        } else if (isKw("for")) {
            g.kind = GenConstruct::Kind::For;
            advance();
            expectSym("(");
            if (acceptKw("genvar")) {
            } else if (isKw("int") || isKw("integer")) {
                advance();
            }
            g.var = expectIdent("genvar name");
            expectSym("=");
            g.init = parseExpr();
            expectSym(";");
            g.cond = parseExpr();
            expectSym(";");
            g.stepRhs = parseGenStep(g.var);
            expectSym(")");
            g.body = parseGenBody(&g.label);
        } else if (isKw("if")) {
            g.kind = GenConstruct::Kind::If;
            advance();
            expectSym("(");
            g.cond = parseExpr();
            expectSym(")");
            g.body = parseGenBody(&g.label);
            if (acceptKw("else")) {
                std::string l2;
                g.elseBody = parseGenBody(&l2);
            }
        } else {  // case
            g.kind = GenConstruct::Kind::Case;
            advance();
            expectSym("(");
            g.cond = parseExpr();
            expectSym(")");
            while (!isKw("endcase")) {
                if (cur().kind == TokKind::End) fail(cur().loc, "missing 'endcase'");
                GenConstruct::CaseArm arm;
                if (acceptKw("default")) {
                    arm.isDefault = true;
                    acceptSym(":");
                } else {
                    for (;;) {
                        arm.labels.push_back(parseExpr());
                        if (!acceptSym(",")) break;
                    }
                    expectSym(":");
                }
                arm.body = parseGenBody(nullptr);
                g.arms.push_back(std::move(arm));
            }
            advance();
        }
        it.gens.push_back(std::move(g));
    }

    /// `i = i + 1`, `i++`, `++i`, `i += k`: returns the new value expression of `var`.
    ExprPtr parseGenStep(const std::string& var) {
        SourceLoc loc = cur().loc;
        auto id = [&] {
            auto e = mkExpr(ExprKind::Ident, loc);
            e->name = var;
            return e;
        };
        if (acceptSym("++")) {
            expectIdent("genvar name");
            return mkBin(BinaryOp::Add, id(), mkNum(1, loc), loc);
        }
        if (acceptSym("--")) {
            expectIdent("genvar name");
            return mkBin(BinaryOp::Sub, id(), mkNum(1, loc), loc);
        }
        std::string n = expectIdent("genvar name");
        if (n != var) fail(loc, "the loop step must update the loop variable '" + var + "'");
        if (acceptSym("++")) return mkBin(BinaryOp::Add, id(), mkNum(1, loc), loc);
        if (acceptSym("--")) return mkBin(BinaryOp::Sub, id(), mkNum(1, loc), loc);
        BinaryOp op;
        if (opAssign(op)) return mkBin(op, id(), parseExpr(), loc);
        expectSym("=");
        return parseExpr();
    }

    bool opAssign(BinaryOp& op) {
        static const std::pair<const char*, BinaryOp> tab[] = {
            {"+=", BinaryOp::Add},   {"-=", BinaryOp::Sub},    {"*=", BinaryOp::Mul},
            {"/=", BinaryOp::Div},   {"%=", BinaryOp::Mod},    {"&=", BinaryOp::BitAnd},
            {"|=", BinaryOp::BitOr}, {"^=", BinaryOp::BitXor}, {"<<=", BinaryOp::Shl},
            {">>=", BinaryOp::Shr},  {"<<<=", BinaryOp::Ashl}, {">>>=", BinaryOp::Ashr}};
        if (cur().kind != TokKind::Symbol) return false;
        for (const auto& [s, o] : tab)
            if (cur().text == s) {
                op = o;
                advance();
                return true;
            }
        return false;
    }

    // ------------------------------------------------------------------ functions and tasks
    void parseFunction(Items& it) {
        Function f;
        f.loc = cur().loc;
        f.isTask = isKw("task");
        advance();
        if (!acceptKw("automatic")) acceptKw("static");
        if (!f.isTask) {
            if (acceptKw("void")) {
                f.hasRet = false;
            } else {
                // return type: optional; `function name(`, `function type name(`, `function [3:0] name;`
                const bool namedOnly = cur().kind == TokKind::Identifier && !atTypedefNameForFunction();
                f.hasRet = true;  // an implicit return type is one bit wide
                if (!namedOnly) f.ret = parseDataType(it);
            }
        }
        f.name = expectIdent(f.isTask ? "task name" : "function name");
        if (acceptSym("(")) {
            if (!isSym(")")) parseFuncArgs(it, f);
            expectSym(")");
        }
        expectSym(";");
        auto body = std::make_unique<Stmt>();
        body->kind = StmtKind::Block;
        body->loc = cur().loc;
        const char* endKw = f.isTask ? "endtask" : "endfunction";
        while (!isKw(endKw)) {
            if (cur().kind == TokKind::End) fail(cur().loc, std::string("missing '") + endKw + "'");
            if (isKw("input") || isKw("output") || isKw("inout")) {  // old-style argument declarations
                parseOldStyleArgs(it, f);
                continue;
            }
            body->body.push_back(parseStmt());
        }
        advance();
        optionalLabel();
        f.body = std::move(body);
        it.functions.push_back(std::move(f));
    }

    /// `function name (...)` vs `function type name (...)`: an identifier followed by another identifier is a
    /// type.
    bool atTypedefNameForFunction() const {
        if (cur().kind != TokKind::Identifier) return false;
        if (aheadSym(1, "::")) return true;
        return ahead(1).kind == TokKind::Identifier;
    }

    void parseFuncArgs(Items& it, Function& f) {
        Direction dir = Direction::Input;
        DataType type;
        for (;;) {
            if (isKw("input") || isKw("output") || isKw("inout") || isKw("ref")) {
                if (isKw("ref")) unsupported(cur().loc, "'ref' arguments");
                dir = isKw("input")    ? Direction::Input
                      : isKw("output") ? Direction::Output
                                       : Direction::Inout;
                advance();
                type = DataType{};
            }
            // a type starts here; a bare `name` after a comma inherits the previous direction and type
            if (atTypeStart() || isKw("signed") || isKw("unsigned") || isSym("[")) type = parseDataType(it);
            FuncArg a;
            a.loc = cur().loc;
            a.name = expectIdent("argument name");
            a.dir = dir;
            a.type = cloneType(type);
            if (isSym("[")) unsupported(cur().loc, "array arguments");
            if (acceptSym("=")) a.def = parseExpr();
            f.args.push_back(std::move(a));
            if (!acceptSym(",")) break;
        }
    }

    void parseOldStyleArgs(Items& it, Function& f) {
        Direction dir = isKw("input")    ? Direction::Input
                        : isKw("output") ? Direction::Output
                                         : Direction::Inout;
        advance();
        DataType type;
        if (atTypeStart() || isKw("signed") || isKw("unsigned") || isSym("[")) type = parseDataType(it);
        for (;;) {
            FuncArg a;
            a.loc = cur().loc;
            a.name = expectIdent("argument name");
            a.dir = dir;
            a.type = cloneType(type);
            f.args.push_back(std::move(a));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    // ------------------------------------------------------------------ statements
    bool atLocalDecl() const {
        if (isBaseTypeKw() || isKw("var") || isKw("automatic") || isKw("static") || isKw("const") ||
            isKw("enum") || isKw("struct"))
            return true;
        return cur().kind == TokKind::Identifier && cur().text[0] != '$' && atTypedefName();
    }

    StmtPtr parseLocalDecl() {
        auto s = std::make_unique<Stmt>();
        s->kind = StmtKind::DeclStmt;
        s->loc = cur().loc;
        acceptKw("const");
        if (!acceptKw("automatic")) acceptKw("static");
        Items scope;  // inline enum/struct types in local declarations are not supported
        DataType type = parseDataType(scope);
        if (!scope.typedefs.empty())
            unsupported(s->loc, "enum/struct type definitions inside a procedural block");
        for (;;) {
            Decl d;
            d.loc = cur().loc;
            d.name = expectIdent("variable name");
            applyType(d, type);
            if (d.net == NetKind::None) d.net = NetKind::Logic;
            d.udims = parseUnpackedDims();
            if (acceptSym("=")) d.init = parseExpr();
            s->decls.push_back(std::move(d));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
        return s;
    }

    /// Statement-level `lhs op= rhs`, `lhs++`, `lhs = rhs` without the trailing ';' (also used by for-loops).
    StmtPtr parseSimpleAssign() {
        SourceLoc loc = cur().loc;
        if (isSym("++") || isSym("--")) {
            const bool inc = isSym("++");
            advance();
            ExprPtr lhs = parsePrimary();
            ExprPtr one = mkNum(1, loc);
            return mkAssign(StmtKind::Blocking, clone(*lhs),
                            mkBin(inc ? BinaryOp::Add : BinaryOp::Sub, clone(*lhs), std::move(one), loc),
                            loc);
        }
        ExprPtr lhs = parsePrimary();
        BinaryOp op;
        if (isSym("++") || isSym("--")) {
            const bool inc = isSym("++");
            advance();
            return mkAssign(StmtKind::Blocking, clone(*lhs),
                            mkBin(inc ? BinaryOp::Add : BinaryOp::Sub, clone(*lhs), mkNum(1, loc), loc), loc);
        }
        if (opAssign(op)) {
            ExprPtr rhs = parseExpr();
            return mkAssign(StmtKind::Blocking, clone(*lhs), mkBin(op, std::move(lhs), std::move(rhs), loc),
                            loc);
        }
        StmtKind kind;
        if (acceptSym("="))
            kind = StmtKind::Blocking;
        else if (acceptSym("<="))
            kind = StmtKind::NonBlocking;
        else
            fail(cur().loc, "expected '=' or '<=' in assignment but found '" + describe() + "'");
        if (isSym("#")) unsupported(cur().loc, "intra-assignment delays");
        ExprPtr rhs = parseExpr();
        return mkAssign(kind, std::move(lhs), std::move(rhs), loc);
    }

    StmtPtr parseStmt() {
        auto s = std::make_unique<Stmt>();
        s->loc = cur().loc;
        if (acceptSym(";")) {
            s->kind = StmtKind::Empty;
            return s;
        }
        if (isKw("begin")) {
            advance();
            s->kind = StmtKind::Block;
            if (acceptSym(":")) s->label = expectIdent("block label");
            while (!isKw("end")) {
                if (cur().kind == TokKind::End) fail(cur().loc, "missing 'end'");
                s->body.push_back(parseStmt());
            }
            advance();
            optionalLabel();
            return s;
        }
        if (isKw("unique") || isKw("unique0") || isKw("priority")) {
            advance();  // qualifiers do not change the synthesised logic
            if (!isKw("if") && !isKw("case") && !isKw("casez") && !isKw("casex"))
                fail(cur().loc, "expected 'if' or 'case' after the unique/priority qualifier");
        }
        if (isKw("if")) {
            advance();
            s->kind = StmtKind::If;
            expectSym("(");
            s->cond = parseExpr();
            expectSym(")");
            s->thenStmt = parseStmt();
            if (acceptKw("else")) s->elseStmt = parseStmt();
            return s;
        }
        if (isKw("case") || isKw("casez") || isKw("casex")) {
            s->isCasez = isKw("casez");
            s->isCasex = isKw("casex");
            advance();
            s->kind = StmtKind::Case;
            expectSym("(");
            s->cond = parseExpr();
            expectSym(")");
            if (acceptKw("inside")) s->isInside = true;
            while (!isKw("endcase")) {
                if (cur().kind == TokKind::End) fail(cur().loc, "missing 'endcase'");
                CaseItem item;
                item.loc = cur().loc;
                if (acceptKw("default")) {
                    item.isDefault = true;
                    acceptSym(":");
                } else {
                    for (;;) {
                        item.labels.push_back(s->isInside ? parseInsideItem() : parseExpr());
                        if (!acceptSym(",")) break;
                    }
                    expectSym(":");
                }
                item.body = parseStmt();
                s->items.push_back(std::move(item));
            }
            advance();
            return s;
        }
        if (isKw("for")) {
            advance();
            s->kind = StmtKind::For;
            expectSym("(");
            if (!isSym(";")) {
                if (atLocalDecl()) {
                    s->init = parseLocalDeclNoSemi();
                } else {
                    s->init = parseSimpleAssign();
                    if (isSym(",")) unsupported(cur().loc, "several initialisers in a for loop");
                }
            }
            expectSym(";");
            s->cond = isSym(";") ? mkNum(1, s->loc) : parseExpr();
            expectSym(";");
            if (!isSym(")")) {
                s->step = parseSimpleAssign();
                if (isSym(",")) unsupported(cur().loc, "several step expressions in a for loop");
            }
            expectSym(")");
            s->thenStmt = parseStmt();
            return s;
        }
        if (isKw("while")) {
            advance();
            s->kind = StmtKind::While;
            expectSym("(");
            s->cond = parseExpr();
            expectSym(")");
            s->thenStmt = parseStmt();
            return s;
        }
        if (isKw("repeat")) {
            advance();
            s->kind = StmtKind::Repeat;
            expectSym("(");
            s->cond = parseExpr();
            expectSym(")");
            s->thenStmt = parseStmt();
            return s;
        }
        if (isKw("foreach")) {
            advance();
            s->kind = StmtKind::Foreach;
            expectSym("(");
            s->name = expectIdent("array name");
            expectSym("[");
            for (;;) {
                s->vars.push_back(expectIdent("loop variable"));
                if (!acceptSym(",")) break;
            }
            expectSym("]");
            expectSym(")");
            s->thenStmt = parseStmt();
            return s;
        }
        if (isKw("return")) {
            advance();
            s->kind = StmtKind::Return;
            if (!isSym(";")) s->rhs = parseExpr();
            expectSym(";");
            return s;
        }
        if (isKw("break") || isKw("continue")) {
            s->kind = isKw("break") ? StmtKind::Break : StmtKind::Continue;
            advance();
            expectSym(";");
            return s;
        }
        if (isKw("do") || isKw("forever")) unsupported(cur().loc, "'" + cur().text + "' loops");
        if (isKw("assert") || isKw("assume") || isKw("cover")) {
            diag_.warning(cur().loc, "'" + cur().text + "' (assertion) is ignored for synthesis");
            skipToSemicolon();
            s->kind = StmtKind::Empty;
            return s;
        }
        if (isKw("wait") || isKw("fork") || isKw("disable")) unsupported(cur().loc, "'" + cur().text + "'");
        if (isSym("#")) unsupported(cur().loc, "delay controls");
        if (isSym("@")) unsupported(cur().loc, "event controls inside statements");
        if (isKw("initial") || isKw("always"))
            fail(cur().loc, "unexpected '" + cur().text + "' inside a statement");
        if (cur().kind == TokKind::Identifier && cur().text[0] == '$') {  // system task: no hardware meaning
            static const char* ignored[] = {"$display",  "$write",    "$error",    "$warning",
                                            "$info",     "$fatal",    "$finish",   "$stop",
                                            "$monitor",  "$strobe",   "$dumpfile", "$dumpvars",
                                            "$displayb", "$displayh", "$writeb",   "$writeh"};
            for (const char* n : ignored)
                if (cur().text == n) {
                    diag_.warning(cur().loc, "system task '" + cur().text + "' is ignored for synthesis");
                    skipToSemicolon();
                    s->kind = StmtKind::Empty;
                    return s;
                }
            unsupported(cur().loc, "system task '" + cur().text + "'");
        }
        if (atLocalDecl()) return parseLocalDecl();
        // task call `name(args);` / `name;`
        if (cur().kind == TokKind::Identifier &&
            (aheadSym(1, "(") || aheadSym(1, ";") || (aheadSym(1, "::") && aheadSym(3, "(")))) {
            s->kind = StmtKind::Call;
            s->name = cur().text;
            advance();
            if (acceptSym("::")) s->name += "::" + expectIdent("task name");
            if (acceptSym("(")) {
                if (!isSym(")")) {
                    for (;;) {
                        s->args.push_back(parseExpr());
                        if (!acceptSym(",")) break;
                    }
                }
                expectSym(")");
            }
            expectSym(";");
            return s;
        }
        StmtPtr a = parseSimpleAssign();
        expectSym(";");
        return a;
    }

    StmtPtr parseLocalDeclNoSemi() {
        auto s = std::make_unique<Stmt>();
        s->kind = StmtKind::DeclStmt;
        s->loc = cur().loc;
        Items scope;
        DataType type = parseDataType(scope);
        for (;;) {
            Decl d;
            d.loc = cur().loc;
            d.name = expectIdent("variable name");
            applyType(d, type);
            if (d.net == NetKind::None) d.net = NetKind::Logic;
            if (acceptSym("=")) d.init = parseExpr();
            s->decls.push_back(std::move(d));
            if (!acceptSym(",")) break;
        }
        return s;
    }

    /// One item of an `inside` set / `case inside` label: expression or `[lo:hi]`.
    ExprPtr parseInsideItem() {
        if (isSym("[")) {
            auto e = mkExpr(ExprKind::InsideRange, cur().loc);
            advance();
            e->ops.push_back(parseExpr());
            expectSym(":");
            e->ops.push_back(parseExpr());
            expectSym("]");
            return e;
        }
        return parseExpr();
    }

    // ------------------------------------------------------------------ expressions
    ExprPtr parseExpr() {
        ExprPtr c = parseBinary(1);
        if (isSym("?")) {
            SourceLoc loc = cur().loc;
            advance();
            auto e = mkExpr(ExprKind::Ternary, loc);
            ExprPtr a = parseExpr();
            expectSym(":");
            ExprPtr b = parseExpr();
            e->ops.push_back(std::move(c));
            e->ops.push_back(std::move(a));
            e->ops.push_back(std::move(b));
            return e;
        }
        return c;
    }

    bool binaryInfo(BinInfo& out) const {
        if (cur().kind != TokKind::Symbol) return false;
        static const std::pair<const char*, BinInfo> table[] = {
            {"||", {BinaryOp::LogicOr, 1}},  {"&&", {BinaryOp::LogicAnd, 2}}, {"|", {BinaryOp::BitOr, 3}},
            {"^", {BinaryOp::BitXor, 4}},    {"~^", {BinaryOp::BitXnor, 4}},  {"^~", {BinaryOp::BitXnor, 4}},
            {"&", {BinaryOp::BitAnd, 5}},    {"==", {BinaryOp::Eq, 6}},       {"!=", {BinaryOp::Neq, 6}},
            {"===", {BinaryOp::CaseEq, 6}},  {"!==", {BinaryOp::CaseNeq, 6}}, {"==?", {BinaryOp::WildEq, 6}},
            {"!=?", {BinaryOp::WildNeq, 6}}, {"<", {BinaryOp::Lt, 7}},        {"<=", {BinaryOp::Le, 7}},
            {">", {BinaryOp::Gt, 7}},        {">=", {BinaryOp::Ge, 7}},       {"<<", {BinaryOp::Shl, 8}},
            {">>", {BinaryOp::Shr, 8}},      {"<<<", {BinaryOp::Ashl, 8}},    {">>>", {BinaryOp::Ashr, 8}},
            {"+", {BinaryOp::Add, 9}},       {"-", {BinaryOp::Sub, 9}},       {"*", {BinaryOp::Mul, 10}},
            {"/", {BinaryOp::Div, 10}},      {"%", {BinaryOp::Mod, 10}},      {"**", {BinaryOp::Pow, 11}}};
        for (const auto& [s, info] : table)
            if (cur().text == s) {
                out = info;
                return true;
            }
        return false;
    }

    ExprPtr parseBinary(int minPrec) {
        ExprPtr lhs = parseUnary();
        for (;;) {
            if (isKw("inside") && 7 >= minPrec) {  // relational precedence
                SourceLoc loc = cur().loc;
                advance();
                auto e = mkExpr(ExprKind::Inside, loc);
                e->ops.push_back(std::move(lhs));
                expectSym("{");
                for (;;) {
                    e->ops.push_back(parseInsideItem());
                    if (!acceptSym(",")) break;
                }
                expectSym("}");
                lhs = std::move(e);
                continue;
            }
            BinInfo info{};
            if (!(binaryInfo(info) && info.prec >= minPrec)) break;
            SourceLoc loc = cur().loc;
            advance();
            // `**` is right-associative; everything else left-associative
            ExprPtr rhs = parseBinary(info.op == BinaryOp::Pow ? info.prec : info.prec + 1);
            lhs = mkBin(info.op, std::move(lhs), std::move(rhs), loc);
        }
        return lhs;
    }

    ExprPtr parseUnary() {
        if (cur().kind == TokKind::Symbol) {
            static const std::pair<const char*, UnaryOp> table[] = {
                {"+", UnaryOp::Plus},     {"-", UnaryOp::Minus},   {"!", UnaryOp::LogicNot},
                {"~", UnaryOp::BitNot},   {"&", UnaryOp::RedAnd},  {"~&", UnaryOp::RedNand},
                {"|", UnaryOp::RedOr},    {"~|", UnaryOp::RedNor}, {"^", UnaryOp::RedXor},
                {"~^", UnaryOp::RedXnor}, {"^~", UnaryOp::RedXnor}};
            for (const auto& [s, op] : table)
                if (cur().text == s) {
                    auto e = mkExpr(ExprKind::Unary, cur().loc);
                    e->uop = op;
                    advance();
                    e->ops.push_back(parseUnary());
                    return e;
                }
        }
        return parsePrimary();
    }

    ExprPtr parsePrimary() { return parsePostfix(); }

    /// Applies `[..]`, `.member` selects to `base`.
    ExprPtr parseSelects(ExprPtr base) {
        for (;;) {
            if (isSym("[")) {
                SourceLoc loc = cur().loc;
                advance();
                ExprPtr first = parseExpr();
                ExprPtr node;
                if (acceptSym(":")) {
                    node = mkExpr(ExprKind::RangeSel, loc);
                    node->ops.push_back(std::move(base));
                    node->ops.push_back(std::move(first));
                    node->ops.push_back(parseExpr());
                } else if (isSym("+:") || isSym("-:")) {
                    node = mkExpr(ExprKind::PlusSel, loc);
                    node->down = isSym("-:");
                    advance();
                    node->ops.push_back(std::move(base));
                    node->ops.push_back(std::move(first));
                    node->ops.push_back(parseExpr());
                } else {
                    node = mkExpr(ExprKind::Index, loc);
                    node->ops.push_back(std::move(base));
                    node->ops.push_back(std::move(first));
                }
                expectSym("]");
                base = std::move(node);
            } else if (isSym(".") && ahead().kind == TokKind::Identifier) {
                SourceLoc loc = cur().loc;
                advance();
                auto node = mkExpr(ExprKind::Member, loc);
                node->name = expectIdent("member name");
                node->ops.push_back(std::move(base));
                base = std::move(node);
            } else {
                return base;
            }
        }
    }

    std::vector<ExprPtr> parseCallArgs() {
        std::vector<ExprPtr> args;
        expectSym("(");
        if (!isSym(")")) {
            for (;;) {
                if (isSym(".")) unsupported(cur().loc, "named function arguments");
                args.push_back(parseExpr());
                if (!acceptSym(",")) break;
            }
        }
        expectSym(")");
        return args;
    }

    ExprPtr parseCastTail(ExprPtr e) {
        // `size'(expr)` / `(expr)'(expr)` casts: the operand just parsed is the size
        while (isSym("'") && aheadSym(1, "(")) {
            SourceLoc loc = cur().loc;
            advance();
            advance();
            auto c = mkExpr(ExprKind::TypeCast, loc);
            c->ops.push_back(std::move(e));
            c->ops.push_back(parseExpr());
            expectSym(")");
            e = std::move(c);
        }
        return e;
    }

    ExprPtr parsePostfix() {
        const Token& t = cur();
        if (t.kind == TokKind::Number) {
            auto e = mkExpr(ExprKind::Number, t.loc);
            e->value = t.value;
            e->width = t.width;
            e->isSigned = t.isSigned;
            e->fill = t.fill;
            e->xzMask = t.xzMask;
            if (t.hasXz && !t.fill && !t.xzMask)
                fail(t.loc,
                     "X/Z/? values in literals are not supported (CoreFlow synthesises 2-state logic)");
            advance();
            return parseCastTail(std::move(e));
        }
        if (t.kind == TokKind::String) {  // "abc" is an 8-bit-per-character vector (at most 8 characters)
            uint64_t v = 0;
            int w = t.text.empty() ? 8 : static_cast<int>(t.text.size()) * 8;
            if (t.text.size() >
                8) {  // long strings (parameters such as "FIBONACCI"): only equality is meaningful
                v = 1469598103934665603ull;  // 64-bit FNV-1a hash
                for (unsigned char ch : t.text) v = (v ^ ch) * 1099511628211ull;
                w = 64;
                diag_.warning(t.loc,
                              "string literal longer than 8 characters is represented by a 64-bit hash: only "
                              "equality comparisons with other strings are meaningful");
            } else {
                for (unsigned char ch : t.text) v = (v << 8) | ch;
            }
            ExprPtr e = mkNum(v, t.loc, w);
            advance();
            return e;
        }
        if (t.kind == TokKind::Keyword &&
            (t.text == "signed" || t.text == "unsigned" || t.text == "int" || t.text == "integer" ||
             t.text == "byte" || t.text == "shortint" || t.text == "longint" || t.text == "logic" ||
             t.text == "bit" || t.text == "reg") &&
            aheadSym(1, "'")) {  // signed'(x), int'(x) ...
            auto c = mkExpr(ExprKind::TypeCast, t.loc);
            c->name = t.text;
            advance();
            advance();
            expectSym("(");
            c->ops.push_back(parseExpr());
            expectSym(")");
            return parseSelects(std::move(c));
        }
        if (t.kind == TokKind::Identifier) {
            SourceLoc loc = t.loc;
            std::string name = t.text;
            advance();
            if (isSym("::") && ahead().kind == TokKind::Identifier) {
                advance();
                name += "::" + cur().text;
                advance();
            }
            if (isSym("(")) {  // function / system function call
                auto c = mkExpr(ExprKind::Call, loc);
                c->name = name;
                c->ops = parseCallArgs();
                return parseSelects(std::move(c));
            }
            if (isSym("'") && aheadSym(1, "(")) {  // T'(x)
                advance();
                advance();
                auto c = mkExpr(ExprKind::TypeCast, loc);
                c->name = name;
                c->ops.push_back(parseExpr());
                expectSym(")");
                return parseSelects(std::move(c));
            }
            auto e = mkExpr(ExprKind::Ident, loc);
            e->name = name;
            return parseSelects(std::move(e));
        }
        if (acceptSym("(")) {
            ExprPtr e = parseExpr();
            expectSym(")");
            return parseCastTail(std::move(e));
        }
        if (isSym("'{")) {
            SourceLoc loc = t.loc;
            advance();
            auto p = mkExpr(ExprKind::Pattern, loc);
            if (!isSym("}")) {
                for (;;) {
                    std::string key;
                    if (isKw("default") && aheadSym(1, ":")) {
                        key = "default";
                        advance();
                        advance();
                    } else if (cur().kind == TokKind::Identifier && aheadSym(1, ":")) {
                        key = cur().text;
                        advance();
                        advance();
                    }
                    p->keys.push_back(key);
                    p->ops.push_back(parseExpr());
                    if (!acceptSym(",")) break;
                }
            }
            expectSym("}");
            return p;
        }
        if (isSym("{")) {
            SourceLoc loc = t.loc;
            advance();
            if (isSym("<<") || isSym(">>")) unsupported(cur().loc, "streaming operators");
            ExprPtr first = parseExpr();
            if (isSym("{")) {  // replication {n{...}}
                advance();
                auto inner = mkExpr(ExprKind::Concat, loc);
                for (;;) {
                    inner->ops.push_back(parseExpr());
                    if (!acceptSym(",")) break;
                }
                expectSym("}");
                expectSym("}");
                auto rep = mkExpr(ExprKind::Replicate, loc);
                rep->ops.push_back(std::move(first));
                rep->ops.push_back(std::move(inner));
                return parseSelects(std::move(rep));
            }
            auto cat = mkExpr(ExprKind::Concat, loc);
            cat->ops.push_back(std::move(first));
            while (acceptSym(",")) cat->ops.push_back(parseExpr());
            expectSym("}");
            return parseSelects(std::move(cat));
        }
        fail(t.loc, "expected an expression but found '" + describe() + "'");
    }

    std::vector<Token> t_;
    size_t pos_ = 0;
    Diagnostics& diag_;
    Design& design_;
    bool ignoreInitial_ = false;
};

}  // namespace

void parseSource(std::string_view source, const std::string& fileName, Diagnostics& diag, Design& design,
                 const ParseOptions& opts) {
    uint32_t fid = diag.addFile(fileName);
    MacroTable macros;
    {  // like Yosys and commercial synthesis tools: `ifndef SYNTHESIS / `ifdef SYNTHESIS select synthesizable
       // code
        Macro m;
        m.body = "1";
        macros["SYNTHESIS"] = std::move(m);
    }
    for (const std::string& d : opts.defines) {
        const auto eq = d.find('=');
        Macro m;
        m.body = eq == std::string::npos ? "1" : d.substr(eq + 1);
        macros[d.substr(0, eq)] = std::move(m);
    }
    std::string text = preprocess(source, fileName, diag, macros, opts.includeDirs);
    if (opts.xAsZero) design.xAsZero = true;
    if (opts.ignoreInitial) design.ignoreInitial = true;
    Parser p(lex(text, fid, diag), diag, design, opts.ignoreInitial);
    p.parseAll();
}

void parseFile(const std::string& path, Diagnostics& diag, Design& design, const ParseOptions& opts) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw CoreFlowError("cannot open Verilog file '" + path + "'");
    std::stringstream ss;
    ss << in.rdbuf();
    parseSource(ss.str(), path, diag, design, opts);
}

}  // namespace coreflow::frontend
