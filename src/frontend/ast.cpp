#include "coreflow/frontend/ast.hpp"

namespace coreflow::ast {

const char* toString(UnaryOp op) {
    switch (op) {
        case UnaryOp::Plus:
            return "+";
        case UnaryOp::Minus:
            return "-";
        case UnaryOp::BitNot:
            return "~";
        case UnaryOp::LogicNot:
            return "!";
        case UnaryOp::RedAnd:
            return "&";
        case UnaryOp::RedNand:
            return "~&";
        case UnaryOp::RedOr:
            return "|";
        case UnaryOp::RedNor:
            return "~|";
        case UnaryOp::RedXor:
            return "^";
        case UnaryOp::RedXnor:
            return "~^";
    }
    return "?";
}

const char* toString(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add:
            return "+";
        case BinaryOp::Sub:
            return "-";
        case BinaryOp::Mul:
            return "*";
        case BinaryOp::Div:
            return "/";
        case BinaryOp::Mod:
            return "%";
        case BinaryOp::Pow:
            return "**";
        case BinaryOp::BitAnd:
            return "&";
        case BinaryOp::BitOr:
            return "|";
        case BinaryOp::BitXor:
            return "^";
        case BinaryOp::BitXnor:
            return "~^";
        case BinaryOp::LogicAnd:
            return "&&";
        case BinaryOp::LogicOr:
            return "||";
        case BinaryOp::Eq:
            return "==";
        case BinaryOp::Neq:
            return "!=";
        case BinaryOp::CaseEq:
            return "===";
        case BinaryOp::CaseNeq:
            return "!==";
        case BinaryOp::Lt:
            return "<";
        case BinaryOp::Le:
            return "<=";
        case BinaryOp::Gt:
            return ">";
        case BinaryOp::Ge:
            return ">=";
        case BinaryOp::Shl:
            return "<<";
        case BinaryOp::Shr:
            return ">>";
        case BinaryOp::Ashl:
            return "<<<";
        case BinaryOp::Ashr:
            return ">>>";
        case BinaryOp::WildEq:
            return "==?";
        case BinaryOp::WildNeq:
            return "!=?";
    }
    return "?";
}

const Module* Design::find(const std::string& name) const {
    for (const auto& m : modules)
        if (m.name == name) return &m;
    return nullptr;
}

const Package* Design::findPackage(const std::string& name) const {
    for (const auto& p : packages)
        if (p.name == name) return &p;
    return nullptr;
}

ExprPtr clone(const Expr& e) {
    auto c = std::make_unique<Expr>();
    c->kind = e.kind;
    c->loc = e.loc;
    c->value = e.value;
    c->width = e.width;
    c->isSigned = e.isSigned;
    c->fill = e.fill;
    c->xzMask = e.xzMask;
    c->castWidth = e.castWidth;
    c->castSign = e.castSign;
    c->down = e.down;
    c->keys = e.keys;
    c->name = e.name;
    c->uop = e.uop;
    c->bop = e.bop;
    for (const auto& o : e.ops) c->ops.push_back(o ? clone(*o) : nullptr);
    return c;
}

DataType cloneType(const DataType& t) {
    DataType r;
    r.typeName = t.typeName;
    r.net = t.net;
    r.isSigned = t.isSigned;
    r.hasType = t.hasType;
    for (const auto& d : t.dims) r.dims.push_back({clone(*d.msb), clone(*d.lsb)});
    return r;
}

Decl cloneDecl(const Decl& d) {
    Decl r;
    r.name = d.name;
    r.dir = d.dir;
    r.net = d.net;
    if (d.msb) {
        r.msb = clone(*d.msb);
        r.lsb = clone(*d.lsb);
    }
    r.isSigned = d.isSigned;
    if (d.init) r.init = clone(*d.init);
    r.loc = d.loc;
    r.typeName = d.typeName;
    for (const auto& x : d.extraDims) r.extraDims.push_back({clone(*x.msb), clone(*x.lsb)});
    for (const auto& x : d.udims) r.udims.push_back({clone(*x.msb), clone(*x.lsb)});
    r.isTemp = d.isTemp;
    return r;
}

StmtPtr cloneStmt(const Stmt& s) {
    auto c = std::make_unique<Stmt>();
    c->kind = s.kind;
    c->loc = s.loc;
    for (const auto& b : s.body) c->body.push_back(cloneStmt(*b));
    if (s.lhs) c->lhs = clone(*s.lhs);
    if (s.rhs) c->rhs = clone(*s.rhs);
    if (s.cond) c->cond = clone(*s.cond);
    if (s.thenStmt) c->thenStmt = cloneStmt(*s.thenStmt);
    if (s.elseStmt) c->elseStmt = cloneStmt(*s.elseStmt);
    for (const auto& it : s.items) {
        CaseItem ci;
        for (const auto& l : it.labels) ci.labels.push_back(clone(*l));
        ci.isDefault = it.isDefault;
        if (it.body) ci.body = cloneStmt(*it.body);
        ci.loc = it.loc;
        c->items.push_back(std::move(ci));
    }
    c->isCasez = s.isCasez;
    c->isCasex = s.isCasex;
    c->isInside = s.isInside;
    if (s.init) c->init = cloneStmt(*s.init);
    if (s.step) c->step = cloneStmt(*s.step);
    c->label = s.label;
    c->name = s.name;
    for (const auto& a : s.args) c->args.push_back(clone(*a));
    for (const auto& d : s.decls) c->decls.push_back(cloneDecl(d));
    c->vars = s.vars;
    return c;
}

std::string exprToString(const Expr& e) {
    switch (e.kind) {
        case ExprKind::Number:
            return e.width ? std::to_string(e.width) + "'d" + std::to_string(e.value)
                           : std::to_string(e.value);
        case ExprKind::Ident:
            return e.name;
        case ExprKind::BitSelect:
            return e.name + "[" + exprToString(*e.ops[0]) + "]";
        case ExprKind::PartSelect:
            return e.name + "[" + exprToString(*e.ops[0]) + ":" + exprToString(*e.ops[1]) + "]";
        case ExprKind::Unary:
            return std::string("(") + toString(e.uop) + exprToString(*e.ops[0]) + ")";
        case ExprKind::Binary:
            return "(" + exprToString(*e.ops[0]) + " " + toString(e.bop) + " " + exprToString(*e.ops[1]) +
                   ")";
        case ExprKind::Ternary:
            return "(" + exprToString(*e.ops[0]) + " ? " + exprToString(*e.ops[1]) + " : " +
                   exprToString(*e.ops[2]) + ")";
        case ExprKind::Concat: {
            std::string s = "{";
            for (size_t i = 0; i < e.ops.size(); ++i) s += (i ? ", " : "") + exprToString(*e.ops[i]);
            return s + "}";
        }
        case ExprKind::Replicate:
            return "{" + exprToString(*e.ops[0]) + exprToString(*e.ops[1]) + "}";
        case ExprKind::Cast:
            return std::string(e.castSign == 1   ? "signed'("
                               : e.castSign == 2 ? "unsigned'("
                                                 : "(") +
                   (e.castWidth ? std::to_string(e.castWidth) + "'" : std::string()) + "(" +
                   exprToString(*e.ops[0]) + "))";
        case ExprKind::Index:
            return exprToString(*e.ops[0]) + "[" + exprToString(*e.ops[1]) + "]";
        case ExprKind::RangeSel:
            return exprToString(*e.ops[0]) + "[" + exprToString(*e.ops[1]) + ":" + exprToString(*e.ops[2]) +
                   "]";
        case ExprKind::PlusSel:
            return exprToString(*e.ops[0]) + "[" + exprToString(*e.ops[1]) + (e.down ? "-:" : "+:") +
                   exprToString(*e.ops[2]) + "]";
        case ExprKind::Member:
            return exprToString(*e.ops[0]) + "." + e.name;
        case ExprKind::Call:
        case ExprKind::TypeCast:
        case ExprKind::Inside:
        case ExprKind::InsideRange:
        case ExprKind::Pattern: {
            std::string s = e.kind == ExprKind::Call       ? e.name + "("
                            : e.kind == ExprKind::TypeCast ? e.name + "'("
                            : e.kind == ExprKind::Inside   ? "inside("
                            : e.kind == ExprKind::Pattern  ? "'{"
                                                           : "[";
            for (size_t i = 0; i < e.ops.size(); ++i) s += (i ? ", " : "") + exprToString(*e.ops[i]);
            return s + (e.kind == ExprKind::Pattern ? "}" : e.kind == ExprKind::InsideRange ? "]" : ")");
        }
    }
    return "?";
}

Json toJson(const Expr& e) {
    Json j = Json::object();
    switch (e.kind) {
        case ExprKind::Number:
            j["kind"] = "number";
            j["value"] = e.value;
            j["width"] = e.width;
            break;
        case ExprKind::Ident:
            j["kind"] = "ident";
            j["name"] = e.name;
            break;
        case ExprKind::BitSelect:
            j["kind"] = "bit_select";
            j["name"] = e.name;
            break;
        case ExprKind::PartSelect:
            j["kind"] = "part_select";
            j["name"] = e.name;
            break;
        case ExprKind::Unary:
            j["kind"] = "unary";
            j["op"] = toString(e.uop);
            break;
        case ExprKind::Binary:
            j["kind"] = "binary";
            j["op"] = toString(e.bop);
            break;
        case ExprKind::Ternary:
            j["kind"] = "ternary";
            break;
        case ExprKind::Concat:
            j["kind"] = "concat";
            break;
        case ExprKind::Replicate:
            j["kind"] = "replicate";
            break;
        default:
            j["kind"] = "extended";
            break;
    }
    if (!e.ops.empty()) {
        Json arr = Json::array();
        for (const auto& o : e.ops) arr.push(toJson(*o));
        j["operands"] = std::move(arr);
    }
    j["text"] = exprToString(e);
    if (e.loc.valid()) j["line"] = e.loc.line;
    return j;
}

namespace {
Json toJson(const Stmt& s) {
    Json j = Json::object();
    switch (s.kind) {
        case StmtKind::Empty:
            j["kind"] = "empty";
            break;
        case StmtKind::Block: {
            j["kind"] = "block";
            Json arr = Json::array();
            for (const auto& b : s.body) arr.push(toJson(*b));
            j["statements"] = std::move(arr);
            break;
        }
        case StmtKind::Blocking:
        case StmtKind::NonBlocking:
            j["kind"] = s.kind == StmtKind::Blocking ? "blocking_assign" : "nonblocking_assign";
            j["lhs"] = exprToString(*s.lhs);
            j["rhs"] = toJson(*s.rhs);
            break;
        case StmtKind::If:
            j["kind"] = "if";
            j["condition"] = toJson(*s.cond);
            j["then"] = toJson(*s.thenStmt);
            if (s.elseStmt) j["else"] = toJson(*s.elseStmt);
            break;
        case StmtKind::Case: {
            j["kind"] = "case";
            j["subject"] = toJson(*s.cond);
            Json items = Json::array();
            for (const auto& it : s.items) {
                Json ji = Json::object();
                ji["default"] = it.isDefault;
                Json labels = Json::array();
                for (const auto& l : it.labels) labels.push(exprToString(*l));
                ji["labels"] = std::move(labels);
                ji["body"] = toJson(*it.body);
                items.push(std::move(ji));
            }
            j["items"] = std::move(items);
            break;
        }
        default:
            j["kind"] = "extended";
            break;
    }
    return j;
}
}  // namespace

Json toJson(const Module& m) {
    Json j = Json::object();
    j["name"] = m.name;
    Json ports = Json::array();
    for (const auto& p : m.portOrder) ports.push(p);
    j["port_order"] = std::move(ports);
    Json params = Json::array();
    for (const auto& p : m.params) {
        Json jp = Json::object();
        jp["name"] = p.name;
        jp["value"] = exprToString(*p.value);
        jp["local"] = p.isLocal;
        params.push(std::move(jp));
    }
    j["parameters"] = std::move(params);
    Json decls = Json::array();
    for (const auto& d : m.decls) {
        Json jd = Json::object();
        jd["name"] = d.name;
        jd["direction"] = d.dir == Direction::Input    ? "input"
                          : d.dir == Direction::Output ? "output"
                          : d.dir == Direction::Inout  ? "inout"
                                                       : "none";
        jd["net"] = d.net == NetKind::Reg ? "reg" : d.net == NetKind::Wire ? "wire" : "none";
        if (d.msb) jd["range"] = "[" + exprToString(*d.msb) + ":" + exprToString(*d.lsb) + "]";
        decls.push(std::move(jd));
    }
    j["declarations"] = std::move(decls);
    Json assigns = Json::array();
    for (const auto& a : m.assigns) {
        Json ja = Json::object();
        ja["lhs"] = exprToString(*a.lhs);
        ja["rhs"] = toJson(*a.rhs);
        assigns.push(std::move(ja));
    }
    j["assigns"] = std::move(assigns);
    Json always = Json::array();
    for (const auto& a : m.always) {
        Json ja = Json::object();
        ja["sensitivity"] = a.star ? "*" : "list";
        ja["body"] = toJson(*a.body);
        always.push(std::move(ja));
    }
    j["always_blocks"] = std::move(always);
    Json insts = Json::array();
    for (const auto& i : m.instances) {
        Json ji = Json::object();
        ji["module"] = i.moduleName;
        ji["name"] = i.instName;
        Json conns = Json::array();
        for (const auto& c : i.conns) {
            Json jc = Json::object();
            jc["port"] = c.name;
            jc["expr"] = c.expr ? exprToString(*c.expr) : "";
            conns.push(std::move(jc));
        }
        ji["connections"] = std::move(conns);
        insts.push(std::move(ji));
    }
    j["instances"] = std::move(insts);
    return j;
}

Json toJson(const Design& d) {
    Json j = Json::object();
    Json mods = Json::array();
    for (const auto& m : d.modules) mods.push(toJson(m));
    j["modules"] = std::move(mods);
    return j;
}

}  // namespace coreflow::ast
