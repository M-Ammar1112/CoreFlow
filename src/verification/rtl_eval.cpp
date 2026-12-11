#include "coreflow/verification/rtl_eval.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <set>
#include <tuple>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {
using namespace ast;

namespace {
constexpr uint64_t maskOf(int w) {
    return w >= 64 ? ~0ull : ((1ull << w) - 1);
}

struct Sig {
    int msb = 0, lsb = 0, width = 1;
    bool vec = false;
    bool isReg = false;
    Direction dir = Direction::None;
    uint64_t value = 0;
};
}  // namespace

struct RtlEvaluator::Impl {
    const Design& design;
    using Params = std::map<std::string, int64_t>;

    struct Scope {
        const Module* mod;
        Params params;
        std::map<std::string, Sig> sigs;
        // used while evaluating one clock tick of an edge-triggered block
        bool tracking = false, deferNb = false;
        std::set<std::pair<std::string, int>> written;
        std::vector<std::tuple<std::string, int, uint64_t>> pending;  // deferred non-blocking updates
    };

    /// State of the registers across one step: hierarchical signal name -> word.
    struct StateCtx {
        const std::map<std::string, uint64_t>* in = nullptr;
        std::map<std::string, uint64_t> next;
    };

    // ---- constant evaluation (parameters / ranges) uses the same word evaluator with no signals
    int64_t constant(const Scope& sc, const Expr& e) const {
        Scope tmp{sc.mod, sc.params, {}, false, false, {}, {}};
        return static_cast<int64_t>(evalExpr(tmp, e, 64));
    }

    int selfWidth(const Scope& sc, const Expr& e) const {
        switch (e.kind) {
            case ExprKind::Number:
                return e.width ? e.width : 32;
            case ExprKind::Ident: {
                auto it = sc.sigs.find(e.name);
                return it == sc.sigs.end() ? 32 : it->second.width;
            }
            case ExprKind::BitSelect:
                return 1;
            case ExprKind::PartSelect:
                return static_cast<int>(std::llabs(constant(sc, *e.ops[0]) - constant(sc, *e.ops[1]))) + 1;
            case ExprKind::Unary:
                return (e.uop == UnaryOp::Plus || e.uop == UnaryOp::Minus || e.uop == UnaryOp::BitNot)
                           ? selfWidth(sc, *e.ops[0])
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
                        return 1;
                    case BinaryOp::Shl:
                    case BinaryOp::Shr:
                    case BinaryOp::Ashl:
                    case BinaryOp::Ashr:
                        return selfWidth(sc, *e.ops[0]);
                    default:
                        return std::max(selfWidth(sc, *e.ops[0]), selfWidth(sc, *e.ops[1]));
                }
            case ExprKind::Ternary:
                return std::max(selfWidth(sc, *e.ops[1]), selfWidth(sc, *e.ops[2]));
            case ExprKind::Concat: {
                int w = 0;
                for (auto& o : e.ops) w += selfWidth(sc, *o);
                return w;
            }
            case ExprKind::Replicate:
                return static_cast<int>(constant(sc, *e.ops[0])) * selfWidth(sc, *e.ops[1]);
        }
        return 1;
    }

    static int offsetOf(const Sig& s, int64_t idx) {
        int64_t off = s.msb >= s.lsb ? idx - s.lsb : s.lsb - idx;
        return static_cast<int>(off);
    }

    uint64_t evalExpr(const Scope& sc, const Expr& e, int W) const {
        const uint64_t M = maskOf(W);
        switch (e.kind) {
            case ExprKind::Number:
                return e.value & M & maskOf(e.width ? e.width : 32);
            case ExprKind::Ident: {
                auto it = sc.sigs.find(e.name);
                if (it != sc.sigs.end()) return it->second.value & M;
                auto pit = sc.params.find(e.name);
                if (pit == sc.params.end())
                    throw CoreFlowError("RTL evaluator: unknown identifier '" + e.name + "'");
                return static_cast<uint64_t>(pit->second) & M & maskOf(32);
            }
            case ExprKind::BitSelect: {
                const Sig& s = sc.sigs.at(e.name);
                int off = offsetOf(s, static_cast<int64_t>(evalExpr(sc, *e.ops[0], 64)));
                return (off >= 0 && off < 64) ? ((s.value >> off) & 1) & M : 0;
            }
            case ExprKind::PartSelect: {
                const Sig& s = sc.sigs.at(e.name);
                int a = offsetOf(s, constant(sc, *e.ops[0])), b = offsetOf(s, constant(sc, *e.ops[1]));
                int lo = std::min(a, b), n = std::abs(a - b) + 1;
                return ((s.value >> lo) & maskOf(n)) & M;
            }
            case ExprKind::Unary: {
                const Expr& a = *e.ops[0];
                switch (e.uop) {
                    case UnaryOp::Plus:
                        return evalExpr(sc, a, W);
                    case UnaryOp::Minus:
                        return (~evalExpr(sc, a, W) + 1) & M;
                    case UnaryOp::BitNot:
                        return ~evalExpr(sc, a, W) & M;
                    default:
                        break;
                }
                int w = selfWidth(sc, a);
                uint64_t v = evalExpr(sc, a, w), full = maskOf(w);
                uint64_t r = 0;
                switch (e.uop) {
                    case UnaryOp::LogicNot:
                        r = v == 0;
                        break;
                    case UnaryOp::RedAnd:
                        r = v == full;
                        break;
                    case UnaryOp::RedNand:
                        r = v != full;
                        break;
                    case UnaryOp::RedOr:
                        r = v != 0;
                        break;
                    case UnaryOp::RedNor:
                        r = v == 0;
                        break;
                    case UnaryOp::RedXor:
                        r = __builtin_popcountll(v) & 1;
                        break;
                    default:
                        r = !(__builtin_popcountll(v) & 1);
                        break;
                }
                return r & M;
            }
            case ExprKind::Binary: {
                const Expr& l = *e.ops[0];
                const Expr& r = *e.ops[1];
                switch (e.bop) {
                    case BinaryOp::Add:
                        return (evalExpr(sc, l, W) + evalExpr(sc, r, W)) & M;
                    case BinaryOp::Sub:
                        return (evalExpr(sc, l, W) - evalExpr(sc, r, W)) & M;
                    case BinaryOp::Mul:
                        return (evalExpr(sc, l, W) * evalExpr(sc, r, W)) & M;
                    case BinaryOp::Div: {
                        uint64_t d = evalExpr(sc, r, W);
                        return d ? (evalExpr(sc, l, W) / d) & M : 0;
                    }
                    case BinaryOp::Mod: {
                        uint64_t d = evalExpr(sc, r, W);
                        return d ? (evalExpr(sc, l, W) % d) & M : 0;
                    }
                    case BinaryOp::Pow: {
                        uint64_t b = evalExpr(sc, l, W), x = evalExpr(sc, r, W), acc = 1;
                        for (uint64_t i = 0; i < x && i < 64; ++i) acc *= b;
                        return acc & M;
                    }
                    case BinaryOp::BitAnd:
                        return evalExpr(sc, l, W) & evalExpr(sc, r, W);
                    case BinaryOp::BitOr:
                        return evalExpr(sc, l, W) | evalExpr(sc, r, W);
                    case BinaryOp::BitXor:
                        return evalExpr(sc, l, W) ^ evalExpr(sc, r, W);
                    case BinaryOp::BitXnor:
                        return ~(evalExpr(sc, l, W) ^ evalExpr(sc, r, W)) & M;
                    case BinaryOp::LogicAnd:
                        return ((evalExpr(sc, l, selfWidth(sc, l)) != 0) &&
                                (evalExpr(sc, r, selfWidth(sc, r)) != 0)) &
                               M;
                    case BinaryOp::LogicOr:
                        return ((evalExpr(sc, l, selfWidth(sc, l)) != 0) ||
                                (evalExpr(sc, r, selfWidth(sc, r)) != 0)) &
                               M;
                    case BinaryOp::Shl:
                    case BinaryOp::Ashl: {
                        uint64_t s = evalExpr(sc, r, selfWidth(sc, r));
                        return s >= 64 ? 0 : (evalExpr(sc, l, W) << s) & M;
                    }
                    case BinaryOp::Shr:
                    case BinaryOp::Ashr: {
                        uint64_t s = evalExpr(sc, r, selfWidth(sc, r));
                        return s >= 64 ? 0 : (evalExpr(sc, l, W) >> s) & M;
                    }
                    default:
                        break;
                }
                int Wc = std::max(selfWidth(sc, l), selfWidth(sc, r));
                uint64_t a = evalExpr(sc, l, Wc), b = evalExpr(sc, r, Wc);
                bool res = false;
                switch (e.bop) {
                    case BinaryOp::Eq:
                    case BinaryOp::CaseEq:
                        res = a == b;
                        break;
                    case BinaryOp::Neq:
                    case BinaryOp::CaseNeq:
                        res = a != b;
                        break;
                    case BinaryOp::Lt:
                        res = a < b;
                        break;
                    case BinaryOp::Le:
                        res = a <= b;
                        break;
                    case BinaryOp::Gt:
                        res = a > b;
                        break;
                    default:
                        res = a >= b;
                        break;
                }
                return res ? 1 & M : 0;
            }
            case ExprKind::Ternary: {
                bool c = evalExpr(sc, *e.ops[0], selfWidth(sc, *e.ops[0])) != 0;
                return evalExpr(sc, *e.ops[c ? 1 : 2], W);
            }
            case ExprKind::Concat: {
                uint64_t v = 0;
                for (const auto& o : e.ops) {
                    int w = selfWidth(sc, *o);
                    v = (w >= 64 ? 0 : v << w) | evalExpr(sc, *o, w);
                }
                return v & M;
            }
            case ExprKind::Replicate: {
                int64_t n = constant(sc, *e.ops[0]);
                int w = selfWidth(sc, *e.ops[1]);
                uint64_t inner = evalExpr(sc, *e.ops[1], w), v = 0;
                for (int64_t i = 0; i < n; ++i) v = (w >= 64 ? 0 : v << w) | inner;
                return v & M;
            }
        }
        return 0;
    }

    // ---- lvalues: list of (signal, offset) bit targets, LSB-first
    void lvalueBits(const Scope& sc, const Expr& e, std::vector<std::pair<std::string, int>>& out) const {
        switch (e.kind) {
            case ExprKind::Ident: {
                const Sig& s = sc.sigs.at(e.name);
                for (int o = 0; o < s.width; ++o) out.emplace_back(e.name, o);
                break;
            }
            case ExprKind::BitSelect: {
                const Sig& s = sc.sigs.at(e.name);
                out.emplace_back(e.name, offsetOf(s, static_cast<int64_t>(evalExpr(sc, *e.ops[0], 64))));
                break;
            }
            case ExprKind::PartSelect: {
                const Sig& s = sc.sigs.at(e.name);
                int a = offsetOf(s, constant(sc, *e.ops[0])), b = offsetOf(s, constant(sc, *e.ops[1]));
                for (int o = std::min(a, b); o <= std::max(a, b); ++o) out.emplace_back(e.name, o);
                break;
            }
            case ExprKind::Concat:
                for (auto it = e.ops.rbegin(); it != e.ops.rend(); ++it) lvalueBits(sc, **it, out);
                break;
            default:
                throw CoreFlowError("RTL evaluator: invalid assignment target");
        }
    }

    void writeBit(Scope& sc, const std::string& name, int off, uint64_t bit, bool nb) const {
        if (nb && sc.deferNb) {
            sc.pending.emplace_back(name, off, bit);
        } else {
            Sig& s = sc.sigs.at(name);
            s.value = (s.value & ~(1ull << off)) | (bit << off);
        }
        if (sc.tracking) sc.written.insert({name, off});
    }

    void assign(Scope& sc, const Expr& lhs, const Expr& rhs, bool nb = false) const {
        std::vector<std::pair<std::string, int>> bits;
        lvalueBits(sc, lhs, bits);
        int W = std::max<int>(static_cast<int>(bits.size()), selfWidth(sc, rhs));
        uint64_t v = evalExpr(sc, rhs, std::min(W, 64));
        for (size_t i = 0; i < bits.size(); ++i)
            writeBit(sc, bits[i].first, bits[i].second, i < 64 ? (v >> i) & 1 : 0, nb);
    }

    void exec(Scope& sc, const Stmt& st) const {
        switch (st.kind) {
            case StmtKind::Empty:
                return;
            case StmtKind::Block:
                for (const auto& s : st.body) exec(sc, *s);
                return;
            case StmtKind::Blocking:
                assign(sc, *st.lhs, *st.rhs, false);
                return;
            case StmtKind::NonBlocking:
                assign(sc, *st.lhs, *st.rhs, true);
                return;
            case StmtKind::If:
                if (evalExpr(sc, *st.cond, selfWidth(sc, *st.cond)) != 0)
                    exec(sc, *st.thenStmt);
                else if (st.elseStmt)
                    exec(sc, *st.elseStmt);
                return;
            case StmtKind::Case: {
                int w = selfWidth(sc, *st.cond);
                for (const auto& it : st.items)
                    for (const auto& l : it.labels) w = std::max(w, selfWidth(sc, *l));
                uint64_t subj = evalExpr(sc, *st.cond, w);
                const CaseItem* dflt = nullptr;
                for (const auto& it : st.items) {
                    if (it.isDefault) {
                        dflt = &it;
                        continue;
                    }
                    for (const auto& l : it.labels)
                        if (evalExpr(sc, *l, w) == subj) {
                            exec(sc, *it.body);
                            return;
                        }
                }
                if (dflt) exec(sc, *dflt->body);
                return;
            }
        }
    }

    Scope makeScope(const Module& m, const Params& overrides) const {
        Scope sc{&m, {}, {}, false, false, {}, {}};
        for (const auto& p : m.params) {
            auto ov = overrides.find(p.name);
            sc.params[p.name] = (!p.isLocal && ov != overrides.end()) ? ov->second : constant(sc, *p.value);
        }
        for (const Decl& d : m.decls) {
            Sig& s = sc.sigs[d.name];
            if (d.dir != Direction::None) s.dir = d.dir;
            if (d.net == NetKind::Reg) s.isReg = true;
            if (d.msb) {
                s.msb = static_cast<int>(constant(sc, *d.msb));
                s.lsb = static_cast<int>(constant(sc, *d.lsb));
                s.width = std::abs(s.msb - s.lsb) + 1;
                s.vec = true;
            }
            if (s.width > 64)
                throw CoreFlowError("RTL evaluator: signal '" + d.name + "' is wider than 64 bits");
        }
        return sc;
    }

    /// Evaluates a module for the given input values and returns its output values.
    std::map<std::string, uint64_t> run(const Module& m, const Params& overrides,
                                        const std::map<std::string, uint64_t>& in, int depth = 0,
                                        StateCtx* st = nullptr, const std::string& prefix = "") const {
        if (depth > 32) throw CoreFlowError("RTL evaluator: hierarchy too deep");
        Scope sc = makeScope(m, overrides);
        for (auto& [name, s] : sc.sigs)
            if (s.dir == Direction::Input) {
                auto it = in.find(name);
                s.value = (it == in.end() ? 0 : it->second) & maskOf(s.width);
            }
        if (st)
            for (auto& [name, s] : sc.sigs) {
                auto it = st->in->find(prefix + name);
                if (it != st->in->end()) s.value = it->second & maskOf(s.width);
            }
        size_t drivers = m.assigns.size() + m.always.size() + m.instances.size() + m.decls.size();
        for (size_t pass = 0; pass < drivers + 3; ++pass) {
            std::map<std::string, uint64_t> before;
            for (auto& [n, s] : sc.sigs) before[n] = s.value;
            for (const Decl& d : m.decls)
                if (d.init)
                    assign(sc, Expr{ExprKind::Ident, d.loc, 0, 0, false, d.name, {}, {}, {}}, *d.init);
            for (const auto& a : m.assigns) assign(sc, *a.lhs, *a.rhs);
            for (const auto& ab : m.always)
                if (!ab.hasEdge) exec(sc, *ab.body);  // edge-triggered blocks act only at a clock tick
            for (const auto& inst : m.instances) runInstance(sc, inst, depth, st, prefix);
            bool changed = false;
            for (auto& [n, s] : sc.sigs) changed |= before[n] != s.value;
            if (!changed) break;
        }
        if (st) {
            // settled value of every variable (this is the next state of latches / held values) ...
            for (auto& [name, s] : sc.sigs)
                if (s.isReg) st->next[prefix + name] = s.value;
            // ... then one clock tick of every edge-triggered block, all evaluated from the same settled
            // values
            for (const auto& ab : m.always) {
                if (!ab.hasEdge) continue;
                Scope tmp = sc;
                tmp.tracking = tmp.deferNb = true;
                tmp.written.clear();
                tmp.pending.clear();
                exec(tmp, *ab.body);
                for (auto& [n, off, bit] : tmp.pending) {
                    Sig& s = tmp.sigs.at(n);
                    s.value = (s.value & ~(1ull << off)) | (bit << off);
                }
                for (const auto& [n, off] : tmp.written) {
                    uint64_t& w = st->next[prefix + n];
                    w = (w & ~(1ull << off)) | (tmp.sigs.at(n).value & (1ull << off));
                }
            }
        }
        std::map<std::string, uint64_t> out;
        for (auto& [name, s] : sc.sigs)
            if (s.dir == Direction::Output) out[name] = s.value;
        return out;
    }

    void runInstance(Scope& sc, const Instance& inst, int depth, StateCtx* st,
                     const std::string& prefix) const {
        const Module* cm = design.find(inst.moduleName);
        if (!cm) throw CoreFlowError("RTL evaluator: module '" + inst.moduleName + "' not found");
        std::vector<const ParamDecl*> over;
        for (const auto& p : cm->params)
            if (!p.isLocal) over.push_back(&p);
        Params po;
        for (size_t i = 0; i < inst.params.size(); ++i) {
            std::string n =
                inst.params[i].name.empty() ? (i < over.size() ? over[i]->name : "") : inst.params[i].name;
            if (!n.empty()) po[n] = constant(sc, *inst.params[i].expr);
        }
        Scope child = makeScope(*cm, po);
        std::map<std::string, uint64_t> in;
        std::vector<std::pair<std::string, const Expr*>> outs;
        for (size_t i = 0; i < inst.conns.size(); ++i) {
            const PortConn& pc = inst.conns[i];
            std::string port = pc.name.empty() ? (i < cm->portOrder.size() ? cm->portOrder[i] : "") : pc.name;
            if (port.empty() || !pc.expr) continue;
            const Sig& ps = child.sigs.at(port);
            if (ps.dir == Direction::Input)
                in[port] =
                    evalExpr(sc, *pc.expr, std::max(ps.width, selfWidth(sc, *pc.expr))) & maskOf(ps.width);
            else
                outs.emplace_back(port, pc.expr.get());
        }
        auto res = run(*cm, po, in, depth + 1, st, prefix + inst.instName + ".");
        for (auto& [port, expr] : outs) {
            std::vector<std::pair<std::string, int>> bits;
            lvalueBits(sc, *expr, bits);
            uint64_t v = res[port];
            for (size_t i = 0; i < bits.size(); ++i) {
                Sig& s = sc.sigs.at(bits[i].first);
                uint64_t bit = i < 64 ? (v >> i) & 1 : 0;
                s.value = (s.value & ~(1ull << bits[i].second)) | (bit << bits[i].second);
            }
        }
    }
};

RtlEvaluator::RtlEvaluator(const Design& design, const std::string& top) : design_(design) {
    top_ = design.find(top);
    if (!top_) throw CoreFlowError("RTL evaluator: top module '" + top + "' not found");
    Impl impl{design};
    auto sc = impl.makeScope(*top_, {});
    for (const std::string& p : top_->portOrder) {
        auto it = sc.sigs.find(p);
        if (it == sc.sigs.end()) continue;
        Port port{p, it->second.width, it->second.dir == Direction::Input};
        (port.isInput ? inputs_ : outputs_).push_back(port);
    }
}

std::vector<uint64_t> RtlEvaluator::eval(const std::vector<uint64_t>& inputValues) const {
    Impl impl{design_};
    std::map<std::string, uint64_t> in;
    for (size_t i = 0; i < inputs_.size(); ++i) in[inputs_[i].name] = inputValues[i];
    auto out = impl.run(*top_, {}, in);
    std::vector<uint64_t> r;
    for (const auto& p : outputs_) r.push_back(out[p.name]);
    return r;
}

RtlEvaluator::SeqResult RtlEvaluator::evalSeq(const std::vector<uint64_t>& inputValues,
                                              const std::map<std::string, uint64_t>& state) const {
    Impl impl{design_};
    std::map<std::string, uint64_t> in;
    for (size_t i = 0; i < inputs_.size(); ++i) in[inputs_[i].name] = inputValues[i];
    Impl::StateCtx st;
    st.in = &state;
    auto out = impl.run(*top_, {}, in, 0, &st, "");
    SeqResult r;
    for (const auto& p : outputs_) r.outputs.push_back(out[p.name]);
    r.next = std::move(st.next);
    return r;
}

}  // namespace coreflow
