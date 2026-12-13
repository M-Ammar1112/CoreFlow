#include "coreflow/frontend/specialize.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <optional>
#include <set>

namespace coreflow::frontend {
using namespace ast;

namespace {

constexpr int kMaxIterations = 20000;  // unrolled loop iterations per loop
constexpr int kMaxCallDepth = 48;
constexpr int64_t kMaxElements = 1 << 20;  // memory words / generate instances per construct

// ===================================================================================== constant values
struct CV {
    int64_t v = 0;
    int w = 32;
    bool sgn = true;
};

uint64_t maskOf(int w) {
    return w >= 64 ? ~uint64_t{0} : ((uint64_t{1} << w) - 1);
}
int64_t normV(int64_t v, int w, bool s) {
    if (w >= 64) return v;
    uint64_t m = maskOf(w), u = static_cast<uint64_t>(v) & m;
    if (s && ((u >> (w - 1)) & 1)) u |= ~m;
    return static_cast<int64_t>(u);
}
CV mkCV(int64_t v, int w, bool s) {
    return CV{normV(v, w, s), w, s};
}
uint64_t zext(const CV& c) {
    return static_cast<uint64_t>(c.v) & maskOf(c.w);
}
int64_t extend(const CV& c, bool resultSigned) {
    return resultSigned ? c.v : static_cast<int64_t>(zext(c));
}

// ===================================================================================== shapes and scopes
struct Shape;
struct SField {
    std::string name;
    int offset = 0;
    int width = 1;
    std::shared_ptr<Shape> shape;
};
struct StructInfo {
    std::vector<SField> fields;
    int width = 0;
    bool isUnion = false;
};
struct Shape {
    int width = 1;
    bool isSigned = false;
    std::vector<std::pair<int, int>> pdims;  // packed dimensions, outermost first
    std::shared_ptr<const StructInfo> st;    // element type is a packed struct
    std::vector<std::pair<int, int>> udims;  // unpacked dimensions (memories)
    bool isEnum = false;
};

struct Binding {
    enum class K : uint8_t { Const, Sig, Type } k = K::Const;
    CV cv;
    std::string name;  // Sig: flat name (memories: base name)
    Shape shape;       // Sig / Type
    int fmsb = 0, flsb = 0;
    bool scalar = true;  // Sig: flat declaration has no range
};

struct Scope;
using ScopeP = std::shared_ptr<Scope>;
struct FuncEntry {
    const Function* fn = nullptr;
    std::vector<ScopeP> scopes;  // scope chain the function was declared in
};
struct Scope {
    std::map<std::string, Binding> names;
    std::map<std::string, FuncEntry> funcs;
};

struct View {  // current selection while walking a select chain
    std::vector<int64_t> widx;
    int off = 0;
    int width = 1;
    std::vector<std::pair<int, int>> pdims;
    std::shared_ptr<const StructInfo> st;
    bool isSigned = false;
};

struct DimInfo {
    bool unpacked = false;
    bool pseudo = false;  // single-bit scalar indexed with [0]
    int msb = 0, lsb = 0;
    int elemWidth = 1;
};

int dimSize(int msb, int lsb) {
    return std::abs(msb - lsb) + 1;
}
int dimPos(int msb, int lsb, int64_t idx) {
    return static_cast<int>(msb >= lsb ? idx - lsb : lsb - idx);
}
bool dimHas(int msb, int lsb, int64_t idx) {
    return idx >= std::min(msb, lsb) && idx <= std::max(msb, lsb);
}

class S {
    std::vector<std::weak_ptr<Scope>> allScopes_;

  public:
    ~S() {
        // a function entry keeps the scope chain it was declared in, which contains the scope that owns the
        // entry: break these shared_ptr cycles
        for (auto& w : allScopes_)
            if (auto p = w.lock()) p->funcs.clear();
    }
    ScopeP newScope() {
        auto p = std::make_shared<Scope>();
        allScopes_.push_back(p);
        return p;
    }
    S(const Design& d, Diagnostics& diag) : design_(d), diag_(diag) {
        unitScope_ = newScope();
        initUnit();
    }

    const Module& get(const Module& m, const std::map<std::string, int64_t>& overrides) {
        std::string key = m.name;
        for (const auto& kv : overrides) key += "|" + kv.first + "=" + std::to_string(kv.second);
        auto it = cache_.find(key);
        if (it != cache_.end()) return *it->second;
        auto out = std::make_unique<Module>();
        out->name = m.name;
        out->portOrder = m.portOrder;
        out->loc = m.loc;
        out_ = out.get();
        callCounter_ = tempCounter_ = genCounter_ = 0;
        callDepth_ = 0;
        dirty_.clear();
        loops_.clear();
        frames_.clear();
        sigWidth_.clear();
        auto ms = newScope();
        scopes_.clear();
        scopes_.push_back(unitScope_);
        scopes_.push_back(ms);
        for (const auto& imp : m.imports) importPackage(imp, *ms);
        processParams(m.params, &overrides, *ms);
        processItems(m, "", ms);
        out_ = nullptr;
        const Module& ref = *out;
        cache_[key] = std::move(out);
        return ref;
    }

  private:
    // ================================================================================= small builders
    ExprPtr mkE(ExprKind k, SourceLoc loc) {
        auto e = std::make_unique<Expr>();
        e->kind = k;
        e->loc = loc;
        return e;
    }
    ExprPtr numInt(int64_t v, SourceLoc loc) {
        auto e = mkE(ExprKind::Number, loc);
        e->value = static_cast<uint64_t>(v);
        e->width = 0;
        e->isSigned = true;
        return e;
    }
    ExprPtr numCV(const CV& c, SourceLoc loc) {
        if (c.w == 32 && c.sgn) return numInt(c.v, loc);
        auto e = mkE(ExprKind::Number, loc);
        e->value = static_cast<uint64_t>(c.v) & maskOf(c.w);
        e->width = c.w;
        e->isSigned = c.sgn;
        return e;
    }
    ExprPtr ident(const std::string& n, SourceLoc loc) {
        auto e = mkE(ExprKind::Ident, loc);
        e->name = n;
        return e;
    }
    ExprPtr bin(BinaryOp op, ExprPtr a, ExprPtr b, SourceLoc loc) {
        auto e = mkE(ExprKind::Binary, loc);
        e->bop = op;
        e->ops.push_back(std::move(a));
        e->ops.push_back(std::move(b));
        return e;
    }
    ExprPtr un(UnaryOp op, ExprPtr a, SourceLoc loc) {
        auto e = mkE(ExprKind::Unary, loc);
        e->uop = op;
        e->ops.push_back(std::move(a));
        return e;
    }
    ExprPtr tern(ExprPtr c, ExprPtr a, ExprPtr b, SourceLoc loc) {
        auto e = mkE(ExprKind::Ternary, loc);
        e->ops.push_back(std::move(c));
        e->ops.push_back(std::move(a));
        e->ops.push_back(std::move(b));
        return e;
    }
    ExprPtr castTo(ExprPtr inner, int width, int sign, SourceLoc loc) {
        auto e = mkE(ExprKind::Cast, loc);
        e->castWidth = width;
        e->castSign = sign;
        e->ops.push_back(std::move(inner));
        return e;
    }
    StmtPtr mkS(StmtKind k, SourceLoc loc) {
        auto s = std::make_unique<Stmt>();
        s->kind = k;
        s->loc = loc;
        return s;
    }
    StmtPtr assignS(StmtKind k, ExprPtr l, ExprPtr r, SourceLoc loc) {
        auto s = mkS(k, loc);
        s->lhs = std::move(l);
        s->rhs = std::move(r);
        return s;
    }
    StmtPtr blockS(std::vector<StmtPtr> body, SourceLoc loc) {
        auto s = mkS(StmtKind::Block, loc);
        s->body = std::move(body);
        return s;
    }
    StmtPtr ifS(ExprPtr c, StmtPtr t, StmtPtr e, SourceLoc loc) {
        auto s = mkS(StmtKind::If, loc);
        s->cond = std::move(c);
        s->thenStmt = std::move(t);
        s->elseStmt = std::move(e);
        return s;
    }
    void err(SourceLoc loc, const std::string& msg) { diag_.error(loc, msg); }

    // ================================================================================= scopes
    Binding* lookup(const std::string& name) {
        auto pos = name.find("::");
        if (pos != std::string::npos) {
            ScopeP ps = packageScope(name.substr(0, pos));
            if (!ps) return nullptr;
            auto it = ps->names.find(name.substr(pos + 2));
            return it == ps->names.end() ? nullptr : &it->second;
        }
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto f = (*it)->names.find(name);
            if (f != (*it)->names.end()) return &f->second;
        }
        return nullptr;
    }
    const FuncEntry* lookupFunc(const std::string& name) {
        auto pos = name.find("::");
        if (pos != std::string::npos) {
            ScopeP ps = packageScope(name.substr(0, pos));
            if (!ps) return nullptr;
            auto it = ps->funcs.find(name.substr(pos + 2));
            return it == ps->funcs.end() ? nullptr : &it->second;
        }
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto f = (*it)->funcs.find(name);
            if (f != (*it)->funcs.end()) return &f->second;
        }
        return nullptr;
    }

    void initUnit() {
        auto saved = scopes_;
        scopes_ = {unitScope_};
        processParams(design_.unit.params, nullptr, *unitScope_);
        processTypedefsAndFuncs(design_.unit, unitScope_);
        scopes_ = saved;
    }

    ScopeP packageScope(const std::string& name) {
        auto it = pkgScopes_.find(name);
        if (it != pkgScopes_.end()) return it->second;
        const Package* p = design_.findPackage(name);
        if (!p) {
            err({}, "package '" + name + "' is not defined");
            pkgScopes_[name] = nullptr;
            return nullptr;
        }
        auto ps = newScope();
        pkgScopes_[name] = ps;  // (self-reference guard)
        auto saved = scopes_;
        scopes_ = {unitScope_, ps};
        for (const std::string& imp : p->imports) importPackage(imp, *ps);
        processParams(p->params, nullptr, *ps);
        processTypedefsAndFuncs(*p, ps);
        scopes_ = saved;
        return ps;
    }

    void importPackage(const std::string& pkg, Scope& into) {
        ScopeP ps = packageScope(pkg);
        if (!ps) return;
        for (const auto& kv : ps->names) into.names.emplace(kv.first, kv.second);
        for (const auto& kv : ps->funcs) into.funcs.emplace(kv.first, kv.second);
    }

    // ================================================================================= types
    Shape resolveShape(const std::string& typeName, bool isSigned, const std::vector<const Range*>& dims,
                       SourceLoc loc) {
        Shape s;
        if (!typeName.empty()) {
            Binding* b = lookup(typeName);
            if (!b || b->k != Binding::K::Type) {
                err(loc, "unknown type '" + typeName + "'");
            } else {
                s = b->shape;
            }
        }
        s.udims.clear();
        if (isSigned) s.isSigned = true;
        if (!dims.empty()) {
            std::vector<std::pair<int, int>> nd;
            int64_t total = s.width;
            for (const Range* r : dims) {
                auto hi = ce(*r->msb), lo = ce(*r->lsb);
                if (!hi || !lo) {
                    err(r->msb->loc, "range bound must be a constant expression");
                    return Shape{};
                }
                nd.emplace_back(static_cast<int>(hi->v), static_cast<int>(lo->v));
                total *= dimSize(static_cast<int>(hi->v), static_cast<int>(lo->v));
                if (total > 1 << 20) {
                    err(r->msb->loc, "vector is too wide");
                    return Shape{};
                }
            }
            nd.insert(nd.end(), s.pdims.begin(), s.pdims.end());
            s.pdims = std::move(nd);
            s.width = static_cast<int>(total);
        }
        return s;
    }

    Shape shapeOf(const DataType& t, SourceLoc loc) {
        std::vector<const Range*> dims;
        for (const auto& d : t.dims) dims.push_back(&d);
        return resolveShape(t.typeName, t.isSigned, dims, loc);
    }

    Shape shapeOfDecl(const Decl& d) {
        std::vector<const Range*> dims;
        Range first;
        if (d.msb) {
            first.msb = clone(*d.msb);
            first.lsb = clone(*d.lsb);
        }
        std::vector<Range> keep;
        if (d.msb) {
            keep.push_back(std::move(first));
        }
        for (const auto& x : d.extraDims) keep.push_back({clone(*x.msb), clone(*x.lsb)});
        for (const auto& r : keep) dims.push_back(&r);
        Shape s = resolveShape(d.typeName, d.isSigned, dims, d.loc);
        for (const auto& u : d.udims) {
            auto hi = ce(*u.msb), lo = ce(*u.lsb);
            if (!hi || !lo) {
                err(d.loc, "array bound must be a constant expression");
                continue;
            }
            s.udims.emplace_back(static_cast<int>(hi->v), static_cast<int>(lo->v));
        }
        return s;
    }

    void processTypedef(const TypeDef& td, const ScopeP& scope) {
        Binding b;
        b.k = Binding::K::Type;
        if (td.kind == TypeDef::Kind::Alias) {
            b.shape = shapeOf(td.base, td.loc);
        } else if (td.kind == TypeDef::Kind::Enum) {
            Shape base;
            if (td.base.hasType || !td.base.dims.empty() || !td.base.typeName.empty()) {
                base = shapeOf(td.base, td.loc);
            } else {
                base.width = 32;
                base.isSigned = true;
            }
            base.isEnum = true;
            b.shape = base;
            int64_t next = 0;
            for (const auto& it : td.enumItems) {
                if (it.value) {
                    auto v = ce(*it.value);
                    if (!v) {
                        err(td.loc, "enumeration value of '" + it.name + "' must be a constant");
                        continue;
                    }
                    next = v->v;
                }
                Binding cb;
                cb.k = Binding::K::Const;
                cb.cv = mkCV(next, base.width, base.isSigned);
                scope->names[it.name] = cb;
                ++next;
            }
        } else {
            auto info = std::make_shared<StructInfo>();
            info->isUnion = td.isUnion;
            int total = 0;
            for (const auto& f : td.fields) {
                Shape fs = shapeOf(f.type, td.loc);
                SField sf;
                sf.name = f.name;
                sf.width = fs.width;
                sf.shape = std::make_shared<Shape>(fs);
                info->fields.push_back(std::move(sf));
                total = td.isUnion ? std::max(total, fs.width) : total + fs.width;
            }
            info->width = total;
            int off = total;
            for (auto& f : info->fields) {
                if (td.isUnion) {
                    f.offset = 0;
                } else {
                    off -= f.width;
                    f.offset = off;
                }
            }
            b.shape.width = total;
            b.shape.isSigned = td.base.isSigned;
            b.shape.st = info;
        }
        scope->names[td.name] = b;
    }

    void processTypedefsAndFuncs(const Items& it, const ScopeP& scope) {
        for (const auto& imp : it.imports) importPackage(imp, *scope);
        for (const auto& td : it.typedefs) processTypedef(td, scope);
        for (const auto& f : it.functions) {
            FuncEntry fe;
            fe.fn = &f;
            fe.scopes = scopes_;
            scope->funcs[f.name] = std::move(fe);
        }
    }

    void processParams(const std::vector<ParamDecl>& params, const std::map<std::string, int64_t>* overrides,
                       Scope& scope) {
        for (const auto& p : params) {
            if (p.isType) {
                err(p.loc, "type parameters ('parameter type') are not supported");
                continue;
            }
            CV cv;
            auto ov = (overrides && !p.isLocal) ? overrides->find(p.name) : decltype(overrides->end()){};
            if (overrides && !p.isLocal && ov != overrides->end()) {
                cv = mkCV(ov->second, 32, true);
            } else if (auto v = ce(*p.value)) {
                cv = *v;
            } else {
                err(p.loc, "parameter value of '" + p.name + "' must be a constant expression, found '" +
                               exprToString(*p.value) + "'");
                cv = mkCV(0, 32, true);
            }
            if (p.type.hasType || !p.type.dims.empty()) {
                Shape sh = shapeOf(p.type, p.loc);
                cv = mkCV(extend(cv, cv.sgn), sh.width, sh.isSigned);
            }
            Binding b;
            b.k = Binding::K::Const;
            b.cv = cv;
            scope.names[p.name] = b;
        }
    }

    // ================================================================================= constants
    std::map<std::string, CV>* env() { return envs_.empty() ? nullptr : envs_.back(); }

    std::optional<CV> ce(const Expr& e) {
        switch (e.kind) {
            case ExprKind::Number: {
                if (e.xzMask || e.fill) return std::nullopt;
                int w = e.width ? e.width : 32;
                return mkCV(static_cast<int64_t>(e.value), w, e.isSigned);
            }
            case ExprKind::Ident: {
                if (auto* en = env()) {
                    auto it = en->find(e.name);
                    if (it != en->end()) return it->second;
                }
                Binding* b = lookup(e.name);
                if (b && b->k == Binding::K::Const) return b->cv;
                return std::nullopt;
            }
            case ExprKind::Unary: {
                auto a = ce(*e.ops[0]);
                if (!a) return std::nullopt;
                switch (e.uop) {
                    case UnaryOp::Plus:
                        return a;
                    case UnaryOp::Minus:
                        return mkCV(-a->v, a->w, a->sgn);
                    case UnaryOp::BitNot:
                        return mkCV(~a->v, a->w, a->sgn);
                    case UnaryOp::LogicNot:
                        return mkCV(a->v == 0, 1, false);
                    case UnaryOp::RedAnd:
                        return mkCV(zext(*a) == maskOf(a->w), 1, false);
                    case UnaryOp::RedNand:
                        return mkCV(zext(*a) != maskOf(a->w), 1, false);
                    case UnaryOp::RedOr:
                        return mkCV(zext(*a) != 0, 1, false);
                    case UnaryOp::RedNor:
                        return mkCV(zext(*a) == 0, 1, false);
                    case UnaryOp::RedXor:
                    case UnaryOp::RedXnor: {
                        int p = __builtin_popcountll(zext(*a)) & 1;
                        return mkCV(e.uop == UnaryOp::RedXor ? p : !p, 1, false);
                    }
                }
                return std::nullopt;
            }
            case ExprKind::Binary:
                return ceBinary(e);
            case ExprKind::Ternary: {
                auto c = ce(*e.ops[0]);
                if (!c) return std::nullopt;
                auto a = ce(*e.ops[1]), b = ce(*e.ops[2]);
                if (!a || !b) return std::nullopt;
                int w = std::max(a->w, b->w);
                bool s = a->sgn && b->sgn;
                const CV& pick = c->v ? *a : *b;
                return mkCV(extend(pick, s), w, s);
            }
            case ExprKind::Concat: {
                uint64_t acc = 0;
                int w = 0;
                for (const auto& o : e.ops) {
                    auto p = ce(*o);
                    if (!p) return std::nullopt;
                    if (w + p->w > 64) return std::nullopt;
                    acc = (w == 0 ? 0 : acc << p->w) | zext(*p);
                    w += p->w;
                }
                return mkCV(static_cast<int64_t>(acc), w, false);
            }
            case ExprKind::Replicate: {
                auto n = ce(*e.ops[0]);
                auto p = ce(*e.ops[1]);
                if (!n || !p || n->v < 0 || n->v * p->w > 64) return std::nullopt;
                uint64_t acc = 0;
                for (int64_t i = 0; i < n->v; ++i) acc = (acc << p->w) | zext(*p);
                return mkCV(static_cast<int64_t>(acc), static_cast<int>(n->v) * p->w, false);
            }
            case ExprKind::Index: {
                auto b = ce(*e.ops[0]);
                auto i = ce(*e.ops[1]);
                if (!b || !i || i->v < 0 || i->v >= b->w) return std::nullopt;
                return mkCV((zext(*b) >> i->v) & 1, 1, false);
            }
            case ExprKind::RangeSel: {
                auto b = ce(*e.ops[0]);
                auto h = ce(*e.ops[1]), l = ce(*e.ops[2]);
                if (!b || !h || !l || l->v < 0 || h->v < l->v || h->v >= b->w) return std::nullopt;
                int w = static_cast<int>(h->v - l->v) + 1;
                return mkCV(static_cast<int64_t>((zext(*b) >> l->v) & maskOf(w)), w, false);
            }
            case ExprKind::TypeCast:
                return ceTypeCast(e);
            case ExprKind::Call:
                return ceCall(e);
            case ExprKind::Cast: {
                auto a = ce(*e.ops[0]);
                if (!a) return std::nullopt;
                int w = e.castWidth ? e.castWidth : a->w;
                bool s = e.castSign == 1 ? true : e.castSign == 2 ? false : a->sgn;
                return mkCV(extend(*a, a->sgn), w, s);
            }
            default:
                return std::nullopt;
        }
    }

    std::optional<CV> ceBinary(const Expr& e) {
        auto a = ce(*e.ops[0]);
        auto b = ce(*e.ops[1]);
        if (!a || !b) return std::nullopt;
        const bool rs = a->sgn && b->sgn;
        int w = std::max(a->w, b->w);
        const int64_t x = extend(*a, rs), y = extend(*b, rs);
        const uint64_t ux = static_cast<uint64_t>(x) & maskOf(w), uy = static_cast<uint64_t>(y) & maskOf(w);
        switch (e.bop) {
            case BinaryOp::Add:
                return mkCV(x + y, w, rs);
            case BinaryOp::Sub:
                return mkCV(x - y, w, rs);
            case BinaryOp::Mul:
                return mkCV(static_cast<int64_t>(static_cast<uint64_t>(x) * static_cast<uint64_t>(y)), w, rs);
            case BinaryOp::Div:
                if (y == 0) return std::nullopt;
                return rs ? mkCV(x / y, w, rs) : mkCV(static_cast<int64_t>(ux / uy), w, rs);
            case BinaryOp::Mod:
                if (y == 0) return std::nullopt;
                return rs ? mkCV(x % y, w, rs) : mkCV(static_cast<int64_t>(ux % uy), w, rs);
            case BinaryOp::Pow: {
                if (b->v < 0) return mkCV(0, a->w, a->sgn);
                int64_t r = 1;
                for (int64_t i = 0; i < b->v && i < 64; ++i)
                    r = static_cast<int64_t>(static_cast<uint64_t>(r) * static_cast<uint64_t>(a->v));
                return mkCV(r, a->w, a->sgn);
            }
            case BinaryOp::BitAnd:
                return mkCV(x & y, w, rs);
            case BinaryOp::BitOr:
                return mkCV(x | y, w, rs);
            case BinaryOp::BitXor:
                return mkCV(x ^ y, w, rs);
            case BinaryOp::BitXnor:
                return mkCV(~(x ^ y), w, rs);
            case BinaryOp::LogicAnd:
                return mkCV(a->v != 0 && b->v != 0, 1, false);
            case BinaryOp::LogicOr:
                return mkCV(a->v != 0 || b->v != 0, 1, false);
            case BinaryOp::Eq:
            case BinaryOp::CaseEq:
                return mkCV(x == y, 1, false);
            case BinaryOp::Neq:
            case BinaryOp::CaseNeq:
                return mkCV(x != y, 1, false);
            case BinaryOp::Lt:
                return mkCV(rs ? x < y : ux < uy, 1, false);
            case BinaryOp::Le:
                return mkCV(rs ? x <= y : ux <= uy, 1, false);
            case BinaryOp::Gt:
                return mkCV(rs ? x > y : ux > uy, 1, false);
            case BinaryOp::Ge:
                return mkCV(rs ? x >= y : ux >= uy, 1, false);
            case BinaryOp::Shl:
                return mkCV(b->v >= 64 || b->v < 0 ? 0 : static_cast<int64_t>(zext(*a) << b->v), a->w,
                            a->sgn);
            case BinaryOp::Shr:
                return mkCV(b->v >= 64 || b->v < 0 ? 0 : static_cast<int64_t>(zext(*a) >> b->v), a->w,
                            a->sgn);
            case BinaryOp::Ashl:
                return mkCV(b->v >= 64 || b->v < 0 ? 0 : static_cast<int64_t>(zext(*a) << b->v), a->w,
                            a->sgn);
            case BinaryOp::Ashr:
                if (a->sgn)
                    return mkCV(b->v >= 63 || b->v < 0 ? (a->v < 0 ? -1 : 0) : a->v >> b->v, a->w, true);
                return mkCV(b->v >= 64 || b->v < 0 ? 0 : static_cast<int64_t>(zext(*a) >> b->v), a->w, false);
            default:
                return std::nullopt;
        }
    }

    std::optional<CV> ceTypeCast(const Expr& e) {
        if (e.name.empty()) {  // size'(x)
            auto n = ce(*e.ops[0]);
            auto a = ce(*e.ops[1]);
            if (!n || !a || n->v <= 0 || n->v > 64) return std::nullopt;
            return mkCV(extend(*a, a->sgn), static_cast<int>(n->v), a->sgn);
        }
        auto a = ce(*e.ops[0]);
        if (!a) return std::nullopt;
        if (e.name == "signed") return mkCV(extend(*a, a->sgn), a->w, true);
        if (e.name == "unsigned") return mkCV(static_cast<int64_t>(zext(*a)), a->w, false);
        int w = 0;
        bool s = false;
        if (typeKwInfo(e.name, w, s)) return mkCV(extend(*a, a->sgn), w, s);
        Binding* b = lookup(e.name);
        if (b && b->k == Binding::K::Type) return mkCV(extend(*a, a->sgn), b->shape.width, b->shape.isSigned);
        if (b && b->k == Binding::K::Const && b->cv.v > 0 && b->cv.v <= 64)
            return mkCV(extend(*a, a->sgn), static_cast<int>(b->cv.v), a->sgn);
        return std::nullopt;
    }

    static bool typeKwInfo(const std::string& n, int& w, bool& s) {
        if (n == "int" || n == "integer") {
            w = 32;
            s = true;
        } else if (n == "byte") {
            w = 8;
            s = true;
        } else if (n == "shortint") {
            w = 16;
            s = true;
        } else if (n == "longint") {
            w = 64;
            s = true;
        } else if (n == "logic" || n == "bit" || n == "reg") {
            w = 1;
            s = false;
        } else {
            return false;
        }
        return true;
    }

    std::optional<CV> ceCall(const Expr& e) {
        const std::string& n = e.name;
        if (n == "$clog2") {
            if (e.ops.size() != 1) return std::nullopt;
            auto a = ce(*e.ops[0]);
            if (!a) return std::nullopt;
            uint64_t v = zext(*a);
            int r = 0;
            if (v > 1)
                for (uint64_t x = v - 1; x; x >>= 1) ++r;
            return mkCV(r, 32, true);
        }
        if (n == "$signed" || n == "$unsigned") {
            auto a = e.ops.size() == 1 ? ce(*e.ops[0]) : std::nullopt;
            if (!a) return std::nullopt;
            return n == "$signed" ? mkCV(extend(*a, a->sgn), a->w, true)
                                  : mkCV(static_cast<int64_t>(zext(*a)), a->w, false);
        }
        if (n == "$bits" || n == "$size" || n == "$high" || n == "$low" || n == "$left" || n == "$right")
            return ceShapeQuery(e);
        if (n == "$countones") {
            auto a = e.ops.size() == 1 ? ce(*e.ops[0]) : std::nullopt;
            if (!a) return std::nullopt;
            return mkCV(__builtin_popcountll(zext(*a)), 32, true);
        }
        if (n == "$pow") {
            if (e.ops.size() != 2) return std::nullopt;
            auto a = ce(*e.ops[0]), b = ce(*e.ops[1]);
            if (!a || !b) return std::nullopt;
            int64_t r = 1;
            for (int64_t i = 0; i < b->v && i < 64; ++i) r *= a->v;
            return mkCV(r, 32, true);
        }
        if (!n.empty() && n[0] == '$') return std::nullopt;
        const FuncEntry* fe = lookupFunc(n);
        if (!fe || fe->fn->isTask) return std::nullopt;
        return ceUserFunction(*fe, e);
    }

    std::optional<CV> ceShapeQuery(const Expr& e) {
        if (e.ops.size() < 1) return std::nullopt;
        const Expr& a = *e.ops[0];
        const std::string& n = e.name;
        const Shape* sh = nullptr;
        Shape tmp;
        if (a.kind == ExprKind::Ident) {
            Binding* b = lookup(a.name);
            if (b && (b->k == Binding::K::Sig || b->k == Binding::K::Type)) {
                sh = &b->shape;
            } else if (b && b->k == Binding::K::Const) {
                if (n == "$bits") return mkCV(b->cv.w, 32, true);
                return std::nullopt;
            }
        } else if (a.kind == ExprKind::Member || a.kind == ExprKind::Index) {
            View v;
            Binding* b = nullptr;
            if (staticView(a, b, v)) {
                tmp.width = v.width;
                tmp.pdims = v.pdims;
                tmp.st = v.st;
                tmp.isSigned = v.isSigned;
                sh = &tmp;
            }
        }
        if (!sh) return std::nullopt;
        if (n == "$bits") {
            int64_t mem = 1;
            for (auto& u : sh->udims) mem *= dimSize(u.first, u.second);
            return mkCV(sh->width * mem, 32, true);
        }
        std::pair<int, int> d{0, 0};
        if (!sh->udims.empty())
            d = sh->udims[0];
        else if (!sh->pdims.empty())
            d = sh->pdims[0];
        else
            d = {sh->width - 1, 0};
        if (n == "$size") return mkCV(dimSize(d.first, d.second), 32, true);
        if (n == "$high") return mkCV(std::max(d.first, d.second), 32, true);
        if (n == "$low") return mkCV(std::min(d.first, d.second), 32, true);
        if (n == "$left") return mkCV(d.first, 32, true);
        return mkCV(d.second, 32, true);
    }

    // ---- constant function interpretation (used for parameter / range / generate expressions)
    std::optional<CV> ceUserFunction(const FuncEntry& fe, const Expr& call) {
        const Function& f = *fe.fn;
        if (callDepth_ >= kMaxCallDepth) return std::nullopt;
        std::map<std::string, CV> vars;
        std::vector<CV> argv;
        for (const auto& a : call.ops) {
            auto v = ce(*a);
            if (!v) return std::nullopt;
            argv.push_back(*v);
        }
        for (size_t i = 0; i < f.args.size(); ++i) {
            CV v;
            if (i < argv.size()) {
                v = argv[i];
            } else if (f.args[i].def) {
                auto d = ce(*f.args[i].def);
                if (!d) return std::nullopt;
                v = *d;
            } else {
                return std::nullopt;
            }
            Shape sh = f.args[i].type.hasType || !f.args[i].type.dims.empty() ? shapeOf(f.args[i].type, f.loc)
                                                                              : Shape{};
            if (f.args[i].type.hasType || !f.args[i].type.dims.empty())
                v = mkCV(extend(v, v.sgn), sh.width, sh.isSigned);
            vars[f.args[i].name] = v;
        }
        Shape rs;
        if (f.hasRet && (f.ret.hasType || !f.ret.dims.empty())) rs = shapeOf(f.ret, f.loc);
        vars[f.name] = mkCV(0, rs.width, rs.isSigned);
        auto savedScopes = scopes_;
        scopes_ = fe.scopes;
        envs_.push_back(&vars);
        ++callDepth_;
        bool returned = false;
        bool ok = f.body && execConst(*f.body, vars, returned, f.name);
        --callDepth_;
        envs_.pop_back();
        scopes_ = savedScopes;
        if (!ok) return std::nullopt;
        CV r = vars[f.name];
        return mkCV(extend(r, r.sgn), rs.width, rs.isSigned);
    }

    bool execConst(const Stmt& s, std::map<std::string, CV>& vars, bool& returned, const std::string& fname) {
        long budget = 1000000;
        return execConstRec(s, vars, returned, fname, budget);
    }

    bool execConstRec(const Stmt& s, std::map<std::string, CV>& vars, bool& returned,
                      const std::string& fname, long& budget) {
        if (--budget < 0 || returned) return budget >= 0;
        switch (s.kind) {
            case StmtKind::Empty:
                return true;
            case StmtKind::Block:
                for (const auto& c : s.body) {
                    if (!execConstRec(*c, vars, returned, fname, budget)) return false;
                    if (returned) return true;
                }
                return true;
            case StmtKind::DeclStmt:
                for (const auto& d : s.decls) {
                    CV v = mkCV(0, 32, true);
                    Shape sh = shapeOfDecl(d);
                    v = mkCV(0, sh.width, sh.isSigned);
                    if (d.init) {
                        auto iv = ce(*d.init);
                        if (!iv) return false;
                        v = mkCV(extend(*iv, iv->sgn), sh.width, sh.isSigned);
                    }
                    vars[d.name] = v;
                }
                return true;
            case StmtKind::Blocking: {
                if (s.lhs->kind != ExprKind::Ident) return false;
                auto it = vars.find(s.lhs->name);
                if (it == vars.end()) return false;
                auto v = ce(*s.rhs);
                if (!v) return false;
                it->second = mkCV(extend(*v, v->sgn), it->second.w, it->second.sgn);
                return true;
            }
            case StmtKind::If: {
                auto c = ce(*s.cond);
                if (!c) return false;
                if (c->v) return execConstRec(*s.thenStmt, vars, returned, fname, budget);
                if (s.elseStmt) return execConstRec(*s.elseStmt, vars, returned, fname, budget);
                return true;
            }
            case StmtKind::Case: {
                auto sub = ce(*s.cond);
                if (!sub) return false;
                const CaseItem* deflt = nullptr;
                for (const auto& it : s.items) {
                    if (it.isDefault) {
                        deflt = &it;
                        continue;
                    }
                    for (const auto& l : it.labels) {
                        auto lv = ce(*l);
                        if (!lv) return false;
                        if (lv->v == sub->v) return execConstRec(*it.body, vars, returned, fname, budget);
                    }
                }
                return deflt ? execConstRec(*deflt->body, vars, returned, fname, budget) : true;
            }
            case StmtKind::For: {
                if (s.init && !execConstRec(*s.init, vars, returned, fname, budget)) return false;
                for (;;) {
                    auto c = ce(*s.cond);
                    if (!c) return false;
                    if (!c->v) break;
                    if (!execConstRec(*s.thenStmt, vars, returned, fname, budget)) return false;
                    if (returned) return true;
                    if (s.step && !execConstRec(*s.step, vars, returned, fname, budget)) return false;
                }
                return true;
            }
            case StmtKind::While: {
                for (;;) {
                    auto c = ce(*s.cond);
                    if (!c) return false;
                    if (!c->v) break;
                    if (!execConstRec(*s.thenStmt, vars, returned, fname, budget)) return false;
                    if (returned) return true;
                }
                return true;
            }
            case StmtKind::Repeat: {
                auto c = ce(*s.cond);
                if (!c) return false;
                for (int64_t i = 0; i < c->v; ++i) {
                    if (!execConstRec(*s.thenStmt, vars, returned, fname, budget)) return false;
                    if (returned) return true;
                }
                return true;
            }
            case StmtKind::Return: {
                if (s.rhs) {
                    auto v = ce(*s.rhs);
                    if (!v) return false;
                    auto it = vars.find(fname);
                    if (it == vars.end()) return false;
                    it->second = mkCV(extend(*v, v->sgn), it->second.w, it->second.sgn);
                }
                returned = true;
                return true;
            }
            default:
                return false;
        }
    }

    // ================================================================================= signal declarations
    std::string wordName(const std::string& base, const std::vector<int64_t>& widx) {
        std::string n = base;
        for (int64_t i : widx) n += "[" + std::to_string(i) + "]";
        return n;
    }

    void enumerateWords(const std::vector<std::pair<int, int>>& ud, size_t dim, std::vector<int64_t>& cur,
                        const std::function<void(const std::vector<int64_t>&)>& fn) {
        if (dim == ud.size()) {
            fn(cur);
            return;
        }
        const int lo = std::min(ud[dim].first, ud[dim].second), hi = std::max(ud[dim].first, ud[dim].second);
        for (int i = lo; i <= hi; ++i) {
            cur.push_back(i);
            enumerateWords(ud, dim + 1, cur, fn);
            cur.pop_back();
        }
    }

    Decl flatDecl(const std::string& name, const Binding& b, const Decl& src) {
        Decl d;
        d.name = name;
        d.loc = src.loc;
        d.dir = src.dir;
        d.net = src.net;
        d.isSigned = b.shape.isSigned;
        d.isTemp = src.isTemp;
        if (!b.scalar) {
            d.msb = numInt(b.fmsb, src.loc);
            d.lsb = numInt(b.flsb, src.loc);
        }
        return d;
    }

    Binding& declareSignal(const Decl& d, const std::string& prefix, Scope& scope, bool emit = true) {
        Shape sh = shapeOfDecl(d);
        Binding nb;
        nb.k = Binding::K::Sig;
        nb.name = prefix + d.name;
        nb.shape = sh;
        if (sh.pdims.size() == 1 && !sh.st) {
            nb.fmsb = sh.pdims[0].first;
            nb.flsb = sh.pdims[0].second;
            nb.scalar = false;
        } else if (!sh.pdims.empty() || sh.width > 1) {
            nb.fmsb = sh.width - 1;
            nb.flsb = 0;
            nb.scalar = false;
        }
        auto ex = scope.names.find(d.name);
        const bool redeclared = ex != scope.names.end() && ex->second.k == Binding::K::Sig && prefix.empty();
        if (redeclared) {  // `output q; reg [3:0] q;` : the later declaration may add the type/range
            const bool hasType = d.msb || !d.typeName.empty() || d.isSigned;
            if (hasType) {
                Binding keep = nb;
                ex->second = keep;
            }
        } else {
            scope.names[d.name] = nb;
        }
        Binding& b = scope.names[d.name];
        if (emit) {
            if (!sh.udims.empty()) {
                if (d.dir != Direction::None)
                    err(d.loc, "array (memory) ports are not supported: '" + d.name + "'");
                int64_t words = 1;
                for (auto& u : sh.udims) words *= dimSize(u.first, u.second);
                if (words > kMaxElements) {
                    err(d.loc, "memory '" + d.name + "' is too large");
                    return b;
                }
                std::vector<int64_t> cur;
                enumerateWords(sh.udims, 0, cur, [&](const std::vector<int64_t>& w) {
                    out_->decls.push_back(flatDecl(wordName(nb.name, w), b, d));
                    sigWidth_[wordName(nb.name, w)] = sh.width;
                });
                if (d.init) err(d.loc, "initialisers on memories are not supported");
            } else {
                Decl fd = flatDecl(nb.name, b, d);
                if (d.init && design_.ignoreInitial && (d.net == NetKind::Reg || d.net == NetKind::Logic)) {
                    diag_.warning(d.loc, "initial value of '" + d.name +
                                             "' ignored: power-up values are not synthesised");
                } else if (d.init) {
                    fd.init = rxTop(*d.init, d.loc);
                }
                out_->decls.push_back(std::move(fd));
                sigWidth_[nb.name] = sh.width;
            }
        }
        return b;
    }

    std::string newTemp(const std::string& hint, const Shape& sh, SourceLoc loc, bool isSigned) {
        std::string name = hint + "$" + std::to_string(++tempCounter_);
        Decl d;
        d.name = name;
        d.loc = loc;
        d.net = NetKind::Logic;
        d.isTemp = true;
        d.isSigned = isSigned || sh.isSigned;
        if (sh.width > 1 || !sh.pdims.empty()) {
            d.msb = numInt(sh.width - 1, loc);
            d.lsb = numInt(0, loc);
        }
        out_->decls.push_back(std::move(d));
        sigWidth_[name] = sh.width;
        return name;
    }

    Binding bindTemp(Scope& scope, const std::string& local, const std::string& flat, const Shape& sh) {
        Binding b;
        b.k = Binding::K::Sig;
        b.name = flat;
        b.shape = sh;
        b.shape.udims.clear();
        if (sh.width > 1 || !sh.pdims.empty()) {
            b.fmsb = sh.width - 1;
            b.flsb = 0;
            b.scalar = false;
        }
        scope.names[local] = b;
        return b;
    }

    // ================================================================================= expressions
    // Evaluates `e` for use at module level (continuous assignments, instance connections, initialisers).
    // Statements produced by inlined function calls go to a combinational always block.
    ExprPtr rxTop(const Expr& e, SourceLoc loc) {
        std::vector<StmtPtr> pre;
        auto* saved = pre_;
        pre_ = &pre;
        ExprPtr r = rx(e);
        pre_ = saved;
        flushPre(pre, loc);
        return r;
    }

    void flushPre(std::vector<StmtPtr>& pre, SourceLoc loc) {
        if (pre.empty()) return;
        AlwaysBlock ab;
        ab.loc = loc;
        ab.star = true;
        ab.kind = AlwaysKind::Plain;
        ab.body = blockS(std::move(pre), loc);
        out_->always.push_back(std::move(ab));
    }

    bool wildOk_ = false;

    ExprPtr rx(const Expr& e) {
        switch (e.kind) {
            case ExprKind::Number: {
                if (e.xzMask && !wildOk_ && design_.xAsZero) {
                    diag_.warning(e.loc, "x/z bits resolved to 0 (--x-as-zero)");
                    ExprPtr z = clone(e);
                    z->value &= ~e.xzMask;
                    z->xzMask = 0;
                    return z;
                }
                if (e.xzMask && !wildOk_)
                    err(e.loc,
                        "X/Z/? values in literals are not supported (CoreFlow synthesises 2-state logic); "
                        "they are accepted only in case labels, '==?' and 'inside'");
                return clone(e);
            }
            case ExprKind::Ident: {
                Binding* b = lookup(e.name);
                if (!b) return clone(e);  // undeclared: the elaborator reports it
                if (b->k == Binding::K::Const) return numCV(b->cv, e.loc);
                if (b->k == Binding::K::Type) {
                    err(e.loc, "type '" + e.name + "' used as a value");
                    return numInt(0, e.loc);
                }
                if (!b->shape.udims.empty()) {
                    err(e.loc, "memory '" + e.name + "' must be indexed");
                    return numInt(0, e.loc);
                }
                return ident(b->name, e.loc);
            }
            case ExprKind::Index:
            case ExprKind::RangeSel:
            case ExprKind::PlusSel:
            case ExprKind::Member:
                return rxSelect(e);
            case ExprKind::Unary:
            case ExprKind::Ternary:
            case ExprKind::Concat: {
                auto r = mkE(e.kind, e.loc);
                r->uop = e.uop;
                for (const auto& o : e.ops) r->ops.push_back(rx(*o));
                return r;
            }
            case ExprKind::Replicate: {
                auto r = mkE(e.kind, e.loc);
                r->ops.push_back(rx(*e.ops[0]));
                r->ops.push_back(rx(*e.ops[1]));
                return r;
            }
            case ExprKind::Binary: {
                auto r = mkE(ExprKind::Binary, e.loc);
                r->bop = e.bop;
                r->ops.push_back(rx(*e.ops[0]));
                const bool wild = e.bop == BinaryOp::WildEq || e.bop == BinaryOp::WildNeq;
                const bool saved = wildOk_;
                if (wild) wildOk_ = true;
                r->ops.push_back(rx(*e.ops[1]));
                wildOk_ = saved;
                return r;
            }
            case ExprKind::Cast: {
                auto r = clone(e);
                r->ops.clear();
                r->ops.push_back(rx(*e.ops[0]));
                return r;
            }
            case ExprKind::Call:
                return rxCall(e);
            case ExprKind::TypeCast:
                return rxTypeCast(e);
            case ExprKind::Inside:
                return rxInside(e);
            case ExprKind::Pattern:
                err(e.loc,
                    "an assignment pattern ('{...}) is only allowed as the right-hand side of an assignment "
                    "to a struct or packed array");
                return numInt(0, e.loc);
            case ExprKind::InsideRange:
                err(e.loc, "a range is only allowed inside an 'inside' set");
                return numInt(0, e.loc);
            case ExprKind::BitSelect:
            case ExprKind::PartSelect:
                return clone(e);
        }
        return clone(e);
    }

    ExprPtr rxTypeCast(const Expr& e) {
        const SourceLoc loc = e.loc;
        if (e.name.empty()) {  // size'(x)
            auto n = ce(*e.ops[0]);
            if (!n || n->v <= 0 || n->v > 4096) {
                err(loc, "the size of a cast must be a positive constant expression");
                return numInt(0, loc);
            }
            return castTo(rx(*e.ops[1]), static_cast<int>(n->v), 0, loc);
        }
        if (e.name == "signed") return castTo(rx(*e.ops[0]), 0, 1, loc);
        if (e.name == "unsigned") return castTo(rx(*e.ops[0]), 0, 2, loc);
        int w = 0;
        bool s = false;
        if (typeKwInfo(e.name, w, s)) return castTo(rx(*e.ops[0]), w, s ? 1 : 2, loc);
        Binding* b = lookup(e.name);
        if (b && b->k == Binding::K::Type)
            return castTo(rx(*e.ops[0]), b->shape.width, b->shape.isSigned ? 1 : 2, loc);
        if (b && b->k == Binding::K::Const && b->cv.v > 0 && b->cv.v <= 4096)
            return castTo(rx(*e.ops[0]), static_cast<int>(b->cv.v), 0, loc);
        err(loc, "unknown type or size '" + e.name + "' in cast");
        return numInt(0, loc);
    }

    ExprPtr rxInside(const Expr& e) {
        const SourceLoc loc = e.loc;
        ExprPtr subject = rx(*e.ops[0]);
        ExprPtr acc;
        for (size_t i = 1; i < e.ops.size(); ++i) {
            ExprPtr t = insideTest(*subject, *e.ops[i], loc);
            acc = acc ? bin(BinaryOp::LogicOr, std::move(acc), std::move(t), loc) : std::move(t);
        }
        return acc ? std::move(acc) : numInt(0, loc);
    }

    ExprPtr insideTest(const Expr& subject, const Expr& item, SourceLoc loc) {
        if (item.kind == ExprKind::InsideRange) {
            ExprPtr lo = rx(*item.ops[0]), hi = rx(*item.ops[1]);
            return bin(BinaryOp::LogicAnd, bin(BinaryOp::Ge, clone(subject), std::move(lo), loc),
                       bin(BinaryOp::Le, clone(subject), std::move(hi), loc), loc);
        }
        const bool saved = wildOk_;
        wildOk_ = true;
        ExprPtr v = rx(item);
        wildOk_ = saved;
        const bool wild = v->kind == ExprKind::Number && v->xzMask != 0;
        return bin(wild ? BinaryOp::WildEq : BinaryOp::Eq, clone(subject), std::move(v), loc);
    }

    // ---- self-determined width of a core expression (needed by a few system functions)
    int widthOf(const Expr& e) {
        switch (e.kind) {
            case ExprKind::Number:
                return e.fill ? 1 : (e.width ? e.width : 32);
            case ExprKind::Ident: {
                auto it = sigWidth_.find(e.name);
                return it == sigWidth_.end() ? 32 : it->second;
            }
            case ExprKind::BitSelect:
                return 1;
            case ExprKind::PartSelect: {
                auto h = ce(*e.ops[0]), l = ce(*e.ops[1]);
                return h && l ? static_cast<int>(std::abs(h->v - l->v)) + 1 : 1;
            }
            case ExprKind::Unary:
                return (e.uop == UnaryOp::Plus || e.uop == UnaryOp::Minus || e.uop == UnaryOp::BitNot)
                           ? widthOf(*e.ops[0])
                           : 1;
            case ExprKind::Binary:
                switch (e.bop) {
                    case BinaryOp::Eq:
                    case BinaryOp::Neq:
                    case BinaryOp::CaseEq:
                    case BinaryOp::CaseNeq:
                    case BinaryOp::Lt:
                    case BinaryOp::Le:
                    case BinaryOp::Gt:
                    case BinaryOp::Ge:
                    case BinaryOp::LogicAnd:
                    case BinaryOp::LogicOr:
                    case BinaryOp::WildEq:
                    case BinaryOp::WildNeq:
                        return 1;
                    case BinaryOp::Shl:
                    case BinaryOp::Shr:
                    case BinaryOp::Ashl:
                    case BinaryOp::Ashr:
                    case BinaryOp::Pow:
                        return widthOf(*e.ops[0]);
                    default:
                        return std::max(widthOf(*e.ops[0]), widthOf(*e.ops[1]));
                }
            case ExprKind::Ternary:
                return std::max(widthOf(*e.ops[1]), widthOf(*e.ops[2]));
            case ExprKind::Concat: {
                int w = 0;
                for (const auto& o : e.ops) w += widthOf(*o);
                return w;
            }
            case ExprKind::Replicate: {
                auto n = ce(*e.ops[0]);
                return (n ? static_cast<int>(n->v) : 1) * widthOf(*e.ops[1]);
            }
            case ExprKind::Cast:
                return e.castWidth ? e.castWidth : widthOf(*e.ops[0]);
            default:
                return 32;
        }
    }

    ExprPtr rxCall(const Expr& e) {
        const std::string& n = e.name;
        const SourceLoc loc = e.loc;
        if (!n.empty() && n[0] == '$') {
            if (n == "$signed" || n == "$unsigned") {
                if (e.ops.size() != 1) {
                    err(loc, "'" + n + "' takes one argument");
                    return numInt(0, loc);
                }
                return castTo(rx(*e.ops[0]), 0, n == "$signed" ? 1 : 2, loc);
            }
            if (n == "$countones" || n == "$onehot" || n == "$onehot0") {
                if (e.ops.size() != 1) {
                    err(loc, "'" + n + "' takes one argument");
                    return numInt(0, loc);
                }
                ExprPtr x = rx(*e.ops[0]);
                const int w = widthOf(*x);
                ExprPtr sum;
                for (int k = 0; k < w; ++k) {
                    ExprPtr bit = bin(BinaryOp::BitAnd, bin(BinaryOp::Shr, clone(*x), numInt(k, loc), loc),
                                      numInt(1, loc), loc);
                    sum = sum ? bin(BinaryOp::Add, std::move(sum), std::move(bit), loc) : std::move(bit);
                }
                if (!sum) sum = numInt(0, loc);
                if (n == "$countones") return sum;
                return bin(n == "$onehot" ? BinaryOp::Eq : BinaryOp::Le, std::move(sum), numInt(1, loc), loc);
            }
            if (n == "$isunknown") return numInt(0, loc);
            if (auto v = ce(e)) return numCV(*v, loc);
            err(loc, "system function '" + n + "' is not supported here (or its argument is not constant)");
            return numInt(0, loc);
        }
        const FuncEntry* fe = lookupFunc(n);
        if (!fe) {
            err(loc, "call to undefined function '" + n + "'");
            return numInt(0, loc);
        }
        if (fe->fn->isTask) {
            err(loc, "'" + n + "' is a task and cannot be used in an expression");
            return numInt(0, loc);
        }
        return inlineFunction(*fe, e);
    }

    // ================================================================================= selects
    void collectChain(const Expr& e, std::vector<const Expr*>& steps, const Expr*& root) {
        const Expr* p = &e;
        while ((p->kind == ExprKind::Index || p->kind == ExprKind::RangeSel || p->kind == ExprKind::PlusSel ||
                p->kind == ExprKind::Member) &&
               !p->ops.empty()) {
            steps.push_back(p);
            p = p->ops[0].get();
        }
        root = p;
        std::reverse(steps.begin(), steps.end());
    }

    View initialView(const Binding& b) {
        View v;
        v.width = b.shape.width;
        v.pdims = b.shape.pdims;
        v.st = b.shape.st;
        v.isSigned = b.shape.isSigned;
        return v;
    }

    bool nextDim(const Binding& b, const View& v, DimInfo& d, SourceLoc loc) {
        if (v.widx.size() < b.shape.udims.size()) {
            d.unpacked = true;
            d.msb = b.shape.udims[v.widx.size()].first;
            d.lsb = b.shape.udims[v.widx.size()].second;
            return true;
        }
        d.unpacked = false;
        if (!v.pdims.empty()) {
            d.msb = v.pdims[0].first;
            d.lsb = v.pdims[0].second;
            d.elemWidth = v.width / dimSize(d.msb, d.lsb);
            return true;
        }
        if (v.width == 1 && !v.st) {  // a scalar may be indexed with [0]
            d.pseudo = true;
            d.msb = d.lsb = 0;
            d.elemWidth = 1;
            return true;
        }
        err(loc, "cannot index into this value");
        return false;
    }

    bool applyIndex(const Binding& b, View& v, const DimInfo& d, int64_t idx, SourceLoc loc,
                    const std::string& what) {
        (void)b;
        if (!dimHas(d.msb, d.lsb, idx)) {
            err(loc, "index " + std::to_string(idx) + " is out of range for '" + what + "'");
            return false;
        }
        if (d.unpacked) {
            v.widx.push_back(idx);
            return true;
        }
        v.off += dimPos(d.msb, d.lsb, idx) * d.elemWidth;
        v.width = d.elemWidth;
        if (!d.pseudo) v.pdims.erase(v.pdims.begin());
        v.isSigned = false;
        return true;
    }

    bool applyMember(View& v, const Expr& st) {
        if (!v.st || !v.pdims.empty()) {
            err(st.loc, "'." + st.name + "' is applied to a value that is not a packed struct");
            return false;
        }
        for (const auto& f : v.st->fields)
            if (f.name == st.name) {
                v.off += f.offset;
                v.width = f.width;
                v.pdims = f.shape->pdims;
                v.st = f.shape->st;
                v.isSigned = f.shape->isSigned;
                return true;
            }
        err(st.loc, "the struct has no member '" + st.name + "'");
        return false;
    }

    // Applies a constant part-select [m:l] / [s +: w] to the current packed view.
    bool applyRange(View& v, const DimInfo& d, int64_t m, int64_t l, SourceLoc loc, const std::string& what) {
        if (d.unpacked) {
            err(loc, "part-selects of unpacked arrays are not supported ('" + what + "')");
            return false;
        }
        if (!dimHas(d.msb, d.lsb, m) || !dimHas(d.msb, d.lsb, l)) {
            err(loc, "part-select is out of range for '" + what + "'");
            return false;
        }
        const bool desc = d.msb >= d.lsb;
        if (m != l && (m > l) != desc) {
            err(loc, "part-select direction does not match the declaration of '" + what + "'");
            return false;
        }
        const int pm = dimPos(d.msb, d.lsb, m), pl = dimPos(d.msb, d.lsb, l);
        const int lowPos = std::min(pm, pl), count = std::abs(pm - pl) + 1;
        v.off += lowPos * d.elemWidth;
        v.width = count * d.elemWidth;
        if (!d.pseudo && !v.pdims.empty()) v.pdims[0] = {static_cast<int>(m), static_cast<int>(l)};
        v.isSigned = false;
        return true;
    }

    std::vector<int64_t> dimValues(int msb, int lsb) {
        std::vector<int64_t> r;
        for (int i = std::min(msb, lsb); i <= std::max(msb, lsb); ++i) r.push_back(i);
        return r;
    }

    ExprPtr emitStatic(const Binding& b, const View& v, SourceLoc loc) {
        if (v.widx.size() < b.shape.udims.size()) {
            err(loc, "memory '" + b.name + "' must be indexed in every unpacked dimension");
            return numInt(0, loc);
        }
        const std::string nm = b.shape.udims.empty() ? b.name : wordName(b.name, v.widx);
        const int full = b.shape.width;
        auto idxOf = [&](int o) { return b.fmsb >= b.flsb ? b.flsb + o : b.flsb - o; };
        ExprPtr r;
        if (v.off == 0 && v.width == full) {
            r = ident(nm, loc);
        } else if (v.width == 1) {
            r = mkE(ExprKind::BitSelect, loc);
            r->name = nm;
            r->ops.push_back(numInt(idxOf(v.off), loc));
        } else {
            r = mkE(ExprKind::PartSelect, loc);
            r->name = nm;
            r->ops.push_back(numInt(idxOf(v.off + v.width - 1), loc));
            r->ops.push_back(numInt(idxOf(v.off), loc));
        }
        const bool whole = v.off == 0 && v.width == full;
        if (!whole && v.isSigned) r = castTo(std::move(r), 0, 1, loc);
        return r;
    }

    /// Resolves a chain without dynamic indices; false (without reporting) when a dynamic index is present.
    bool staticView(const Expr& e, Binding*& b, View& v) {
        std::vector<const Expr*> steps;
        const Expr* root = nullptr;
        collectChain(e, steps, root);
        if (root->kind != ExprKind::Ident) return false;
        b = lookup(root->name);
        if (!b || b->k != Binding::K::Sig) return false;
        v = initialView(*b);
        for (const Expr* st : steps) {
            if (st->kind == ExprKind::Member) {
                if (!applyMember(v, *st)) return false;
                continue;
            }
            DimInfo d;
            if (!nextDim(*b, v, d, st->loc)) return false;
            if (st->kind == ExprKind::Index) {
                auto i = ce(*st->ops[1]);
                if (!i || !applyIndex(*b, v, d, i->v, st->loc, root->name)) return false;
            } else if (st->kind == ExprKind::RangeSel) {
                auto m = ce(*st->ops[1]), l = ce(*st->ops[2]);
                if (!m || !l || !applyRange(v, d, m->v, l->v, st->loc, root->name)) return false;
            } else {
                auto s = ce(*st->ops[1]), w = ce(*st->ops[2]);
                if (!s || !w || w->v <= 0) return false;
                int64_t a, bb;
                plusBounds(d, s->v, w->v, st->down, a, bb);
                if (!applyRange(v, d, a, bb, st->loc, root->name)) return false;
            }
        }
        return true;
    }

    void plusBounds(const DimInfo& d, int64_t start, int64_t width, bool down, int64_t& hi, int64_t& lo) {
        // returns the (msb-side, lsb-side) declared indices of the selected slice
        const bool desc = d.msb >= d.lsb;
        if (desc) {
            if (!down) {
                lo = start;
                hi = start + width - 1;
            } else {
                hi = start;
                lo = start - width + 1;
            }
        } else {  // ascending: the first element is the most significant
            if (!down) {
                hi = start;
                lo = start + width - 1;
            } else {
                lo = start;
                hi = start - width + 1;
            }
        }
    }

    ExprPtr rxSelect(const Expr& e) {
        std::vector<const Expr*> steps;
        const Expr* root = nullptr;
        collectChain(e, steps, root);
        if (root->kind != ExprKind::Ident) {
            err(e.loc, "a select can only be applied to a signal, parameter or struct member");
            return numInt(0, e.loc);
        }
        Binding* b = lookup(root->name);
        if (!b) return clone(*root);  // undeclared signal: reported by the elaborator
        if (b->k == Binding::K::Const) {
            if (auto v = ce(e)) return numCV(*v, e.loc);
            err(e.loc, "cannot select from the constant '" + root->name + "' here");
            return numInt(0, e.loc);
        }
        if (b->k != Binding::K::Sig) {
            err(e.loc, "'" + root->name + "' is not a signal");
            return numInt(0, e.loc);
        }
        return readSteps(*b, initialView(*b), steps, 0, root->name, e.loc);
    }

    ExprPtr readSteps(const Binding& b, View v, const std::vector<const Expr*>& steps, size_t i,
                      const std::string& what, SourceLoc loc) {
        if (i == steps.size()) return emitStatic(b, v, loc);
        const Expr& st = *steps[i];
        if (st.kind == ExprKind::Member) {
            if (!applyMember(v, st)) return numInt(0, loc);
            return readSteps(b, v, steps, i + 1, what, loc);
        }
        DimInfo d;
        if (!nextDim(b, v, d, st.loc)) return numInt(0, loc);
        if (st.kind == ExprKind::Index) {
            if (auto idx = ce(*st.ops[1])) {
                if (!applyIndex(b, v, d, idx->v, st.loc, what)) return numInt(0, loc);
                return readSteps(b, v, steps, i + 1, what, loc);
            }
            ExprPtr sel = rx(*st.ops[1]);
            return dynRead(d, *sel, loc, [&](int64_t j) {
                View vv = v;
                if (!applyIndex(b, vv, d, j, st.loc, what)) return numInt(0, loc);
                return readSteps(b, vv, steps, i + 1, what, loc);
            });
        }
        if (st.kind == ExprKind::RangeSel) {
            auto m = ce(*st.ops[1]), l = ce(*st.ops[2]);
            if (!m || !l) {
                err(st.loc,
                    "part-select bounds must be constant expressions (use '+:' / '-:' for variable "
                    "positions)");
                return numInt(0, loc);
            }
            if (!applyRange(v, d, m->v, l->v, st.loc, what)) return numInt(0, loc);
            return readSteps(b, v, steps, i + 1, what, loc);
        }
        // PlusSel
        auto w = ce(*st.ops[2]);
        if (!w || w->v <= 0) {
            err(st.loc, "the width of an indexed part-select must be a positive constant");
            return numInt(0, loc);
        }
        if (auto s = ce(*st.ops[1])) {
            int64_t hi, lo;
            plusBounds(d, s->v, w->v, st.down, hi, lo);
            if (!applyRange(v, d, hi, lo, st.loc, what)) return numInt(0, loc);
            return readSteps(b, v, steps, i + 1, what, loc);
        }
        ExprPtr sel = rx(*st.ops[1]);
        std::vector<int64_t> starts;
        for (int64_t s : dimValues(d.msb, d.lsb)) {
            int64_t hi, lo;
            plusBounds(d, s, w->v, st.down, hi, lo);
            if (dimHas(d.msb, d.lsb, hi) && dimHas(d.msb, d.lsb, lo)) starts.push_back(s);
        }
        if (starts.empty()) {
            err(st.loc, "indexed part-select is wider than '" + what + "'");
            return numInt(0, loc);
        }
        return dynChainRead(starts, *sel, loc, [&](int64_t s) {
            View vv = v;
            int64_t hi, lo;
            plusBounds(d, s, w->v, st.down, hi, lo);
            if (!applyRange(vv, d, hi, lo, st.loc, what)) return numInt(0, loc);
            return readSteps(b, vv, steps, i + 1, what, loc);
        });
    }

    ExprPtr dynRead(const DimInfo& d, const Expr& sel, SourceLoc loc,
                    const std::function<ExprPtr(int64_t)>& leaf) {
        return dynChainRead(dimValues(d.msb, d.lsb), sel, loc, leaf);
    }

    // value = (sel == v0) ? leaf(v0) : (sel == v1) ? leaf(v1) : ... : leaf(last)   (the last element is the
    // default)
    ExprPtr dynChainRead(const std::vector<int64_t>& vals, const Expr& sel, SourceLoc loc,
                         const std::function<ExprPtr(int64_t)>& leaf) {
        if (vals.size() > static_cast<size_t>(kMaxElements)) {
            err(loc, "variable index selects among too many elements");
            return numInt(0, loc);
        }
        ExprPtr acc = leaf(vals.back());
        for (size_t k = vals.size() - 1; k-- > 0;) {
            ExprPtr cond = bin(BinaryOp::Eq, clone(sel), numInt(vals[k], loc), loc);
            acc = tern(std::move(cond), leaf(vals[k]), std::move(acc), loc);
        }
        return acc;
    }

    // ---- assignment targets
    using Maker = std::function<StmtPtr(ExprPtr)>;

    /// Static lvalue expression (no variable indices) or nullptr after reporting an error.
    ExprPtr lvalueStatic(const Expr& e) {
        if (e.kind == ExprKind::Concat) {
            auto c = mkE(ExprKind::Concat, e.loc);
            for (const auto& o : e.ops) {
                ExprPtr x = lvalueStatic(*o);
                if (!x) return nullptr;
                c->ops.push_back(std::move(x));
            }
            return c;
        }
        Binding* b = nullptr;
        View v;
        if (e.kind == ExprKind::Ident) {
            b = lookup(e.name);
            if (!b) return clone(e);
            if (b->k != Binding::K::Sig) {
                err(e.loc, "'" + e.name + "' cannot be assigned");
                return nullptr;
            }
            v = initialView(*b);
            return emitStatic(*b, v, e.loc);
        }
        std::vector<const Expr*> steps;
        const Expr* root = nullptr;
        collectChain(e, steps, root);
        if (root->kind == ExprKind::Ident && !lookup(root->name)) return clone(*root);
        if (!staticView(e, b, v)) {
            if (!diag_.hasErrors()) err(e.loc, "a variable index is not allowed in this assignment target");
            return nullptr;
        }
        return emitStatic(*b, v, e.loc);
    }

    /// Builds the statement(s) that write through `lhs`, expanding variable indices into if-chains.
    StmtPtr lowerWrite(const Expr& lhs, const Maker& mk) {
        if (lhs.kind == ExprKind::Ident || lhs.kind == ExprKind::Concat) {
            ExprPtr x = lvalueStatic(lhs);
            return x ? mk(std::move(x)) : nullptr;
        }
        std::vector<const Expr*> steps;
        const Expr* root = nullptr;
        collectChain(lhs, steps, root);
        if (root->kind != ExprKind::Ident) {
            err(lhs.loc, "invalid assignment target");
            return nullptr;
        }
        Binding* b = lookup(root->name);
        if (!b) {
            ExprPtr x = rxSelectUndeclared(lhs, *root);
            return mk(std::move(x));
        }
        if (b->k != Binding::K::Sig) {
            err(lhs.loc, "'" + root->name + "' cannot be assigned");
            return nullptr;
        }
        return writeSteps(*b, initialView(*b), steps, 0, root->name, lhs.loc, mk);
    }

    ExprPtr rxSelectUndeclared(const Expr&, const Expr& root) { return clone(root); }

    StmtPtr writeSteps(const Binding& b, View v, const std::vector<const Expr*>& steps, size_t i,
                       const std::string& what, SourceLoc loc, const Maker& mk) {
        if (i == steps.size()) return mk(emitStatic(b, v, loc));
        const Expr& st = *steps[i];
        if (st.kind == ExprKind::Member) {
            if (!applyMember(v, st)) return nullptr;
            return writeSteps(b, v, steps, i + 1, what, loc, mk);
        }
        DimInfo d;
        if (!nextDim(b, v, d, st.loc)) return nullptr;
        if (st.kind == ExprKind::Index) {
            if (auto idx = ce(*st.ops[1])) {
                if (!applyIndex(b, v, d, idx->v, st.loc, what)) return nullptr;
                return writeSteps(b, v, steps, i + 1, what, loc, mk);
            }
            ExprPtr sel = rx(*st.ops[1]);
            return dynWrite(dimValues(d.msb, d.lsb), *sel, loc, [&](int64_t j) -> StmtPtr {
                View vv = v;
                if (!applyIndex(b, vv, d, j, st.loc, what)) return nullptr;
                return writeSteps(b, vv, steps, i + 1, what, loc, mk);
            });
        }
        if (st.kind == ExprKind::RangeSel) {
            auto m = ce(*st.ops[1]), l = ce(*st.ops[2]);
            if (!m || !l) {
                err(st.loc,
                    "part-select bounds must be constant expressions (use '+:' / '-:' for variable "
                    "positions)");
                return nullptr;
            }
            if (!applyRange(v, d, m->v, l->v, st.loc, what)) return nullptr;
            return writeSteps(b, v, steps, i + 1, what, loc, mk);
        }
        auto w = ce(*st.ops[2]);
        if (!w || w->v <= 0) {
            err(st.loc, "the width of an indexed part-select must be a positive constant");
            return nullptr;
        }
        if (auto s = ce(*st.ops[1])) {
            int64_t hi, lo;
            plusBounds(d, s->v, w->v, st.down, hi, lo);
            if (!applyRange(v, d, hi, lo, st.loc, what)) return nullptr;
            return writeSteps(b, v, steps, i + 1, what, loc, mk);
        }
        ExprPtr sel = rx(*st.ops[1]);
        std::vector<int64_t> starts;
        for (int64_t s : dimValues(d.msb, d.lsb)) {
            int64_t hi, lo;
            plusBounds(d, s, w->v, st.down, hi, lo);
            if (dimHas(d.msb, d.lsb, hi) && dimHas(d.msb, d.lsb, lo)) starts.push_back(s);
        }
        return dynWrite(starts, *sel, loc, [&](int64_t s) -> StmtPtr {
            View vv = v;
            int64_t hi, lo;
            plusBounds(d, s, w->v, st.down, hi, lo);
            if (!applyRange(vv, d, hi, lo, st.loc, what)) return nullptr;
            return writeSteps(b, vv, steps, i + 1, what, loc, mk);
        });
    }

    StmtPtr dynWrite(const std::vector<int64_t>& vals, const Expr& sel, SourceLoc loc,
                     const std::function<StmtPtr(int64_t)>& leaf) {
        if (vals.size() > static_cast<size_t>(kMaxElements)) {
            err(loc, "variable index selects among too many elements");
            return nullptr;
        }
        StmtPtr acc;
        for (size_t k = vals.size(); k-- > 0;) {
            StmtPtr body = leaf(vals[k]);
            if (!body) continue;
            ExprPtr cond = bin(BinaryOp::Eq, clone(sel), numInt(vals[k], loc), loc);
            acc = ifS(std::move(cond), std::move(body), std::move(acc), loc);
        }
        return acc;
    }

    // ---- target shape for assignment patterns
    bool targetShape(const Expr& lhs, Shape& out) {
        Binding* b = nullptr;
        View v;
        if (lhs.kind == ExprKind::Ident) {
            b = lookup(lhs.name);
            if (!b || b->k != Binding::K::Sig) return false;
            out = b->shape;
            return true;
        }
        if (!staticView(lhs, b, v)) return false;
        out = Shape{};
        out.width = v.width;
        out.pdims = v.pdims;
        out.st = v.st;
        out.isSigned = v.isSigned;
        return true;
    }

    ExprPtr rxPattern(const Expr& p, const Shape& target) {
        const SourceLoc loc = p.loc;
        auto fieldValue = [&](const Expr& val, int width) -> ExprPtr {
            if (val.kind == ExprKind::Number && val.fill) {
                auto n = clone(val);
                n->width = width;
                return n;
            }
            if (val.kind == ExprKind::Pattern) {
                err(val.loc, "nested assignment patterns are not supported");
                return numInt(0, loc);
            }
            return castTo(rx(val), width, 0, loc);
        };
        if (target.st && target.pdims.empty()) {
            const StructInfo& si = *target.st;
            if (si.isUnion) {
                err(loc, "assignment patterns for unions are not supported");
                return numInt(0, loc);
            }
            const Expr* deflt = nullptr;
            std::vector<const Expr*> given(si.fields.size(), nullptr);
            for (size_t i = 0; i < p.ops.size(); ++i) {
                const std::string& key = p.keys[i];
                if (key == "default") {
                    deflt = p.ops[i].get();
                } else if (key.empty()) {
                    if (i >= si.fields.size()) {
                        err(loc, "too many values in the assignment pattern");
                        return numInt(0, loc);
                    }
                    given[i] = p.ops[i].get();
                } else {
                    bool found = false;
                    for (size_t f = 0; f < si.fields.size(); ++f)
                        if (si.fields[f].name == key) {
                            given[f] = p.ops[i].get();
                            found = true;
                        }
                    if (!found) {
                        err(loc, "the struct has no member '" + key + "'");
                        return numInt(0, loc);
                    }
                }
            }
            auto cat = mkE(ExprKind::Concat, loc);
            for (size_t f = 0; f < si.fields.size(); ++f) {
                const Expr* val = given[f] ? given[f] : deflt;
                if (!val) {
                    err(loc, "the assignment pattern does not set member '" + si.fields[f].name + "'");
                    return numInt(0, loc);
                }
                cat->ops.push_back(fieldValue(*val, si.fields[f].width));
            }
            return cat;
        }
        if (!target.pdims.empty()) {  // packed array: first value = leftmost element
            const int n = dimSize(target.pdims[0].first, target.pdims[0].second);
            const int ew = target.width / n;
            const Expr* deflt = nullptr;
            std::vector<const Expr*> given(static_cast<size_t>(n), nullptr);
            for (size_t i = 0; i < p.ops.size(); ++i) {
                if (p.keys[i] == "default") {
                    deflt = p.ops[i].get();
                } else if (p.keys[i].empty()) {
                    if (i >= static_cast<size_t>(n)) {
                        err(loc, "too many values in the assignment pattern");
                        return numInt(0, loc);
                    }
                    given[i] = p.ops[i].get();
                } else {
                    err(loc, "indexed keys in assignment patterns are not supported");
                    return numInt(0, loc);
                }
            }
            auto cat = mkE(ExprKind::Concat, loc);
            for (int k = 0; k < n; ++k) {
                const Expr* val = given[static_cast<size_t>(k)] ? given[static_cast<size_t>(k)] : deflt;
                if (!val) {
                    err(loc, "the assignment pattern does not cover every array element");
                    return numInt(0, loc);
                }
                cat->ops.push_back(fieldValue(*val, ew));
            }
            return cat;
        }
        err(loc, "an assignment pattern needs a struct or packed array target");
        return numInt(0, loc);
    }

    // ================================================================================= statements
    struct Frame {             // inlined function / task activation
        std::string doneFlag;  // return flag (created on first use)
        std::string retVar;
        const Function* fn = nullptr;
        bool usedDone = false;
    };
    struct LoopFlow {
        std::string brk, cont;
    };

    std::string flagTemp(const std::string& hint, SourceLoc loc) {
        Shape sh;
        return newTemp(hint, sh, loc, false);
    }

    void markDirty(const std::string& f) {
        ++raised_;
        if (std::find(dirty_.begin(), dirty_.end(), f) == dirty_.end()) dirty_.push_back(f);
    }

    ExprPtr noFlags(SourceLoc loc) {
        ExprPtr any;
        for (const auto& f : dirty_) {
            ExprPtr id = ident(f, loc);
            any = any ? bin(BinaryOp::BitOr, std::move(any), std::move(id), loc) : std::move(id);
        }
        return any ? un(UnaryOp::LogicNot, std::move(any), loc) : numInt(1, loc);
    }

    void lowerSeq(const std::vector<StmtPtr>& list, size_t idx, std::vector<StmtPtr>& out) {
        for (size_t i = idx; i < list.size(); ++i) {
            const size_t before = raised_;
            lowerStmt(*list[i], out);
            if (raised_ > before && i + 1 < list.size()) {  // a flag may have been raised: guard the rest
                std::vector<StmtPtr> rest;
                lowerSeq(list, i + 1, rest);
                if (!rest.empty()) {
                    // the guard excludes the flags raised so far
                    out.push_back(ifS(noFlags(list[i]->loc), blockS(std::move(rest), list[i]->loc), nullptr,
                                      list[i]->loc));
                }
                return;
            }
        }
    }

    void lowerStmt(const Stmt& s, std::vector<StmtPtr>& out) {
        switch (s.kind) {
            case StmtKind::Empty:
                return;
            case StmtKind::Block: {
                auto sc = newScope();
                scopes_.push_back(sc);
                std::vector<StmtPtr> body;
                lowerSeq(s.body, 0, body);
                scopes_.pop_back();
                out.push_back(blockS(std::move(body), s.loc));
                return;
            }
            case StmtKind::Blocking:
            case StmtKind::NonBlocking:
                lowerAssign(s, out);
                return;
            case StmtKind::If: {
                if (auto k = ce(
                        *s.cond)) {  // constant condition (e.g. after unrolling): only the live branch exists
                    if (k->v)
                        lowerStmt(*s.thenStmt, out);
                    else if (s.elseStmt)
                        lowerStmt(*s.elseStmt, out);
                    return;
                }
                std::vector<StmtPtr> pre;
                ExprPtr cond = withPre(pre, [&] { return rx(*s.cond); });
                takeAll(pre, out);
                std::vector<StmtPtr> t, e;
                lowerStmt(*s.thenStmt, t);
                if (s.elseStmt) lowerStmt(*s.elseStmt, e);
                out.push_back(ifS(std::move(cond), packStmt(std::move(t), s.loc),
                                  s.elseStmt ? packStmt(std::move(e), s.loc) : nullptr, s.loc));
                return;
            }
            case StmtKind::Case:
                lowerCase(s, out);
                return;
            case StmtKind::For:
                lowerFor(s, out);
                return;
            case StmtKind::While:
                err(s.loc, "'while' loops are not supported; use a 'for' loop with constant bounds");
                return;
            case StmtKind::Repeat:
                lowerRepeat(s, out);
                return;
            case StmtKind::Foreach:
                lowerForeach(s, out);
                return;
            case StmtKind::Call:
                lowerTaskCall(s, out);
                return;
            case StmtKind::DeclStmt:
                lowerDecl(s, out);
                return;
            case StmtKind::Return:
                lowerReturn(s, out);
                return;
            case StmtKind::Break:
            case StmtKind::Continue:
                lowerBreakContinue(s, out);
                return;
        }
    }

    static void takeAll(std::vector<StmtPtr>& from, std::vector<StmtPtr>& to) {
        for (auto& x : from) to.push_back(std::move(x));
        from.clear();
    }

    StmtPtr packStmt(std::vector<StmtPtr> v, SourceLoc loc) {
        if (v.size() == 1) return std::move(v[0]);
        return blockS(std::move(v), loc);
    }

    template <typename F>
    auto withPre(std::vector<StmtPtr>& pre, F&& f) -> decltype(f()) {
        auto* saved = pre_;
        pre_ = &pre;
        auto r = f();
        pre_ = saved;
        return r;
    }

    void lowerAssign(const Stmt& s, std::vector<StmtPtr>& out) {
        std::vector<StmtPtr> pre;
        ExprPtr rhs;
        withPre(pre, [&] {
            if (s.rhs->kind == ExprKind::Pattern) {
                Shape sh;
                if (!targetShape(*s.lhs, sh))
                    err(s.rhs->loc, "the target of an assignment pattern must be a plain signal or member");
                else
                    rhs = rxPattern(*s.rhs, sh);
            } else {
                rhs = rx(*s.rhs);
            }
            return 0;
        });
        if (!rhs) rhs = numInt(0, s.loc);
        takeAll(pre, out);
        const StmtKind kind = s.kind;
        std::shared_ptr<Expr> shared(rhs.release());
        StmtPtr st = withPre(pre, [&] {
            return lowerWrite(*s.lhs,
                              [&](ExprPtr l) { return assignS(kind, std::move(l), clone(*shared), s.loc); });
        });
        takeAll(pre, out);
        if (st) out.push_back(std::move(st));
    }

    void lowerDecl(const Stmt& s, std::vector<StmtPtr>& out) {
        for (const Decl& d : s.decls) {
            Shape sh = shapeOfDecl(d);
            if (!sh.udims.empty()) {  // local array: one temporary per word, like module memories
                if (d.init) {
                    err(d.loc, "initialisers on local arrays are not supported");
                    continue;
                }
                int64_t words = 1;
                for (auto& u : sh.udims) words *= dimSize(u.first, u.second);
                if (words > kMaxElements) {
                    err(d.loc, "local array '" + d.name + "' is too large");
                    continue;
                }
                const std::string base = d.name + "$" + std::to_string(++tempCounter_);
                Binding b;
                b.k = Binding::K::Sig;
                b.name = base;
                b.shape = sh;
                if (sh.width > 1 || !sh.pdims.empty()) {
                    b.fmsb = sh.width - 1;
                    b.flsb = 0;
                    b.scalar = false;
                }
                std::vector<int64_t> cur;
                enumerateWords(sh.udims, 0, cur, [&](const std::vector<int64_t>& w) {
                    Decl dd;
                    dd.name = wordName(base, w);
                    dd.loc = d.loc;
                    dd.net = NetKind::Logic;
                    dd.isTemp = true;
                    dd.isSigned = sh.isSigned;
                    if (sh.width > 1 || !sh.pdims.empty()) {
                        dd.msb = numInt(sh.width - 1, d.loc);
                        dd.lsb = numInt(0, d.loc);
                    }
                    out_->decls.push_back(std::move(dd));
                    sigWidth_[wordName(base, w)] = sh.width;
                });
                scopes_.back()->names[d.name] = b;
                continue;
            }
            std::string flat = newTemp(d.name, sh, d.loc, sh.isSigned);
            bindTemp(*scopes_.back(), d.name, flat, sh);
            if (d.init) {
                std::vector<StmtPtr> pre;
                ExprPtr v = withPre(pre, [&] { return rx(*d.init); });
                takeAll(pre, out);
                out.push_back(assignS(StmtKind::Blocking, ident(flat, d.loc), std::move(v), d.loc));
            }
        }
    }

    void lowerCase(const Stmt& s, std::vector<StmtPtr>& out) {
        std::vector<StmtPtr> pre;
        ExprPtr subject = withPre(pre, [&] { return rx(*s.cond); });
        takeAll(pre, out);
        if (s.isInside) {  // case-inside: an if/else chain of membership tests
            StmtPtr chain;
            const CaseItem* deflt = nullptr;
            for (const auto& it : s.items)
                if (it.isDefault) deflt = &it;
            if (deflt) {
                std::vector<StmtPtr> b;
                lowerStmt(*deflt->body, b);
                chain = packStmt(std::move(b), deflt->loc);
            }
            std::vector<const CaseItem*> items;
            for (const auto& it : s.items)
                if (!it.isDefault) items.push_back(&it);
            for (size_t k = items.size(); k-- > 0;) {
                ExprPtr cond;
                for (const auto& l : items[k]->labels) {
                    ExprPtr t = insideTest(*subject, *l, items[k]->loc);
                    cond = cond ? bin(BinaryOp::LogicOr, std::move(cond), std::move(t), items[k]->loc)
                                : std::move(t);
                }
                std::vector<StmtPtr> b;
                lowerStmt(*items[k]->body, b);
                chain = ifS(std::move(cond), packStmt(std::move(b), items[k]->loc), std::move(chain),
                            items[k]->loc);
            }
            if (chain) out.push_back(std::move(chain));
            return;
        }
        auto cs = mkS(StmtKind::Case, s.loc);
        cs->cond = std::move(subject);
        cs->isCasez = s.isCasez;
        cs->isCasex = s.isCasex;
        for (const auto& it : s.items) {
            CaseItem ci;
            ci.loc = it.loc;
            ci.isDefault = it.isDefault;
            const bool wild = s.isCasez || s.isCasex;
            for (const auto& l : it.labels) {
                const bool saved = wildOk_;
                wildOk_ = wild;
                std::vector<StmtPtr> lpre;
                ci.labels.push_back(withPre(lpre, [&] { return rx(*l); }));
                wildOk_ = saved;
                takeAll(lpre, out);
            }
            std::vector<StmtPtr> b;
            lowerStmt(*it.body, b);
            ci.body = packStmt(std::move(b), it.loc);
            cs->items.push_back(std::move(ci));
        }
        out.push_back(std::move(cs));
    }

    // ---- loops
    void guardedIteration(std::vector<StmtPtr> body, std::vector<StmtPtr>& out, SourceLoc loc, bool guard) {
        if (body.empty()) return;
        StmtPtr blk = blockS(std::move(body), loc);
        if (guard && !dirty_.empty())
            out.push_back(ifS(noFlags(loc), std::move(blk), nullptr, loc));
        else
            out.push_back(std::move(blk));
    }

    template <typename Body>
    void runLoop(SourceLoc loc, std::vector<StmtPtr>& out, Body&& iterate) {
        const size_t li = loops_.size();
        loops_.emplace_back();
        std::vector<StmtPtr> all;
        int count = 0;
        bool first = true;
        while (true) {
            std::vector<StmtPtr> it;
            const bool more = iterate(it);
            if (!more) break;
            if (++count > kMaxIterations) {
                err(loc, "loop does not terminate within " + std::to_string(kMaxIterations) + " iterations");
                break;
            }
            if (!loops_[li].cont.empty()) {  // reset `continue` at the start of every iteration
                const std::string cf = loops_[li].cont;
                it.insert(it.begin(), assignS(StmtKind::Blocking, ident(cf, loc), numInt(0, loc), loc));
                dirty_.erase(std::remove(dirty_.begin(), dirty_.end(), cf), dirty_.end());
            }
            guardedIteration(std::move(it), all, loc, !first);
            first = false;
        }
        LoopFlow lf = loops_[li];
        loops_.pop_back();
        if (!lf.brk.empty()) {
            out.push_back(assignS(StmtKind::Blocking, ident(lf.brk, loc), numInt(0, loc), loc));
            dirty_.erase(std::remove(dirty_.begin(), dirty_.end(), lf.brk), dirty_.end());
        }
        if (!lf.cont.empty()) {
            out.push_back(assignS(StmtKind::Blocking, ident(lf.cont, loc), numInt(0, loc), loc));
            dirty_.erase(std::remove(dirty_.begin(), dirty_.end(), lf.cont), dirty_.end());
        }
        takeAll(all, out);
    }

    void lowerFor(const Stmt& s, std::vector<StmtPtr>& out) {
        auto sc = newScope();
        scopes_.push_back(sc);
        std::string var;
        CV cur;
        bool ok = true;
        if (!s.init) {
            err(s.loc, "a 'for' loop needs an initialisation (loop bounds must be constant)");
            ok = false;
        } else if (s.init->kind == StmtKind::DeclStmt && s.init->decls.size() == 1 && s.init->decls[0].init) {
            var = s.init->decls[0].name;
            auto v = ce(*s.init->decls[0].init);
            Shape sh = shapeOfDecl(s.init->decls[0]);
            if (!v)
                ok = false;
            else
                cur = mkCV(extend(*v, v->sgn), sh.width, sh.isSigned);
        } else if (s.init->kind == StmtKind::Blocking && s.init->lhs->kind == ExprKind::Ident) {
            var = s.init->lhs->name;
            auto v = ce(*s.init->rhs);
            if (!v)
                ok = false;
            else {
                Binding* b = lookup(var);
                cur = (b && b->k == Binding::K::Sig)
                          ? mkCV(extend(*v, v->sgn), b->shape.width, b->shape.isSigned)
                          : mkCV(extend(*v, v->sgn), 32, true);
            }
        } else {
            ok = false;
        }
        if (!ok) {
            err(s.loc, "the loop variable must be initialised with a constant (loops are unrolled)");
            scopes_.pop_back();
            return;
        }
        auto setVar = [&] {
            Binding b;
            b.k = Binding::K::Const;
            b.cv = cur;
            sc->names[var] = b;
        };
        bool firstIter = true;
        runLoop(s.loc, out, [&](std::vector<StmtPtr>& it) -> bool {
            if (!firstIter) {
                // step: `var = <expr>` evaluated with the current value
                if (s.step) {
                    if (s.step->kind != StmtKind::Blocking || s.step->lhs->kind != ExprKind::Ident ||
                        s.step->lhs->name != var) {
                        err(s.step->loc, "the loop step must update the loop variable '" + var + "'");
                        return false;
                    }
                    auto nv = ce(*s.step->rhs);
                    if (!nv) {
                        err(s.step->loc, "the loop step must be a constant expression");
                        return false;
                    }
                    cur = mkCV(extend(*nv, nv->sgn), cur.w, cur.sgn);
                    setVar();
                }
            }
            firstIter = false;
            setVar();
            auto c = ce(*s.cond);
            if (!c) {
                err(s.cond->loc, "the loop condition must be a constant expression (loops are unrolled)");
                return false;
            }
            if (!c->v) return false;
            lowerStmt(*s.thenStmt, it);
            return true;
        });
        scopes_.pop_back();
    }

    void lowerRepeat(const Stmt& s, std::vector<StmtPtr>& out) {
        auto n = ce(*s.cond);
        if (!n || n->v < 0) {
            err(s.loc, "the repeat count must be a non-negative constant");
            return;
        }
        int64_t i = 0;
        runLoop(s.loc, out, [&](std::vector<StmtPtr>& it) -> bool {
            if (i++ >= n->v) return false;
            lowerStmt(*s.thenStmt, it);
            return true;
        });
    }

    void lowerForeach(const Stmt& s, std::vector<StmtPtr>& out) {
        Binding* b = lookup(s.name);
        if (!b || b->k != Binding::K::Sig) {
            err(s.loc, "foreach needs an array or vector signal, found '" + s.name + "'");
            return;
        }
        std::vector<std::pair<int, int>> dims = b->shape.udims;
        dims.insert(dims.end(), b->shape.pdims.begin(), b->shape.pdims.end());
        if (s.vars.size() > dims.size()) {
            err(s.loc, "foreach has more loop variables than array dimensions");
            return;
        }
        auto sc = newScope();
        scopes_.push_back(sc);
        std::vector<std::vector<int64_t>> ranges;
        for (size_t k = 0; k < s.vars.size(); ++k) {
            std::vector<int64_t> r;
            const int hi = dims[k].first, lo = dims[k].second;
            if (hi >= lo)
                for (int x = lo; x <= hi; ++x) r.push_back(x);
            else
                for (int x = lo; x >= hi; --x) r.push_back(x);
            ranges.push_back(std::move(r));
        }
        std::vector<size_t> pos(ranges.size(), 0);
        bool done = ranges.empty();
        runLoop(s.loc, out, [&](std::vector<StmtPtr>& it) -> bool {
            if (done) return false;
            for (size_t k = 0; k < ranges.size(); ++k) {
                Binding cb;
                cb.k = Binding::K::Const;
                cb.cv = mkCV(ranges[k][pos[k]], 32, true);
                sc->names[s.vars[k]] = cb;
            }
            lowerStmt(*s.thenStmt, it);
            size_t k = ranges.size();
            while (k-- > 0) {
                if (++pos[k] < ranges[k].size()) return true;
                pos[k] = 0;
            }
            done = true;
            return true;
        });
        scopes_.pop_back();
    }

    void lowerBreakContinue(const Stmt& s, std::vector<StmtPtr>& out) {
        if (loops_.empty()) {
            err(s.loc, std::string("'") + (s.kind == StmtKind::Break ? "break" : "continue") +
                           "' outside of a loop");
            return;
        }
        LoopFlow& lf = loops_.back();
        std::string& flag = s.kind == StmtKind::Break ? lf.brk : lf.cont;
        if (flag.empty()) flag = flagTemp(s.kind == StmtKind::Break ? "brk" : "cont", s.loc);
        out.push_back(assignS(StmtKind::Blocking, ident(flag, s.loc), numInt(1, s.loc), s.loc));
        markDirty(flag);
    }

    void lowerReturn(const Stmt& s, std::vector<StmtPtr>& out) {
        if (frames_.empty()) {
            err(s.loc, "'return' outside of a function or task");
            return;
        }
        Frame& f = frames_.back();
        if (s.rhs) {
            if (f.retVar.empty()) {
                err(s.loc, "'return' with a value in a function without a return type");
                return;
            }
            std::vector<StmtPtr> pre;
            ExprPtr v = withPre(pre, [&] { return rx(*s.rhs); });
            takeAll(pre, out);
            out.push_back(assignS(StmtKind::Blocking, ident(f.retVar, s.loc), std::move(v), s.loc));
        }
        if (f.doneFlag.empty()) f.doneFlag = flagTemp("done", s.loc);
        f.usedDone = true;
        out.push_back(assignS(StmtKind::Blocking, ident(f.doneFlag, s.loc), numInt(1, s.loc), s.loc));
        markDirty(f.doneFlag);
    }

    // ================================================================================= functions and tasks
    struct Inlined {
        std::string retVar;
        std::vector<std::pair<const FuncArg*, std::string>> argVars;
    };

    bool inlineBody(const FuncEntry& fe, const std::vector<const Expr*>& actuals, SourceLoc loc, Inlined& res,
                    std::vector<StmtPtr>& pre, const std::function<void(const Inlined&)>& after) {
        const Function& f = *fe.fn;
        if (callDepth_ >= kMaxCallDepth) {
            err(loc, "function calls nest too deeply (recursion is not supported)");
            return false;
        }
        if (actuals.size() > f.args.size()) {
            err(loc, "too many arguments in the call to '" + f.name + "'");
            return false;
        }
        // evaluate inputs in the caller's scope first
        std::vector<ExprPtr> inputs(f.args.size());
        for (size_t i = 0; i < f.args.size(); ++i) {
            if (i < actuals.size()) {
                if (f.args[i].dir == Direction::Input || f.args[i].dir == Direction::Inout)
                    inputs[i] = rx(*actuals[i]);
            } else if (f.args[i].def) {
                inputs[i] = rx(*f.args[i].def);
            } else {
                err(loc, "missing argument '" + f.args[i].name + "' in the call to '" + f.name + "'");
                return false;
            }
        }
        const int id = ++callCounter_;
        auto savedScopes = scopes_;
        auto savedDirty = dirty_;
        dirty_.clear();
        auto savedLoops = std::move(loops_);
        loops_.clear();
        scopes_ = fe.scopes;
        auto frame = newScope();
        scopes_.push_back(frame);
        frames_.emplace_back();
        frames_.back().fn = &f;
        ++callDepth_;
        const std::string tag = f.name + "$" + std::to_string(id);
        for (size_t i = 0; i < f.args.size(); ++i) {
            Shape sh = shapeOf(f.args[i].type, f.args[i].loc);
            std::string flat = newTemp(tag + "$" + f.args[i].name, sh, f.loc, sh.isSigned);
            bindTemp(*frame, f.args[i].name, flat, sh);
            res.argVars.emplace_back(&f.args[i], flat);
            if (inputs[i])
                pre.push_back(assignS(StmtKind::Blocking, ident(flat, loc), std::move(inputs[i]), loc));
        }
        if (!f.isTask && f.hasRet) {
            Shape rs = shapeOf(f.ret, f.loc);
            res.retVar = newTemp(tag + "$ret", rs, f.loc, rs.isSigned);
            bindTemp(*frame, f.name, res.retVar, rs);
            frames_.back().retVar = res.retVar;
        }
        std::vector<StmtPtr> body;
        if (f.body) lowerStmt(*f.body, body);
        Frame fr = frames_.back();
        // a function result that is not assigned on every path defaults to 0 (never a latch)
        if (!res.retVar.empty())
            pre.push_back(assignS(StmtKind::Blocking, ident(res.retVar, loc), numInt(0, loc), loc));
        if (fr.usedDone)
            pre.push_back(assignS(StmtKind::Blocking, ident(fr.doneFlag, loc), numInt(0, loc), loc));
        takeAll(body, pre);
        --callDepth_;
        frames_.pop_back();
        scopes_ = savedScopes;
        dirty_ = savedDirty;
        loops_ = std::move(savedLoops);
        if (after) after(res);
        return true;
    }

    ExprPtr inlineFunction(const FuncEntry& fe, const Expr& call) {
        std::vector<const Expr*> actuals;
        for (const auto& a : call.ops) actuals.push_back(a.get());
        Inlined res;
        std::vector<StmtPtr> pre;
        if (!inlineBody(fe, actuals, call.loc, res, pre, nullptr)) return numInt(0, call.loc);
        if (pre_) {
            takeAll(pre, *pre_);
        } else {
            err(call.loc, "internal error: function call outside a statement context");
        }
        if (res.retVar.empty()) {
            err(call.loc, "function '" + fe.fn->name + "' does not return a value");
            return numInt(0, call.loc);
        }
        return ident(res.retVar, call.loc);
    }

    void lowerTaskCall(const Stmt& s, std::vector<StmtPtr>& out) {
        const FuncEntry* fe = lookupFunc(s.name);
        if (!fe) {
            err(s.loc, "call to undefined task '" + s.name + "'");
            return;
        }
        std::vector<const Expr*> actuals;
        for (const auto& a : s.args) actuals.push_back(a.get());
        Inlined res;
        std::vector<StmtPtr> pre;
        std::vector<StmtPtr> copyBack;
        auto after = [&](const Inlined& r) {
            for (size_t i = 0; i < r.argVars.size() && i < actuals.size(); ++i) {
                const FuncArg* a = r.argVars[i].first;
                if (a->dir == Direction::Input) continue;
                const std::string tmp = r.argVars[i].second;
                StmtPtr w = lowerWrite(*actuals[i], [&](ExprPtr l) {
                    return assignS(StmtKind::Blocking, std::move(l), ident(tmp, s.loc), s.loc);
                });
                if (w) copyBack.push_back(std::move(w));
            }
        };
        std::vector<StmtPtr> outerPre;
        bool ok = withPre(outerPre, [&] { return inlineBody(*fe, actuals, s.loc, res, pre, after); });
        takeAll(outerPre, out);
        if (!ok) return;
        takeAll(pre, out);
        takeAll(copyBack, out);
    }

    // ================================================================================= module items
    void processItems(const Items& it, const std::string& prefix, const ScopeP& scope) {
        processTypedefsAndFuncs(it, scope);
        for (const auto& t : it.elabTasks) {
            const std::string text = t.name + (t.message.empty() ? "" : ": " + t.message);
            if (t.name == "$error" || t.name == "$fatal")
                err(t.loc, "elaboration " + text);
            else if (t.name == "$warning")
                diag_.warning(t.loc, "elaboration " + text);
        }
        for (const auto& d : it.decls) declareSignal(d, prefix, *scope);
        for (const auto& a : it.assigns) {
            ExprPtr rhs = rxTop(*a.rhs, a.loc);
            ExprPtr lhs = lvalueStatic(*a.lhs);
            if (!lhs) continue;
            ContAssign ca;
            ca.loc = a.loc;
            ca.lhs = std::move(lhs);
            ca.rhs = std::move(rhs);
            out_->assigns.push_back(std::move(ca));
        }
        for (const auto& ab : it.always) lowerAlways(ab);
        for (const auto& in : it.instances) lowerInstance(in, prefix);
        for (const auto& g : it.gens) lowerGenerate(g, prefix);
    }

    void lowerAlways(const AlwaysBlock& ab) {
        AlwaysBlock o;
        o.kind = ab.kind;
        o.star = ab.star;
        o.hasEdge = ab.hasEdge;
        o.loc = ab.loc;
        for (const auto& name : ab.level) {
            Binding* b = lookup(name);
            o.level.push_back(b && b->k == Binding::K::Sig ? b->name : name);
        }
        std::vector<StmtPtr> pre;
        for (const auto& ev : ab.edges) {
            EdgeEvent e2;
            e2.positive = ev.positive;
            e2.loc = ev.loc;
            e2.signal = withPre(pre, [&] { return rx(*ev.signal); });
            o.edges.push_back(std::move(e2));
        }
        std::vector<StmtPtr> body;
        lowerStmt(*ab.body, body);
        o.body = packStmt(std::move(body), ab.loc);
        out_->always.push_back(std::move(o));
    }

    void lowerInstance(const Instance& in, const std::string& prefix) {
        Instance o;
        o.moduleName = in.moduleName;
        o.instName = prefix + in.instName;
        o.loc = in.loc;
        const Module* child = design_.find(in.moduleName);
        for (const auto& p : in.params) {
            PortConn pc;
            pc.name = p.name;
            pc.loc = p.loc;
            auto v = ce(*p.expr);
            if (v) {
                pc.expr = numCV(*v, p.loc);
            } else {
                err(p.loc, "parameter override must be a constant expression, found '" +
                               exprToString(*p.expr) + "'");
                pc.expr = numInt(0, p.loc);
            }
            o.params.push_back(std::move(pc));
        }
        std::set<std::string> named;
        auto dirOf = [&](const std::string& port) {
            if (!child) return Direction::None;
            for (const auto& d : child->decls)
                if (d.name == port && d.dir != Direction::None) return d.dir;
            return Direction::None;
        };
        for (size_t i = 0; i < in.conns.size(); ++i) {
            const PortConn& c = in.conns[i];
            PortConn pc;
            pc.name = c.name;
            pc.loc = c.loc;
            std::string port = c.name;
            if (port.empty() && child && i < child->portOrder.size()) port = child->portOrder[i];
            named.insert(port);
            if (c.expr) {
                if (dirOf(port) == Direction::Output) {
                    pc.expr = lvalueStatic(*c.expr);
                    if (!pc.expr) continue;
                } else {
                    pc.expr = rxTop(*c.expr, c.loc);
                }
            }
            o.conns.push_back(std::move(pc));
        }
        if (in.wildcard && child) {  // `.*`: connect every remaining port to the signal of the same name
            for (const auto& port : child->portOrder) {
                if (named.count(port)) continue;
                Binding* b = lookup(port);
                if (!b || b->k != Binding::K::Sig) continue;
                PortConn pc;
                pc.name = port;
                pc.loc = in.loc;
                pc.expr = ident(b->name, in.loc);
                o.conns.push_back(std::move(pc));
            }
        }
        out_->instances.push_back(std::move(o));
    }

    // ================================================================================= generate
    std::string genLabel(const GenConstruct& g) {
        return g.label.empty() ? "genblk" + std::to_string(++genCounter_) : g.label;
    }

    void runBody(const std::shared_ptr<Items>& body, const std::string& prefix, const ScopeP& sc) {
        if (!body) return;
        scopes_.push_back(sc);
        processParams(body->params, nullptr, *sc);
        processItems(*body, prefix, sc);
        scopes_.pop_back();
    }

    void lowerGenerate(const GenConstruct& g, const std::string& prefix) {
        switch (g.kind) {
            case GenConstruct::Kind::Block:
                runBody(g.body, prefix + genLabel(g) + ".", newScope());
                return;
            case GenConstruct::Kind::If: {
                auto c = ce(*g.cond);
                if (!c) {
                    err(g.cond->loc, "the condition of a generate 'if' must be a constant expression");
                    return;
                }
                const std::string lbl = genLabel(g);
                runBody(c->v ? g.body : g.elseBody, prefix + lbl + ".", newScope());
                return;
            }
            case GenConstruct::Kind::Case: {
                auto sub = ce(*g.cond);
                if (!sub) {
                    err(g.cond->loc, "the subject of a generate 'case' must be a constant expression");
                    return;
                }
                const std::string lbl = genLabel(g);
                const GenConstruct::CaseArm* pick = nullptr;
                for (const auto& arm : g.arms) {
                    if (arm.isDefault) {
                        if (!pick) pick = &arm;
                        continue;
                    }
                    for (const auto& l : arm.labels) {
                        auto lv = ce(*l);
                        if (lv && lv->v == sub->v) {
                            pick = &arm;
                            break;
                        }
                    }
                    if (pick && !pick->isDefault) break;
                }
                if (pick) runBody(pick->body, prefix + lbl + ".", newScope());
                return;
            }
            case GenConstruct::Kind::For: {
                auto init = ce(*g.init);
                if (!init) {
                    err(g.loc, "the generate loop variable must be initialised with a constant");
                    return;
                }
                const std::string lbl = genLabel(g);
                CV cur = mkCV(extend(*init, init->sgn), 32, true);
                for (int n = 0;; ++n) {
                    if (n > kMaxIterations) {
                        err(g.loc, "generate loop does not terminate");
                        return;
                    }
                    auto sc = newScope();
                    Binding b;
                    b.k = Binding::K::Const;
                    b.cv = cur;
                    sc->names[g.var] = b;
                    scopes_.push_back(sc);
                    auto c = ce(*g.cond);
                    scopes_.pop_back();
                    if (!c) {
                        err(g.cond->loc, "the generate loop condition must be a constant expression");
                        return;
                    }
                    if (!c->v) return;
                    runBody(g.body, prefix + lbl + "[" + std::to_string(cur.v) + "].", sc);
                    scopes_.push_back(sc);
                    auto nv = ce(*g.stepRhs);
                    scopes_.pop_back();
                    if (!nv) {
                        err(g.loc, "the generate loop step must be a constant expression");
                        return;
                    }
                    cur = mkCV(extend(*nv, nv->sgn), 32, true);
                }
            }
        }
    }

    // ================================================================================= state
    const Design& design_;
    Diagnostics& diag_;
    std::map<std::string, std::unique_ptr<Module>> cache_;
    ScopeP unitScope_;
    std::map<std::string, ScopeP> pkgScopes_;
    std::vector<ScopeP> scopes_;
    Module* out_ = nullptr;
    std::vector<StmtPtr>* pre_ = nullptr;
    std::vector<std::map<std::string, CV>*> envs_;
    std::map<std::string, int> sigWidth_;
    std::vector<std::string> dirty_;
    std::vector<LoopFlow> loops_;
    std::vector<Frame> frames_;
    int callCounter_ = 0, tempCounter_ = 0, genCounter_ = 0, callDepth_ = 0;
    size_t raised_ = 0;
};

}  // namespace

struct Specializer::Impl {
    Impl(const Design& d, Diagnostics& diag) : s(d, diag) {}
    S s;
};

Specializer::Specializer(const Design& design, Diagnostics& diag)
    : impl_(std::make_unique<Impl>(design, diag)) {}
Specializer::~Specializer() = default;

const Module& Specializer::specialize(const Module& m, const std::map<std::string, int64_t>& overrides) {
    return impl_->s.get(m, overrides);
}

}  // namespace coreflow::frontend
