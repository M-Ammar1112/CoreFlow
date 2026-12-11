#include "coreflow/frontend/parser.hpp"

#include <fstream>
#include <sstream>

#include "coreflow/frontend/lexer.hpp"

namespace coreflow::frontend {
using namespace ast;

namespace {

struct BinInfo {
    BinaryOp op;
    int prec;
};

class Parser {
  public:
    Parser(std::vector<Token> toks, Diagnostics& diag, Design& design)
        : t_(std::move(toks)), diag_(diag), design_(design) {}

    void parseAll() {
        while (cur().kind != TokKind::End) {
            if (isKw("module"))
                design_.modules.push_back(parseModule());
            else
                fail(cur().loc, "expected 'module' at top level, found '" + cur().text + "'");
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
                                               : cur().text;
    }
    std::string expectIdent(const char* what) {
        if (cur().kind != TokKind::Identifier)
            fail(cur().loc, std::string("expected ") + what + " but found '" + describe() + "'");
        std::string s = cur().text;
        advance();
        return s;
    }

    // ------------------------------------------------------------------ module
    Module parseModule() {
        Module m;
        m.loc = cur().loc;
        expectKw("module");
        m.name = expectIdent("module name");
        if (acceptSym("#")) {
            expectSym("(");
            for (;;) {
                acceptKw("parameter");
                parseOptionalRange();  // width of parameter ignored
                ParamDecl p;
                p.loc = cur().loc;
                p.name = expectIdent("parameter name");
                expectSym("=");
                p.value = parseExpr();
                m.params.push_back(std::move(p));
                if (!acceptSym(",")) break;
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
            parseItem(m);
        }
        advance();
        return m;
    }

    struct Range {
        ExprPtr msb, lsb;
    };
    Range parseOptionalRange() {
        Range r;
        if (acceptSym("[")) {
            r.msb = parseExpr();
            expectSym(":");
            r.lsb = parseExpr();
            expectSym("]");
        }
        return r;
    }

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
        NetKind net = NetKind::None;
        bool isSigned = false;
        Range range;
        for (;;) {
            if (isKw("input") || isKw("output") || isKw("inout")) {
                dir = isKw("input")    ? Direction::Input
                      : isKw("output") ? Direction::Output
                                       : Direction::Inout;
                advance();
                net = NetKind::None;
                isSigned = false;
                range = Range{};
                if (acceptKw("wire"))
                    net = NetKind::Wire;
                else if (acceptKw("reg"))
                    net = NetKind::Reg;
                if (acceptKw("signed")) isSigned = true;
                range = parseOptionalRange();
            }
            Decl d;
            d.loc = cur().loc;
            d.name = expectIdent("port name");
            d.dir = dir;
            d.net = net;
            d.isSigned = isSigned;
            if (range.msb) {
                d.msb = clone(*range.msb);
                d.lsb = clone(*range.lsb);
            }
            m.portOrder.push_back(d.name);
            m.decls.push_back(std::move(d));
            if (!acceptSym(",")) break;
        }
    }

    void parseItem(Module& m) {
        const Token& t = cur();
        if (t.kind == TokKind::Keyword) {
            const std::string& k = t.text;
            if (k == "input" || k == "output" || k == "inout") return parseDeclItem(m);
            if (k == "wire" || k == "reg" || k == "tri") return parseDeclItem(m);
            if (k == "parameter" || k == "localparam") return parseParam(m);
            if (k == "assign") return parseAssign(m);
            if (k == "always" || k == "always_ff" || k == "always_comb" || k == "always_latch")
                return parseAlways(m);
            if (k == "initial") unsupported(t.loc, "'initial' blocks");
            if (k == "integer" || k == "real" || k == "time") unsupported(t.loc, "'" + k + "' declarations");
            if (k == "generate" || k == "genvar" || k == "for") unsupported(t.loc, "generate constructs");
            if (k == "function" || k == "task") unsupported(t.loc, "'" + k + "' definitions");
            if (k == "defparam") unsupported(t.loc, "'defparam'");
            if (k == "supply0" || k == "supply1") unsupported(t.loc, "supply nets");
            fail(t.loc, "unexpected keyword '" + k + "' in module body");
        }
        if (t.kind == TokKind::Identifier) return parseInstance(m);
        fail(t.loc, "unexpected '" + describe() + "' in module body");
    }

    void parseDeclItem(Module& m) {
        Direction dir = Direction::None;
        NetKind net = NetKind::None;
        if (isKw("input"))
            dir = Direction::Input;
        else if (isKw("output"))
            dir = Direction::Output;
        else if (isKw("inout"))
            dir = Direction::Inout;
        if (dir != Direction::None) advance();
        if (acceptKw("wire") || acceptKw("tri"))
            net = NetKind::Wire;
        else if (acceptKw("reg"))
            net = NetKind::Reg;
        bool isSigned = acceptKw("signed");
        Range r = parseOptionalRange();
        for (;;) {
            Decl d;
            d.loc = cur().loc;
            d.name = expectIdent("signal name");
            d.dir = dir;
            d.net = net;
            d.isSigned = isSigned;
            if (r.msb) {
                d.msb = clone(*r.msb);
                d.lsb = clone(*r.lsb);
            }
            if (isSym("[")) unsupported(cur().loc, "memories / unpacked arrays");
            if (acceptSym("=")) {
                if (dir != Direction::None && dir != Direction::Output)
                    fail(d.loc, "initialiser on an input port");
                d.init = parseExpr();
            }
            m.decls.push_back(std::move(d));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    void parseParam(Module& m) {
        bool local = isKw("localparam");
        advance();
        if (acceptKw("signed")) {
        }
        parseOptionalRange();
        for (;;) {
            ParamDecl p;
            p.loc = cur().loc;
            p.isLocal = local;
            p.name = expectIdent("parameter name");
            expectSym("=");
            p.value = parseExpr();
            m.params.push_back(std::move(p));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    void parseAssign(Module& m) {
        advance();
        if (isSym("#")) unsupported(cur().loc, "delays on continuous assignments");
        for (;;) {
            ContAssign a;
            a.loc = cur().loc;
            a.lhs = parsePrimary();
            expectSym("=");
            a.rhs = parseExpr();
            m.assigns.push_back(std::move(a));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    void parseAlways(Module& m) {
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
                        ExprPtr e = parseExpr();
                        if (e->kind != ExprKind::Ident && e->kind != ExprKind::BitSelect &&
                            e->kind != ExprKind::PartSelect)
                            fail(e->loc, "unsupported expression in sensitivity list");
                        if (edge) {
                            if (e->kind == ExprKind::PartSelect)
                                fail(e->loc, "an edge event must name a single bit");
                            ab.hasEdge = true;
                            EdgeEvent ev;
                            ev.positive = pos;
                            ev.loc = eloc;
                            ev.signal = std::move(e);
                            ab.edges.push_back(std::move(ev));
                        } else {
                            ab.level.push_back(e->name);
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
        m.always.push_back(std::move(ab));
    }

    void parseInstance(Module& m) {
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
                        pc.name = expectIdent("port name");
                        expectSym("(");
                        if (!isSym(")")) pc.expr = parseExpr();
                        expectSym(")");
                    } else
                        pc.expr = parseExpr();
                    one.conns.push_back(std::move(pc));
                    if (!acceptSym(",")) break;
                }
            }
            expectSym(")");
            m.instances.push_back(std::move(one));
            if (!acceptSym(",")) break;
        }
        expectSym(";");
    }

    // ------------------------------------------------------------------ statements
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
            if (acceptSym(":")) expectIdent("block label");
            while (!isKw("end")) {
                if (cur().kind == TokKind::End) fail(cur().loc, "missing 'end'");
                if (isKw("reg") || isKw("integer") || isKw("wire"))
                    unsupported(cur().loc, "declarations inside blocks");
                s->body.push_back(parseStmt());
            }
            advance();
            return s;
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
            if (isKw("casex")) unsupported(cur().loc, "'casex' (X wildcards)");
            s->isCasez = isKw("casez");
            advance();
            s->kind = StmtKind::Case;
            expectSym("(");
            s->cond = parseExpr();
            expectSym(")");
            while (!isKw("endcase")) {
                if (cur().kind == TokKind::End) fail(cur().loc, "missing 'endcase'");
                CaseItem item;
                item.loc = cur().loc;
                if (acceptKw("default")) {
                    item.isDefault = true;
                    acceptSym(":");
                } else {
                    for (;;) {
                        item.labels.push_back(parseExpr());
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
        if (isKw("for") || isKw("while") || isKw("repeat") || isKw("forever"))
            unsupported(cur().loc, "loops");
        if (isSym("#")) unsupported(cur().loc, "delay controls");
        if (isSym("@")) unsupported(cur().loc, "event controls inside statements");
        if (cur().kind == TokKind::Identifier && cur().text[0] == '$')
            unsupported(cur().loc, "system task '" + cur().text + "'");
        if (isKw("initial") || isKw("always"))
            fail(cur().loc, "unexpected '" + cur().text + "' inside a statement");
        // assignment
        s->lhs = parsePrimary();
        if (acceptSym("="))
            s->kind = StmtKind::Blocking;
        else if (acceptSym("<="))
            s->kind = StmtKind::NonBlocking;
        else
            fail(cur().loc, "expected '=' or '<=' in assignment but found '" + describe() + "'");
        if (isSym("#")) unsupported(cur().loc, "intra-assignment delays");
        s->rhs = parseExpr();
        expectSym(";");
        return s;
    }

    // ------------------------------------------------------------------ expressions
    ExprPtr mkExpr(ExprKind k, SourceLoc loc) {
        auto e = std::make_unique<Expr>();
        e->kind = k;
        e->loc = loc;
        return e;
    }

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
            {"||", {BinaryOp::LogicOr, 1}}, {"&&", {BinaryOp::LogicAnd, 2}}, {"|", {BinaryOp::BitOr, 3}},
            {"^", {BinaryOp::BitXor, 4}},   {"~^", {BinaryOp::BitXnor, 4}},  {"^~", {BinaryOp::BitXnor, 4}},
            {"&", {BinaryOp::BitAnd, 5}},   {"==", {BinaryOp::Eq, 6}},       {"!=", {BinaryOp::Neq, 6}},
            {"===", {BinaryOp::CaseEq, 6}}, {"!==", {BinaryOp::CaseNeq, 6}}, {"<", {BinaryOp::Lt, 7}},
            {"<=", {BinaryOp::Le, 7}},      {">", {BinaryOp::Gt, 7}},        {">=", {BinaryOp::Ge, 7}},
            {"<<", {BinaryOp::Shl, 8}},     {">>", {BinaryOp::Shr, 8}},      {"<<<", {BinaryOp::Ashl, 8}},
            {">>>", {BinaryOp::Ashr, 8}},   {"+", {BinaryOp::Add, 9}},       {"-", {BinaryOp::Sub, 9}},
            {"*", {BinaryOp::Mul, 10}},     {"/", {BinaryOp::Div, 10}},      {"%", {BinaryOp::Mod, 10}},
            {"**", {BinaryOp::Pow, 11}}};
        for (const auto& [s, info] : table)
            if (cur().text == s) {
                out = info;
                return true;
            }
        return false;
    }

    ExprPtr parseBinary(int minPrec) {
        ExprPtr lhs = parseUnary();
        BinInfo info{};
        while (binaryInfo(info) && info.prec >= minPrec) {
            SourceLoc loc = cur().loc;
            advance();
            ExprPtr rhs = parseBinary(info.prec + 1);
            auto e = mkExpr(ExprKind::Binary, loc);
            e->bop = info.op;
            e->ops.push_back(std::move(lhs));
            e->ops.push_back(std::move(rhs));
            lhs = std::move(e);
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

    ExprPtr parsePrimary() {
        const Token& t = cur();
        if (t.kind == TokKind::Number) {
            auto e = mkExpr(ExprKind::Number, t.loc);
            if (t.hasXz)
                fail(t.loc,
                     "X/Z/? values in literals are not supported (CoreFlow synthesises 2-state logic)");
            e->value = t.value;
            e->width = t.width;
            e->isSigned = t.isSigned;
            advance();
            return e;
        }
        if (t.kind == TokKind::Identifier) {
            if (t.text[0] == '$') unsupported(t.loc, "system function '" + t.text + "'");
            auto e = mkExpr(ExprKind::Ident, t.loc);
            e->name = t.text;
            advance();
            if (isSym("(")) unsupported(cur().loc, "function calls");
            if (isSym(".")) unsupported(cur().loc, "hierarchical references");
            if (isSym("[")) {
                SourceLoc loc = cur().loc;
                advance();
                ExprPtr first = parseExpr();
                if (acceptSym(":")) {
                    e->kind = ExprKind::PartSelect;
                    e->ops.push_back(std::move(first));
                    e->ops.push_back(parseExpr());
                } else if (isSym("+:") || isSym("-:")) {
                    unsupported(cur().loc, "indexed part-selects ('+:' / '-:')");
                } else {
                    e->kind = ExprKind::BitSelect;
                    e->ops.push_back(std::move(first));
                }
                expectSym("]");
                e->loc = loc.valid() ? e->loc : loc;
                if (isSym("[")) unsupported(cur().loc, "multi-dimensional selects");
            }
            return e;
        }
        if (acceptSym("(")) {
            ExprPtr e = parseExpr();
            expectSym(")");
            return e;
        }
        if (isSym("{")) {
            SourceLoc loc = t.loc;
            advance();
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
                return rep;
            }
            auto cat = mkExpr(ExprKind::Concat, loc);
            cat->ops.push_back(std::move(first));
            while (acceptSym(",")) cat->ops.push_back(parseExpr());
            expectSym("}");
            return cat;
        }
        fail(t.loc, "expected an expression but found '" + describe() + "'");
    }

    std::vector<Token> t_;
    size_t pos_ = 0;
    Diagnostics& diag_;
    Design& design_;
};

}  // namespace

void parseSource(std::string_view source, const std::string& fileName, Diagnostics& diag, Design& design) {
    uint32_t fid = diag.addFile(fileName);
    Parser p(lex(source, fid, diag), diag, design);
    p.parseAll();
}

void parseFile(const std::string& path, Diagnostics& diag, Design& design) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw CoreFlowError("cannot open Verilog file '" + path + "'");
    std::stringstream ss;
    ss << in.rdbuf();
    parseSource(ss.str(), path, diag, design);
}

}  // namespace coreflow::frontend
