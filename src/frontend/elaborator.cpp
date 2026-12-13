#include "coreflow/frontend/elaborator.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>

#include "coreflow/frontend/specialize.hpp"
#include "coreflow/ir/builder.hpp"

namespace coreflow::frontend {
using namespace ast;

namespace {

enum DriverKind : uint8_t { DrvNone = 0, DrvAssign, DrvAlways, DrvInstance };

struct Signal {
    int id = 0;
    std::string name, full;
    int msb = 0, lsb = 0, width = 1;
    bool isVector = false;
    Direction dir = Direction::None;
    NetKind net = NetKind::None;
    bool isTopPort = false;
    bool isSigned = false;
    bool isTemp = false;  // compiler temporary (inlined function argument / local): never a register
    SourceLoc loc;
    std::vector<NodeId> bits;  // index = bit offset from the LSB
    std::vector<uint8_t> driver;
    std::vector<SourceLoc> driverLoc;
    std::vector<uint8_t> read;
    std::vector<NodeId> sourceNode;  // value seen by readers (placeholder or Input)
};

struct Ctx {
    const Module* mod = nullptr;
    std::string prefix;
    std::map<std::string, int64_t> params;
    std::map<std::string, int> sigs;  // local name -> signal id
    const Instance* inst = nullptr;
};

using BitKey = std::pair<int, int>;  // (signal id, bit offset)
using State = std::map<BitKey, NodeId>;

struct BitRef {
    int sig;
    int off;
};

class Elaborator {
  public:
    Elaborator(const Design& d, Diagnostics& diag, const ElabOptions& opts)
        : design_(d), diag_(diag), b_(net_, RuleSet::lowering()), opts_(opts), spec_(d, diag) {}

    ElabResult run(const std::string& topName) {
        const Module* top = design_.find(topName);
        if (!top) {
            diag_.error({}, "top module '" + topName + "' not found");
            diag_.throwIfErrors();
        }
        net_.setModuleName(top->name);
        Ctx* ctx = elabModule(*top, "", nullptr, nullptr, 0, true);
        // Top-level checks and output creation
        if (ctx) finishTop(*ctx);
        if (ctx && !diag_.hasErrors()) finalizeRegisters();
        if (!diag_.hasErrors()) checkUndriven();  // avoid cascades after a primary error
        if (!diag_.hasErrors()) {
            auto cyc = net_.findCycle();
            if (!cyc.empty()) {
                std::string path;
                for (size_t i = 0; i < cyc.size() && i < 12; ++i) {
                    std::string_view nm = net_.name(cyc[i]);
                    if (!nm.empty()) path += (path.empty() ? "" : " -> ") + std::string(nm);
                }
                if (cyc.size() > 12) path += " -> ...";
                diag_.error(net_.node(cyc[0]).loc.valid() ? net_.node(cyc[0]).loc : top->loc,
                            "combinational loop detected: " + path);
            }
        }
        diag_.throwIfErrors();
        ElabResult r;
        r.top = top->name;
        r.network = bypassBuffers(net_);
        r.network.setModuleName(top->name);
        r.network.ports() = ports_;
        r.network = pruneDeadRegisters(r.network, &r.removedRegisters);
        return r;
    }

  private:
    // ================================================================== constants
    std::optional<int64_t> tryConst(const Ctx& c, const Expr& e) const {
        switch (e.kind) {
            case ExprKind::Number:
                if (e.fill || e.xzMask) return std::nullopt;
                return static_cast<int64_t>(e.value);
            case ExprKind::Ident: {
                auto it = c.params.find(e.name);
                if (it == c.params.end()) return std::nullopt;
                return it->second;
            }
            case ExprKind::Unary: {
                auto a = tryConst(c, *e.ops[0]);
                if (!a) return std::nullopt;
                switch (e.uop) {
                    case UnaryOp::Plus:
                        return a;
                    case UnaryOp::Minus:
                        return -*a;
                    case UnaryOp::BitNot:
                        return ~*a;
                    case UnaryOp::LogicNot:
                        return *a == 0;
                    default:
                        return std::nullopt;
                }
            }
            case ExprKind::Binary: {
                auto a = tryConst(c, *e.ops[0]);
                auto b = tryConst(c, *e.ops[1]);
                if (!a || !b) return std::nullopt;
                int64_t x = *a, y = *b;
                switch (e.bop) {
                    case BinaryOp::Add:
                        return x + y;
                    case BinaryOp::Sub:
                        return x - y;
                    case BinaryOp::Mul:
                        return x * y;
                    case BinaryOp::Div:
                        if (y == 0) return std::nullopt;
                        return x / y;
                    case BinaryOp::Mod:
                        if (y == 0) return std::nullopt;
                        return x % y;
                    case BinaryOp::Pow: {
                        int64_t r = 1;
                        for (int64_t i = 0; i < y && i < 64; ++i) r *= x;
                        return r;
                    }
                    case BinaryOp::BitAnd:
                        return x & y;
                    case BinaryOp::BitOr:
                        return x | y;
                    case BinaryOp::BitXor:
                        return x ^ y;
                    case BinaryOp::LogicAnd:
                        return (x != 0) && (y != 0);
                    case BinaryOp::LogicOr:
                        return (x != 0) || (y != 0);
                    case BinaryOp::Eq:
                    case BinaryOp::CaseEq:
                        return x == y;
                    case BinaryOp::Neq:
                    case BinaryOp::CaseNeq:
                        return x != y;
                    case BinaryOp::Lt:
                        return x < y;
                    case BinaryOp::Le:
                        return x <= y;
                    case BinaryOp::Gt:
                        return x > y;
                    case BinaryOp::Ge:
                        return x >= y;
                    case BinaryOp::Shl:
                        return y >= 63 ? 0 : x << y;
                    case BinaryOp::Shr:
                        return y >= 63 ? 0 : static_cast<int64_t>(static_cast<uint64_t>(x) >> y);
                    default:
                        return std::nullopt;
                }
            }
            case ExprKind::Ternary: {
                auto s = tryConst(c, *e.ops[0]);
                if (!s) return std::nullopt;
                return tryConst(c, *e.ops[*s ? 1 : 2]);
            }
            case ExprKind::Cast: {
                auto a = tryConst(c, *e.ops[0]);
                if (!a) return std::nullopt;
                return a;
            }
            default:
                return std::nullopt;
        }
    }

    std::optional<int64_t> requireConst(const Ctx& c, const Expr& e, const char* what) {
        auto v = tryConst(c, e);
        if (!v)
            diag_.error(
                e.loc, std::string(what) + " must be a constant expression, found '" + exprToString(e) + "'");
        return v;
    }

    // ================================================================== signals
    static std::string bitName(const Signal& s, int off) {
        if (!s.isVector) return s.full;
        int idx = s.msb >= s.lsb ? s.lsb + off : s.lsb - off;
        return s.full + "[" + std::to_string(idx) + "]";
    }
    int offsetOf(const Signal& s, int64_t index) const {  // -1 when out of range
        int64_t off = s.msb >= s.lsb ? index - s.lsb : s.lsb - index;
        if (!s.isVector) return index == 0 ? 0 : -1;
        return (off >= 0 && off < s.width) ? static_cast<int>(off) : -1;
    }

    void buildSignals(Ctx& c, bool isTop) {
        const Module& m = *c.mod;
        // parameters (defaults, then overrides were applied by the caller before this call)
        for (const Decl& d : m.decls) {
            auto it = c.sigs.find(d.name);
            if (it == c.sigs.end()) {
                Signal s;
                s.id = static_cast<int>(sigs_.size());
                s.name = d.name;
                s.full = c.prefix + d.name;
                s.loc = d.loc;
                s.dir = d.dir;
                s.net = d.net;
                s.isSigned = d.isSigned;
                s.isTemp = d.isTemp;
                if (d.msb) {
                    auto hi = requireConst(c, *d.msb, "range bound");
                    auto lo = requireConst(c, *d.lsb, "range bound");
                    if (hi && lo) {
                        s.msb = static_cast<int>(*hi);
                        s.lsb = static_cast<int>(*lo);
                        s.width = std::abs(s.msb - s.lsb) + 1;
                        s.isVector = true;
                        if (s.width > 4096) {
                            diag_.error(d.loc, "vector '" + d.name + "' is too wide");
                            s.width = 1;
                            s.isVector = false;
                            s.msb = s.lsb = 0;
                        }
                    }
                }
                sigs_.push_back(std::move(s));
                c.sigs[d.name] = sigs_.back().id;
                if (d.dir == Direction::Inout)
                    diag_.error(d.loc, "inout port '" + d.name + "' is not supported");
            } else {
                Signal& s = sigs_[static_cast<size_t>(it->second)];
                if (d.dir != Direction::None) {
                    if (s.dir != Direction::None)
                        diag_.error(d.loc, "port '" + d.name + "' is declared more than once");
                    s.dir = d.dir;
                } else if (d.net != NetKind::None && s.net != NetKind::None && d.msb == nullptr && !d.init) {
                    diag_.error(d.loc, "signal '" + d.name + "' is declared more than once");
                } else if (d.dir == Direction::None && s.dir == Direction::None && d.net != NetKind::None &&
                           s.net != NetKind::None) {
                    diag_.error(d.loc, "signal '" + d.name + "' is declared more than once");
                }
                if (d.net != NetKind::None) s.net = d.net;
                if (d.isSigned) s.isSigned = true;
                if (d.msb) {
                    auto hi = requireConst(c, *d.msb, "range bound");
                    auto lo = requireConst(c, *d.lsb, "range bound");
                    if (hi && lo) {
                        int nm = static_cast<int>(*hi), nl = static_cast<int>(*lo);
                        if (s.isVector && (nm != s.msb || nl != s.lsb))
                            diag_.error(d.loc, "conflicting range declarations for '" + d.name + "'");
                        s.msb = nm;
                        s.lsb = nl;
                        s.width = std::abs(nm - nl) + 1;
                        s.isVector = true;
                    }
                }
            }
        }
        for (const std::string& p : m.portOrder) {
            auto it = c.sigs.find(p);
            if (it == c.sigs.end() || sigs_[static_cast<size_t>(it->second)].dir == Direction::None)
                diag_.error(m.loc,
                            "port '" + p + "' of module '" + m.name + "' has no direction declaration");
        }
        // bit storage + placeholders
        std::vector<int> ids;
        for (auto& kv : c.sigs) ids.push_back(kv.second);
        std::sort(ids.begin(), ids.end());
        std::map<std::string, int> portPos;
        for (size_t i = 0; i < m.portOrder.size(); ++i) portPos[m.portOrder[i]] = static_cast<int>(i);
        // top inputs are created in port order so the network input order follows the declaration
        std::vector<int> order = ids;
        if (isTop)
            std::stable_sort(order.begin(), order.end(), [&](int a, int bb) {
                auto pa = portPos.find(sigs_[static_cast<size_t>(a)].name),
                     pb = portPos.find(sigs_[static_cast<size_t>(bb)].name);
                int ia = pa == portPos.end() ? 1 << 20 : pa->second,
                    ib = pb == portPos.end() ? 1 << 20 : pb->second;
                return ia < ib;
            });
        for (int id : order) {
            Signal& s = sigs_[static_cast<size_t>(id)];
            s.bits.assign(static_cast<size_t>(s.width), kInvalidNode);
            s.driver.assign(static_cast<size_t>(s.width), DrvNone);
            s.driverLoc.assign(static_cast<size_t>(s.width), SourceLoc{});
            s.read.assign(static_cast<size_t>(s.width), 0);
            s.isTopPort = isTop && s.dir != Direction::None;
            for (int o = 0; o < s.width; ++o) {
                if (isTop && s.dir == Direction::Input) {
                    s.bits[static_cast<size_t>(o)] = net_.addInput(bitName(s, o), s.loc);
                    s.driver[static_cast<size_t>(o)] = DrvInstance;  // driven by the environment
                } else {
                    NodeId buf =
                        net_.addGate(NodeType::Buffer, std::span<const NodeId>(&kInvalidNode, 1), s.loc);
                    net_.setName(buf, bitName(s, o));
                    s.bits[static_cast<size_t>(o)] = buf;
                }
            }
        }
        if (isTop) {
            for (const std::string& p : m.portOrder) {
                auto it = c.sigs.find(p);
                if (it == c.sigs.end()) continue;
                const Signal& s = sigs_[static_cast<size_t>(it->second)];
                PortInfo pi;
                pi.name = s.name;
                pi.isInput = s.dir == Direction::Input;
                pi.isVector = s.isVector;
                pi.width = s.width;
                pi.msb = s.msb;
                pi.lsb = s.lsb;
                ports_.push_back(pi);
            }
        }
    }

    void finishTop(Ctx& c) {
        for (const std::string& p : c.mod->portOrder) {
            auto it = c.sigs.find(p);
            if (it == c.sigs.end()) continue;
            Signal& s = sigs_[static_cast<size_t>(it->second)];
            if (s.dir != Direction::Output) continue;
            for (int o = 0; o < s.width; ++o)
                net_.addOutput(bitName(s, o), s.bits[static_cast<size_t>(o)], s.loc);
        }
    }

    NodeId readBit(Signal& s, int off) {
        s.read[static_cast<size_t>(off)] = 1;
        if (readSet_) readSet_->insert(s.name);
        if (curState_) {
            auto it = curState_->find({s.id, off});
            if (it != curState_->end()) return it->second;
        }
        return s.bits[static_cast<size_t>(off)];
    }

    void drive(Signal& s, int off, NodeId value, DriverKind kind, SourceLoc loc) {
        size_t o = static_cast<size_t>(off);
        if (s.dir == Direction::Input && kind != DrvInstance) {
            diag_.error(loc, "cannot assign to input port '" + s.name + "'");
            return;
        }
        if (s.driver[o] != DrvNone) {
            diag_.error(loc, "multiple drivers for '" + bitName(s, off) + "'");
            if (s.driverLoc[o].valid()) diag_.note(s.driverLoc[o], "previous driver is here");
            return;
        }
        s.driver[o] = kind;
        s.driverLoc[o] = loc;
        net_.setFanin(s.bits[o], 0, value);
    }

    void checkUndriven() {
        // An undriven bit that is read is only an error when the read can reach an output or a register
        // (e.g. the discarded upper bits of a truncated array word are harmless).
        struct Pending {
            const Signal* sig;
            int off;
            NodeId node;
        };
        std::vector<Pending> readUndriven;
        for (Signal& s : sigs_) {
            if (s.bits.empty()) continue;
            for (int o = 0; o < s.width; ++o) {
                size_t i = static_cast<size_t>(o);
                if (s.driver[i] != DrvNone) continue;
                bool isOutput = s.isTopPort && s.dir == Direction::Output;
                if (isOutput)
                    diag_.error(s.loc, "output '" + bitName(s, o) + "' is never driven");
                else if (s.dir == Direction::Output)
                    diag_.error(s.loc, "signal '" + bitName(s, o) + "' is used but never driven");
                else if (s.read[i])
                    readUndriven.push_back({&s, o, s.bits[i]});
                else
                    diag_.warning(s.loc, "signal '" + bitName(s, o) + "' is never driven (and unused)");
                net_.setFanin(s.bits[i], 0, net_.addConst(false));  // keep the graph well formed
            }
        }
        if (readUndriven.empty()) return;
        std::vector<NodeId> roots(net_.outputs().begin(), net_.outputs().end());
        std::vector<uint8_t> reach(net_.size(), 0);
        for (NodeId id : net_.faninCone(std::span<const NodeId>(roots))) reach[id] = 1;
        for (const Pending& p : readUndriven) {
            if (reach[p.node])
                diag_.error(p.sig->loc, "signal '" + bitName(*p.sig, p.off) + "' is used but never driven");
            else
                diag_.warning(p.sig->loc, "signal '" + bitName(*p.sig, p.off) +
                                              "' is read but never driven (value unused)");
        }
    }

    // ================================================================== bit-vector helpers
    using Bits = std::vector<NodeId>;
    NodeId c0() { return net_.addConst(false); }
    NodeId c1() { return net_.addConst(true); }
    NodeId reduce(NodeType op, const Bits& v) {
        if (v.empty()) return op == NodeType::And ? c1() : c0();
        Bits cur = v;
        while (cur.size() > 1) {
            Bits next;
            for (size_t i = 0; i + 1 < cur.size(); i += 2) next.push_back(b_.mk(op, cur[i], cur[i + 1]));
            if (cur.size() % 2) next.push_back(cur.back());
            cur = std::move(next);
        }
        return cur[0];
    }
    NodeId reduceOr(const Bits& v) { return reduce(NodeType::Or, v); }
    Bits notBits(const Bits& v) {
        Bits r;
        for (NodeId x : v) r.push_back(b_.mkNot(x));
        return r;
    }
    Bits bitwise(NodeType op, const Bits& a, const Bits& bb) {
        Bits r;
        for (size_t i = 0; i < a.size(); ++i) r.push_back(b_.mk(op, a[i], bb[i]));
        return r;
    }
    Bits addBits(const Bits& a, const Bits& bb, NodeId cin) {
        Bits sum;
        NodeId carry = cin;
        for (size_t i = 0; i < a.size(); ++i) {
            NodeId p = b_.mkXor(a[i], bb[i]);
            sum.push_back(b_.mkXor(p, carry));
            if (i + 1 < a.size()) carry = b_.mkOr(b_.mkAnd(a[i], bb[i]), b_.mkAnd(carry, p));
        }
        return sum;
    }
    NodeId eqBits(const Bits& a, const Bits& bb) {
        Bits x;
        for (size_t i = 0; i < a.size(); ++i) x.push_back(b_.mk(NodeType::Xnor, a[i], bb[i]));
        return reduce(NodeType::And, x);
    }
    NodeId ltBits(const Bits& a, const Bits& bb) {  // unsigned a < b, ripple from the LSB
        NodeId lt = c0();
        for (size_t i = 0; i < a.size(); ++i) lt = b_.mkMux(b_.mkXor(a[i], bb[i]), lt, bb[i]);
        return lt;
    }
    Bits muxBits(NodeId sel, const Bits& f, const Bits& t) {
        Bits r;
        for (size_t i = 0; i < f.size(); ++i) r.push_back(b_.mkMux(sel, f[i], t[i]));
        return r;
    }

    // ================================================================== expressions
    Signal* lookup(Ctx& c, const std::string& name, SourceLoc loc, bool report = true) {
        auto it = c.sigs.find(name);
        if (it == c.sigs.end()) {
            if (report) diag_.error(loc, "undeclared signal '" + name + "'");
            return nullptr;
        }
        return &sigs_[static_cast<size_t>(it->second)];
    }

    int selfWidth(Ctx& c, const Expr& e) {
        switch (e.kind) {
            case ExprKind::Number:
                return e.fill ? (e.width ? e.width : 1) : (e.width ? e.width : 32);
            case ExprKind::Ident: {
                auto it = c.sigs.find(e.name);
                if (it != c.sigs.end()) return sigs_[static_cast<size_t>(it->second)].width;
                return 32;  // undeclared (reported during evaluation)
            }
            case ExprKind::BitSelect:
                return 1;
            case ExprKind::PartSelect: {
                auto hi = tryConst(c, *e.ops[0]), lo = tryConst(c, *e.ops[1]);
                if (!hi || !lo) return 1;
                return static_cast<int>(std::abs(*hi - *lo)) + 1;
            }
            case ExprKind::Unary:
                switch (e.uop) {
                    case UnaryOp::Plus:
                    case UnaryOp::Minus:
                    case UnaryOp::BitNot:
                        return selfWidth(c, *e.ops[0]);
                    default:
                        return 1;
                }
            case ExprKind::Binary:
                switch (e.bop) {
                    case BinaryOp::Eq:
                    case BinaryOp::Neq:
                    case BinaryOp::CaseEq:
                    case BinaryOp::CaseNeq:
                    case BinaryOp::WildEq:
                    case BinaryOp::WildNeq:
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
                    case BinaryOp::Pow:
                        return selfWidth(c, *e.ops[0]);
                    default:
                        return std::max(selfWidth(c, *e.ops[0]), selfWidth(c, *e.ops[1]));
                }
            case ExprKind::Ternary:
                return std::max(selfWidth(c, *e.ops[1]), selfWidth(c, *e.ops[2]));
            case ExprKind::Concat: {
                int w = 0;
                for (const auto& o : e.ops) w += selfWidth(c, *o);
                return w;
            }
            case ExprKind::Replicate: {
                auto n = tryConst(c, *e.ops[0]);
                return (n && *n >= 0 ? static_cast<int>(*n) : 1) * selfWidth(c, *e.ops[1]);
            }
            case ExprKind::Cast:
                return e.castWidth ? e.castWidth : selfWidth(c, *e.ops[0]);
            default:
                return 1;  // surface-only forms are removed by the specializer
        }
    }

    /// Verilog expression signedness: an expression is signed only if all its context-determined operands
    /// are.
    bool isSignedExpr(Ctx& c, const Expr& e) {
        switch (e.kind) {
            case ExprKind::Number:
                return e.isSigned && !e.fill;
            case ExprKind::Ident: {
                auto it = c.sigs.find(e.name);
                return it != c.sigs.end() && sigs_[static_cast<size_t>(it->second)].isSigned;
            }
            case ExprKind::Unary:
                return (e.uop == UnaryOp::Plus || e.uop == UnaryOp::Minus || e.uop == UnaryOp::BitNot) &&
                       isSignedExpr(c, *e.ops[0]);
            case ExprKind::Binary:
                switch (e.bop) {
                    case BinaryOp::Add:
                    case BinaryOp::Sub:
                    case BinaryOp::Mul:
                    case BinaryOp::Div:
                    case BinaryOp::Mod:
                    case BinaryOp::BitAnd:
                    case BinaryOp::BitOr:
                    case BinaryOp::BitXor:
                    case BinaryOp::BitXnor:
                        return isSignedExpr(c, *e.ops[0]) && isSignedExpr(c, *e.ops[1]);
                    case BinaryOp::Pow:
                    case BinaryOp::Shl:
                    case BinaryOp::Shr:
                    case BinaryOp::Ashl:
                    case BinaryOp::Ashr:
                        return isSignedExpr(c, *e.ops[0]);
                    default:
                        return false;
                }
            case ExprKind::Ternary:
                return isSignedExpr(c, *e.ops[1]) && isSignedExpr(c, *e.ops[2]);
            case ExprKind::Cast:
                return e.castSign == 1 || (e.castSign == 0 && isSignedExpr(c, *e.ops[0]));
            default:
                return false;
        }
    }

    Bits constBits(uint64_t v, int selfW, size_t W, bool signExt = false) {
        Bits r;
        const bool neg = signExt && selfW > 0 && selfW <= 64 && ((v >> (selfW - 1)) & 1);
        for (size_t i = 0; i < W; ++i) {
            bool bit;
            if (static_cast<int>(i) < selfW)
                bit = i < 64 && ((v >> i) & 1);
            else
                bit = neg;
            r.push_back(bit ? c1() : c0());
        }
        return r;
    }

    /// Evaluates `e` in a context of `W` bits (result has exactly W bits). Operands are extended according to
    /// the signedness of `e` itself.
    Bits eval(Ctx& c, const Expr& e, size_t W) { return evalS(c, e, W, isSignedExpr(c, e)); }

    Bits resizeS(Bits v, size_t W, bool sgn) {
        const NodeId ext = (sgn && !v.empty()) ? v.back() : c0();
        v.resize(W, ext);
        return v;
    }

    /// `sgn`: the type of the enclosing context is signed, so narrower operands are sign-extended.
    Bits evalS(Ctx& c, const Expr& e, size_t W, bool sgn) {
        switch (e.kind) {
            case ExprKind::Number:
                if (e.xzMask)
                    diag_.error(e.loc,
                                "X/Z/? bits are only allowed as wildcards in case labels, '==?' and 'inside' "
                                "(CoreFlow synthesises 2-state logic)");
                if (e.fill) {
                    Bits r;
                    for (size_t i = 0; i < W; ++i)
                        r.push_back((!e.width || static_cast<int>(i) < e.width) && e.value ? c1() : c0());
                    return r;
                }
                return constBits(e.value, e.width ? e.width : 32, W, sgn);
            case ExprKind::Ident: {
                Signal* s = lookup(c, e.name, e.loc);
                if (!s) return Bits(W, c0());
                Bits v;
                for (int o = 0; o < s->width; ++o) v.push_back(readBit(*s, o));
                return resizeS(std::move(v), W, sgn);
            }
            case ExprKind::BitSelect: {
                Signal* s = lookup(c, e.name, e.loc);
                auto idx = requireConst(c, *e.ops[0], "bit-select index");
                if (!s || !idx) return Bits(W, c0());
                int off = offsetOf(*s, *idx);
                if (off < 0) {
                    diag_.error(e.loc, "bit-select index " + std::to_string(*idx) + " is out of range for '" +
                                           e.name + "'");
                    return Bits(W, c0());
                }
                return resizeS(Bits{readBit(*s, off)}, W, false);
            }
            case ExprKind::PartSelect: {
                Signal* s = lookup(c, e.name, e.loc);
                auto hi = requireConst(c, *e.ops[0], "part-select bound");
                auto lo = requireConst(c, *e.ops[1], "part-select bound");
                if (!s || !hi || !lo) return Bits(W, c0());
                if ((s->msb >= s->lsb) != (*hi >= *lo) && *hi != *lo) {
                    diag_.error(e.loc,
                                "part-select direction does not match the declaration of '" + e.name + "'");
                    return Bits(W, c0());
                }
                int a = offsetOf(*s, *hi), bb = offsetOf(*s, *lo);
                if (a < 0 || bb < 0) {
                    diag_.error(e.loc, "part-select is out of range for '" + e.name + "'");
                    return Bits(W, c0());
                }
                Bits v;
                for (int o = std::min(a, bb); o <= std::max(a, bb); ++o) v.push_back(readBit(*s, o));
                return resizeS(std::move(v), W, false);
            }
            case ExprKind::Unary:
                return evalUnary(c, e, W, sgn);
            case ExprKind::Binary:
                return evalBinary(c, e, W, sgn);
            case ExprKind::Ternary: {
                Bits cond = eval(c, *e.ops[0], static_cast<size_t>(selfWidth(c, *e.ops[0])));
                NodeId sel = reduceOr(cond);
                if (net_.type(sel) ==
                    NodeType::Constant)  // statically decided: the other branch is dead code
                    return evalS(c, *e.ops[net_.node(sel).constValue ? 1 : 2], W, sgn);
                Bits t = evalS(c, *e.ops[1], W, sgn), f = evalS(c, *e.ops[2], W, sgn);
                return muxBits(sel, f, t);
            }
            case ExprKind::Concat: {
                Bits v;
                for (auto it = e.ops.rbegin(); it != e.ops.rend(); ++it) {  // last item is the LSB part
                    Bits part = eval(c, **it, static_cast<size_t>(selfWidth(c, **it)));
                    v.insert(v.end(), part.begin(), part.end());
                }
                return resizeS(std::move(v), W, false);
            }
            case ExprKind::Replicate: {
                auto n = requireConst(c, *e.ops[0], "replication count");
                if (!n) return Bits(W, c0());
                if (*n < 0) {
                    diag_.error(e.loc, "replication count must not be negative");
                    return Bits(W, c0());
                }
                if (*n == 0) return resizeS(Bits{}, W, false);  // `{0{x}}` inside a concatenation: no bits
                Bits inner = eval(c, *e.ops[1], static_cast<size_t>(selfWidth(c, *e.ops[1])));
                Bits v;
                for (int64_t i = 0; i < *n; ++i) v.insert(v.end(), inner.begin(), inner.end());
                return resizeS(std::move(v), W, false);
            }
            case ExprKind::Cast: {
                const Expr& in = *e.ops[0];
                const bool innerSigned = isSignedExpr(c, in);
                const size_t cw =
                    e.castWidth ? static_cast<size_t>(e.castWidth) : static_cast<size_t>(selfWidth(c, in));
                Bits v = in.kind == ExprKind::Number && in.fill
                             ? eval(c, in, cw)
                             : eval(c, in, static_cast<size_t>(selfWidth(c, in)));
                v = resizeS(std::move(v), cw, innerSigned);
                const bool castSigned = e.castSign == 1 || (e.castSign == 0 && innerSigned);
                return resizeS(std::move(v), W, sgn && castSigned);
            }
            default:
                diag_.error(e.loc, "internal error: unexpanded construct '" + exprToString(e) + "'");
                return Bits(W, c0());
        }
    }
    Bits resizeTo(Bits v, size_t W) {
        v.resize(W, c0());
        return v;
    }

    Bits evalUnary(Ctx& c, const Expr& e, size_t W, bool sgn) {
        const Expr& a = *e.ops[0];
        switch (e.uop) {
            case UnaryOp::Plus:
                return evalS(c, a, W, sgn);
            case UnaryOp::BitNot:
                return notBits(evalS(c, a, W, sgn));
            case UnaryOp::Minus: {
                Bits v = notBits(evalS(c, a, W, sgn));
                return addBits(v, Bits(W, c0()), c1());
            }
            default:
                break;
        }
        Bits v = eval(c, a, static_cast<size_t>(selfWidth(c, a)));
        NodeId r;
        switch (e.uop) {
            case UnaryOp::LogicNot:
                r = b_.mkNot(reduceOr(v));
                break;
            case UnaryOp::RedAnd:
                r = reduce(NodeType::And, v);
                break;
            case UnaryOp::RedNand:
                r = b_.mkNot(reduce(NodeType::And, v));
                break;
            case UnaryOp::RedOr:
                r = reduceOr(v);
                break;
            case UnaryOp::RedNor:
                r = b_.mkNot(reduceOr(v));
                break;
            case UnaryOp::RedXor:
                r = reduce(NodeType::Xor, v);
                break;
            default:
                r = b_.mkNot(reduce(NodeType::Xor, v));
                break;
        }
        return resizeTo(Bits{r}, W);
    }

    // ---- arithmetic building blocks (all results are W bits, two's complement)
    NodeId constBit(NodeId n, bool v) const {
        return net_.type(n) == NodeType::Constant && net_.node(n).constValue == v;
    }

    Bits mulBits(const Bits& a, const Bits& bb) {
        const size_t W = a.size();
        Bits acc(W, c0());
        for (size_t j = 0; j < W; ++j) {
            if (constBit(bb[j], false)) continue;
            Bits seg(acc.begin() + static_cast<long>(j), acc.end());
            Bits pp;
            for (size_t i = 0; i + j < W; ++i) pp.push_back(b_.mkAnd(a[i], bb[j]));
            Bits sum = addBits(seg, pp, c0());
            for (size_t i = 0; i < sum.size(); ++i) acc[j + i] = sum[i];
        }
        return acc;
    }

    /// Unsigned restoring division of W-bit operands; returns {quotient, remainder}.
    std::pair<Bits, Bits> divModBits(const Bits& a, const Bits& bb) {
        const size_t W = a.size();
        Bits q(W, c0());
        Bits rem(W + 1, c0());
        Bits div = bb;
        div.push_back(c0());  // W+1 bits
        for (size_t k = W; k-- > 0;) {
            Bits sh(W + 1, c0());  // rem = {rem[W-1:0], a[k]}
            sh[0] = a[k];
            for (size_t i = 0; i < W; ++i) sh[i + 1] = rem[i];
            NodeId ge = b_.mkNot(ltBits(sh, div));
            Bits diff = addBits(sh, notBits(div), c1());
            rem = muxBits(ge, sh, diff);
            q[k] = ge;
        }
        rem.resize(W);
        return {q, rem};
    }

    Bits negBits(const Bits& v) { return addBits(notBits(v), Bits(v.size(), c0()), c1()); }

    Bits divModSigned(const Bits& a, const Bits& bb, bool wantMod) {
        const NodeId na = a.back(), nb = bb.back();
        Bits aa = muxBits(na, a, negBits(a)), bbb = muxBits(nb, bb, negBits(bb));
        auto qr = divModBits(aa, bbb);
        if (wantMod)
            return muxBits(na, qr.second, negBits(qr.second));  // remainder takes the dividend's sign
        return muxBits(b_.mkXor(na, nb), qr.first, negBits(qr.first));
    }

    NodeId ltSigned(const Bits& a, const Bits& bb) {
        Bits x = a, y = bb;
        x.back() = b_.mkNot(x.back());
        y.back() = b_.mkNot(y.back());
        return ltBits(x, y);
    }

    Bits evalBinary(Ctx& c, const Expr& e, size_t W, bool sgn) {
        const Expr& l = *e.ops[0];
        const Expr& r = *e.ops[1];
        switch (e.bop) {
            case BinaryOp::Add:
            case BinaryOp::Sub: {
                Bits a = evalS(c, l, W, sgn), bb = evalS(c, r, W, sgn);
                if (e.bop == BinaryOp::Add) return addBits(a, bb, c0());
                return addBits(a, notBits(bb), c1());
            }
            case BinaryOp::Mul:
                return mulBits(evalS(c, l, W, sgn), evalS(c, r, W, sgn));
            case BinaryOp::Div:
            case BinaryOp::Mod: {
                Bits a = evalS(c, l, W, sgn), bb = evalS(c, r, W, sgn);
                const bool wantMod = e.bop == BinaryOp::Mod;
                if (sgn) return divModSigned(a, bb, wantMod);
                auto qr = divModBits(a, bb);
                return wantMod ? qr.second : qr.first;
            }
            case BinaryOp::Pow:
                return evalPow(c, e, W, sgn);
            case BinaryOp::BitAnd:
                return bitwise(NodeType::And, evalS(c, l, W, sgn), evalS(c, r, W, sgn));
            case BinaryOp::BitOr:
                return bitwise(NodeType::Or, evalS(c, l, W, sgn), evalS(c, r, W, sgn));
            case BinaryOp::BitXor:
                return bitwise(NodeType::Xor, evalS(c, l, W, sgn), evalS(c, r, W, sgn));
            case BinaryOp::BitXnor:
                return bitwise(NodeType::Xnor, evalS(c, l, W, sgn), evalS(c, r, W, sgn));
            case BinaryOp::LogicAnd:
            case BinaryOp::LogicOr: {
                NodeId a = reduceOr(eval(c, l, static_cast<size_t>(selfWidth(c, l))));
                const bool isAnd = e.bop == BinaryOp::LogicAnd;
                // short-circuit on a constant left operand: the other side is dead code (e.g. a parameter
                // switch), so it must not count as "read"
                if (net_.type(a) == NodeType::Constant && net_.node(a).constValue != isAnd)
                    return resizeTo(Bits{a}, W);
                NodeId bb = reduceOr(eval(c, r, static_cast<size_t>(selfWidth(c, r))));
                return resizeTo(Bits{e.bop == BinaryOp::LogicAnd ? b_.mkAnd(a, bb) : b_.mkOr(a, bb)}, W);
            }
            case BinaryOp::WildEq:
            case BinaryOp::WildNeq: {
                if (r.kind != ExprKind::Number) {
                    diag_.error(e.loc, "the right operand of '==?' / '!=?' must be a literal");
                    return Bits(W, c0());
                }
                size_t Wc = static_cast<size_t>(std::max(selfWidth(c, l), selfWidth(c, r)));
                Bits a = eval(c, l, Wc);
                Bits pat = constBits(r.value, r.width ? r.width : 32, Wc, false);
                Bits keep;
                for (size_t i = 0; i < Wc; ++i)
                    if (!(i < 64 && ((r.xzMask >> i) & 1)))
                        keep.push_back(b_.mk(NodeType::Xnor, a[i], pat[i]));
                NodeId eq = reduce(NodeType::And, keep);
                return resizeTo(Bits{e.bop == BinaryOp::WildEq ? eq : b_.mkNot(eq)}, W);
            }
            case BinaryOp::Eq:
            case BinaryOp::Neq:
            case BinaryOp::CaseEq:
            case BinaryOp::CaseNeq:
            case BinaryOp::Lt:
            case BinaryOp::Le:
            case BinaryOp::Gt:
            case BinaryOp::Ge: {
                if (e.bop == BinaryOp::CaseEq || e.bop == BinaryOp::CaseNeq)
                    diag_.warning(e.loc, "'===' / '!==' are treated as '==' / '!=' (2-state logic)");
                size_t Wc = static_cast<size_t>(std::max(selfWidth(c, l), selfWidth(c, r)));
                const bool opSigned = isSignedExpr(c, l) && isSignedExpr(c, r);
                Bits a = evalS(c, l, Wc, opSigned), bb = evalS(c, r, Wc, opSigned);
                auto lt = [&](const Bits& x, const Bits& y) {
                    return opSigned ? ltSigned(x, y) : ltBits(x, y);
                };
                NodeId res;
                switch (e.bop) {
                    case BinaryOp::Eq:
                    case BinaryOp::CaseEq:
                        res = eqBits(a, bb);
                        break;
                    case BinaryOp::Neq:
                    case BinaryOp::CaseNeq:
                        res = b_.mkNot(eqBits(a, bb));
                        break;
                    case BinaryOp::Lt:
                        res = lt(a, bb);
                        break;
                    case BinaryOp::Gt:
                        res = lt(bb, a);
                        break;
                    case BinaryOp::Le:
                        res = b_.mkNot(lt(bb, a));
                        break;
                    default:
                        res = b_.mkNot(lt(a, bb));
                        break;
                }
                return resizeTo(Bits{res}, W);
            }
            case BinaryOp::Shl:
            case BinaryOp::Shr:
            case BinaryOp::Ashl:
            case BinaryOp::Ashr:
                return evalShift(c, e, W, sgn);
            default:
                break;
        }
        return Bits(W, c0());
    }

    Bits evalPow(Ctx& c, const Expr& e, size_t W, bool sgn) {
        const Expr& l = *e.ops[0];
        const Expr& r = *e.ops[1];
        auto base = tryConst(c, l);
        if (auto k = tryConst(c, r)) {
            Bits a = evalS(c, l, W, sgn);
            Bits res = constBits(1, 32, W);
            for (int64_t i = 0; i < *k && i < 4096; ++i) res = mulBits(res, a);
            return res;
        }
        if (base && *base == 2) {  // 2 ** n == 1 << n
            Bits one = constBits(1, 32, W);
            Bits amt = eval(c, r, static_cast<size_t>(selfWidth(c, r)));
            Bits cur = one;
            size_t stage = 0;
            for (; stage < amt.size() && (size_t{1} << stage) < W; ++stage) {
                size_t k = size_t{1} << stage;
                Bits shifted(W, c0());
                for (size_t i = k; i < W; ++i) shifted[i] = cur[i - k];
                cur = muxBits(amt[stage], cur, shifted);
            }
            Bits high(amt.begin() + static_cast<long>(std::min(stage, amt.size())), amt.end());
            if (!high.empty()) {
                NodeId big = reduceOr(high);
                for (auto& bit : cur) bit = b_.mkAnd(b_.mkNot(big), bit);
            }
            return cur;
        }
        diag_.error(e.loc, "'**' needs a constant exponent (or the base 2)");
        return Bits(W, c0());
    }

    Bits evalShift(Ctx& c, const Expr& e, size_t W, bool sgn) {
        const bool left = e.bop == BinaryOp::Shl || e.bop == BinaryOp::Ashl;
        const bool arith =
            e.bop == BinaryOp::Ashr && sgn;  // '>>>' shifts in the sign bit only for signed operands
        Bits a = evalS(c, *e.ops[0], W, sgn);
        const NodeId fill = arith ? a.back() : c0();
        if (auto k = tryConst(c, *e.ops[1])) {
            Bits r(W, left ? c0() : fill);
            for (size_t i = 0; i < W; ++i) {
                int64_t src = left ? static_cast<int64_t>(i) - *k : static_cast<int64_t>(i) + *k;
                if (*k >= 0 && src >= 0 && src < static_cast<int64_t>(W))
                    r[i] = a[static_cast<size_t>(src)];
                else if (!left && !(*k >= 0))
                    r[i] = c0();
            }
            return r;
        }
        Bits amt = eval(c, *e.ops[1], static_cast<size_t>(selfWidth(c, *e.ops[1])));
        Bits cur = a;
        size_t stage = 0;
        for (; stage < amt.size() && (size_t{1} << stage) < W; ++stage) {
            size_t k = size_t{1} << stage;
            Bits shifted(W, left ? c0() : fill);
            for (size_t i = 0; i < W; ++i) {
                if (left) {
                    if (i >= k) shifted[i] = cur[i - k];
                } else if (i + k < W)
                    shifted[i] = cur[i + k];
            }
            cur = muxBits(amt[stage], cur, shifted);
        }
        Bits high(amt.begin() + static_cast<long>(std::min(stage, amt.size())), amt.end());
        if (!high.empty()) {  // shifting by >= W gives zero (or the sign for '>>>')
            NodeId big = reduceOr(high);
            for (auto& bit : cur) bit = b_.mkMux(big, bit, left ? c0() : fill);
        }
        return cur;
    }

    // ================================================================== lvalues
    std::vector<BitRef> lvalueBits(Ctx& c, const Expr& e) {
        std::vector<BitRef> out;
        switch (e.kind) {
            case ExprKind::Ident: {
                Signal* s = lookup(c, e.name, e.loc);
                if (!s) return out;
                for (int o = 0; o < s->width; ++o) out.push_back({s->id, o});
                return out;
            }
            case ExprKind::BitSelect: {
                Signal* s = lookup(c, e.name, e.loc);
                auto idx = requireConst(c, *e.ops[0], "bit-select index");
                if (!s || !idx) return out;
                int off = offsetOf(*s, *idx);
                if (off < 0) {
                    diag_.error(e.loc, "bit-select index out of range for '" + e.name + "'");
                    return out;
                }
                out.push_back({s->id, off});
                return out;
            }
            case ExprKind::PartSelect: {
                Signal* s = lookup(c, e.name, e.loc);
                auto hi = requireConst(c, *e.ops[0], "part-select bound");
                auto lo = requireConst(c, *e.ops[1], "part-select bound");
                if (!s || !hi || !lo) return out;
                int a = offsetOf(*s, *hi), bb = offsetOf(*s, *lo);
                if (a < 0 || bb < 0 || a < bb) {
                    diag_.error(e.loc, "invalid part-select on the left-hand side for '" + e.name + "'");
                    return out;
                }
                for (int o = bb; o <= a; ++o) out.push_back({s->id, o});
                return out;
            }
            case ExprKind::Concat:
                for (auto it = e.ops.rbegin(); it != e.ops.rend(); ++it) {
                    auto part = lvalueBits(c, **it);
                    out.insert(out.end(), part.begin(), part.end());
                }
                return out;
            default:
                diag_.error(e.loc, "invalid assignment target '" + exprToString(e) + "'");
                return out;
        }
    }

    // ================================================================== statements
    struct BlockCtx {
        bool seq = false;  // edge-triggered block: a path that does not assign a bit keeps its register value
        State state;       // values seen by readers (blocking semantics)
        State pending;     // non-blocking updates (seq blocks)
        std::set<BitKey> nbKeys, assigned;  // bits written with '<=' / written at all
        std::map<BitKey, NodeId> cond;      // comb blocks: condition under which the bit is assigned
        std::set<std::string> reads, writes;
    };

    void execStmt(Ctx& c, const Stmt& s, BlockCtx& blk) {
        switch (s.kind) {
            case StmtKind::Empty:
                return;
            case StmtKind::For:
            case StmtKind::While:
            case StmtKind::Repeat:
            case StmtKind::Foreach:
            case StmtKind::Call:
            case StmtKind::Return:
            case StmtKind::Break:
            case StmtKind::Continue:
            case StmtKind::DeclStmt:
                throw CoreFlowError("internal error: statement not removed by specialisation");
            case StmtKind::Block:
                for (const auto& st : s.body) execStmt(c, *st, blk);
                return;
            case StmtKind::NonBlocking:
            case StmtKind::Blocking: {
                const bool nb = s.kind == StmtKind::NonBlocking;
                if (nb && !blk.seq) {
                    diag_.error(s.loc,
                                "non-blocking assignment ('<=') in a combinational block; use '=' (or an "
                                "edge-triggered always block)");
                    return;
                }
                auto bits = lvalueBits(c, *s.lhs);
                size_t W = std::max(bits.size(), static_cast<size_t>(selfWidth(c, *s.rhs)));
                Bits v = eval(c, *s.rhs, W);
                for (size_t i = 0; i < bits.size(); ++i) {
                    Signal& sig = sigs_[static_cast<size_t>(bits[i].sig)];
                    if (sig.net != NetKind::Reg && sig.net != NetKind::Logic) {
                        diag_.error(s.loc, "procedural assignment to '" + sig.name +
                                               "' which is not declared as 'reg' (or 'logic')");
                        return;
                    }
                    const BitKey key{bits[i].sig, bits[i].off};
                    if (blk.seq && ((nb && blk.assigned.count(key) && !blk.nbKeys.count(key)) ||
                                    (!nb && blk.nbKeys.count(key)))) {
                        diag_.error(
                            s.loc,
                            "'" + sig.name + "' is assigned with both blocking and non-blocking assignments");
                        return;
                    }
                    if (nb) {
                        blk.pending[key] = v[i];
                        blk.nbKeys.insert(key);
                    } else {
                        blk.state[key] = v[i];
                    }
                    blk.assigned.insert(key);
                    if (!blk.seq) blk.cond[key] = c1();
                    blk.writes.insert(sig.name);
                }
                return;
            }
            case StmtKind::If: {
                NodeId cond = reduceOr(eval(c, *s.cond, static_cast<size_t>(selfWidth(c, *s.cond))));
                execBranch(
                    c, cond, blk, s.loc, [&] { execStmt(c, *s.thenStmt, blk); },
                    [&] {
                        if (s.elseStmt) execStmt(c, *s.elseStmt, blk);
                    });
                return;
            }
            case StmtKind::Case:
                execCase(c, s, blk);
                return;
        }
    }

    void execBranch(Ctx&, NodeId cond, BlockCtx& blk, SourceLoc loc, const std::function<void()>& thenFn,
                    const std::function<void()>& elseFn) {
        if (net_.type(cond) == NodeType::Constant) {  // statically decided
            (net_.node(cond).constValue ? thenFn : elseFn)();
            return;
        }
        BlockCtx pre = blk;
        thenFn();
        BlockCtx thenBlk = std::move(blk);
        blk = pre;
        elseFn();
        BlockCtx& elseBlk = blk;
        BlockCtx merged = pre;
        auto uni = [](auto& dst, const auto& a, const auto& bb) {
            dst.insert(a.begin(), a.end());
            dst.insert(bb.begin(), bb.end());
        };
        uni(merged.reads, thenBlk.reads, elseBlk.reads);
        uni(merged.writes, thenBlk.writes, elseBlk.writes);
        uni(merged.nbKeys, thenBlk.nbKeys, elseBlk.nbKeys);
        uni(merged.assigned, thenBlk.assigned, elseBlk.assigned);
        auto mergeValues = [&](const State& T, const State& E, State& M) {
            std::set<BitKey> keys;
            for (auto& kv : T) keys.insert(kv.first);
            for (auto& kv : E) keys.insert(kv.first);
            for (const BitKey& k : keys) {
                auto ti = T.find(k), ei = E.find(k);
                const bool hasT = ti != T.end(), hasE = ei != E.end();
                if (hasT && hasE) {
                    M[k] =
                        ti->second == ei->second ? ti->second : b_.mkMux(cond, ei->second, ti->second, loc);
                } else if (blk.seq) {  // an unassigned path keeps the register value
                    const Signal& hs = sigs_[static_cast<size_t>(k.first)];
                    NodeId hold = hs.isTemp ? c0() : hs.bits[static_cast<size_t>(k.second)];
                    NodeId tv = hasT ? ti->second : hold, ev = hasE ? ei->second : hold;
                    M[k] = tv == ev ? tv : b_.mkMux(cond, ev, tv, loc);
                } else {  // comb block: the value on the assigned path; the enable is tracked in `cond`
                    M[k] = hasT ? ti->second : ei->second;
                }
            }
        };
        mergeValues(thenBlk.state, elseBlk.state, merged.state);
        mergeValues(thenBlk.pending, elseBlk.pending, merged.pending);
        std::set<BitKey> ckeys;
        for (auto& kv : thenBlk.cond) ckeys.insert(kv.first);
        for (auto& kv : elseBlk.cond) ckeys.insert(kv.first);
        for (const BitKey& k : ckeys) {
            auto ti = thenBlk.cond.find(k), ei = elseBlk.cond.find(k);
            NodeId ct = ti != thenBlk.cond.end() ? ti->second : c0();
            NodeId ce = ei != elseBlk.cond.end() ? ei->second : c0();
            merged.cond[k] = ct == ce ? ct : b_.mkMux(cond, ce, ct, loc);
        }
        blk = std::move(merged);
    }

    void execCase(Ctx& c, const Stmt& s, BlockCtx& blk) {
        size_t Ws = static_cast<size_t>(selfWidth(c, *s.cond));
        for (const auto& it : s.items)
            for (const auto& l : it.labels) Ws = std::max(Ws, static_cast<size_t>(selfWidth(c, *l)));
        Bits subject = eval(c, *s.cond, Ws);
        const CaseItem* deflt = nullptr;
        std::vector<const CaseItem*> items;
        for (const auto& it : s.items) {
            if (it.isDefault) {
                if (deflt) diag_.error(it.loc, "multiple 'default' branches");
                deflt = &it;
            } else
                items.push_back(&it);
        }
        // exhaustive constant labels behave like a default on the last item; coverage is judged on the
        // subject's own width (unsized labels are 32 bits wide but values outside the subject's range never
        // match)
        const size_t Wsub = static_cast<size_t>(selfWidth(c, *s.cond));
        if (!deflt && !items.empty() && Wsub <= 12) {
            std::set<int64_t> seen;
            bool allConst = true;
            for (auto* it : items)
                for (const auto& l : it->labels) {
                    auto v = tryConst(c, *l);
                    if (!v || (l->kind == ExprKind::Number && l->xzMask))
                        allConst = false;
                    else if (*v >= 0 && *v < (int64_t{1} << Wsub))
                        seen.insert(*v);
                }
            if (allConst && seen.size() == (size_t{1} << Wsub)) {
                deflt = items.back();
                items.pop_back();
            }
        }
        std::function<void(size_t)> chain = [&](size_t idx) {
            if (idx == items.size()) {
                if (deflt) execStmt(c, *deflt->body, blk);
                return;
            }
            const CaseItem& item = *items[idx];
            Bits matches;
            for (const auto& l : item.labels) {
                if (l->kind == ExprKind::Number && l->xzMask) {  // casez / casex wildcard label
                    Bits pat = constBits(l->value, l->width ? l->width : 32, Ws, false);
                    Bits keep;
                    for (size_t i = 0; i < Ws; ++i)
                        if (!(i < 64 && ((l->xzMask >> i) & 1)))
                            keep.push_back(b_.mk(NodeType::Xnor, subject[i], pat[i]));
                    matches.push_back(reduce(NodeType::And, keep));
                } else {
                    matches.push_back(eqBits(subject, eval(c, *l, Ws)));
                }
            }
            NodeId cond = reduceOr(matches);
            execBranch(
                c, cond, blk, item.loc, [&] { execStmt(c, *item.body, blk); }, [&] { chain(idx + 1); });
        };
        chain(0);
    }

    // ================================================================== registers
    struct PendingReg {
        std::string name;
        RegKind kind = RegKind::Dff;
        NodeId q = kInvalidNode, d = kInvalidNode, en = kInvalidNode;  // en: latch enable
        int qIdx = -1;
        std::string signal;
        int bit = 0;
        NodeId clk = kInvalidNode;  // placeholder of the clock bit
        bool negEdge = false;
        bool hasRst = false, rstActiveLow = true, rstValue = false;
        NodeId rst = kInvalidNode;
        SourceLoc loc;
    };

    NodeId makeState(const BitKey& key, SourceLoc loc, PendingReg& r) {
        Signal& sig = sigs_[static_cast<size_t>(key.first)];
        r.name = bitName(sig, key.second);
        r.signal = sig.full;
        r.bit = key.second;
        r.loc = loc;
        r.q = net_.addInput(r.name + "$q", loc);
        r.qIdx = static_cast<int>(net_.inputs().size()) - 1;
        drive(sig, key.second, r.q, DrvAlways, loc);
        return r.q;
    }

    static NodeId finalValue(const BlockCtx& b, const BitKey& k, NodeId hold) {
        if (b.nbKeys.count(k)) {
            auto it = b.pending.find(k);
            return it != b.pending.end() ? it->second : hold;
        }
        auto it = b.state.find(k);
        return it != b.state.end() ? it->second : hold;
    }

    /// `if (rst) A else B` where `rst` is one of the block's edge events: returns the reset and the normal
    /// branch.
    bool matchAsyncReset(const Ctx& c, const AlwaysBlock& ab, const Stmt*& resetBranch,
                         const Stmt*& normalBranch, size_t& edgeIdx) {
        const Stmt* st = ab.body.get();
        while (st && st->kind == StmtKind::Block && st->body.size() == 1) st = st->body[0].get();
        if (!st || st->kind != StmtKind::If) return false;
        const Expr* e = st->cond.get();
        bool high = true;  // condition true <=> the signal is 1
        for (;;) {
            if (e->kind == ExprKind::Unary && (e->uop == UnaryOp::LogicNot || e->uop == UnaryOp::BitNot)) {
                high = !high;
                e = e->ops[0].get();
            } else {
                break;
            }
        }
        if (e->kind == ExprKind::Binary && (e->bop == BinaryOp::Eq || e->bop == BinaryOp::Neq)) {
            auto v = tryConst(c, *e->ops[1]);
            if (!v) return false;
            const bool eqOne = (*v != 0) == (e->bop == BinaryOp::Eq);  // cond true <=> signal == 1
            if (!eqOne) high = !high;
            e = e->ops[0].get();
        }
        if (e->kind != ExprKind::Ident && e->kind != ExprKind::BitSelect) return false;
        const std::string key = exprToString(*e);
        for (size_t i = 0; i < ab.edges.size(); ++i) {
            if (exprToString(*ab.edges[i].signal) != key) continue;
            const bool condIsReset = high == ab.edges[i].positive;
            resetBranch = condIsReset ? st->thenStmt.get() : st->elseStmt.get();
            normalBranch = condIsReset ? st->elseStmt.get() : st->thenStmt.get();
            edgeIdx = i;
            return true;
        }
        return false;
    }

    std::optional<NodeId> singleBit(Ctx& c, const Expr& e, const char* what) {
        auto bits = lvalueBits(c, e);
        if (bits.size() != 1) {
            diag_.error(e.loc, std::string(what) + " must be a single bit");
            return std::nullopt;
        }
        return sigs_[static_cast<size_t>(bits[0].sig)].bits[static_cast<size_t>(bits[0].off)];
    }

    void runBlock(Ctx& c, const Stmt& st, BlockCtx& blk) {
        std::set<std::string> reads;
        curState_ = &blk.state;
        readSet_ = &reads;
        execStmt(c, st, blk);
        curState_ = nullptr;
        readSet_ = nullptr;
    }

    void elabSeqBlock(Ctx& c, const AlwaysBlock& ab) {
        if (ab.kind == AlwaysKind::Comb || ab.kind == AlwaysKind::Latch) {
            diag_.error(ab.loc, "edge events are not allowed in always_comb / always_latch");
            return;
        }
        if (ab.edges.size() > 2) {
            diag_.error(
                ab.loc,
                "more than two edge events in a sensitivity list: only one clock and one asynchronous "
                "reset/set are supported");
            return;
        }
        const Stmt *resetBranch = nullptr, *normalBranch = ab.body.get();
        size_t rstEdge = 0;
        const bool haveRst = ab.edges.size() == 2;
        if (haveRst) {
            if (!matchAsyncReset(c, ab, resetBranch, normalBranch, rstEdge)) {
                diag_.error(
                    ab.loc,
                    "a block with two edge events must have the form 'if (<reset>) ... else ...' where "
                    "<reset> tests one of them (asynchronous reset/set)");
                return;
            }
            if (!resetBranch || !normalBranch) {
                diag_.error(ab.loc, "an asynchronous reset needs both the reset branch and an else branch");
                return;
            }
        }
        const EdgeEvent& clkEv = ab.edges[haveRst ? 1 - rstEdge : 0];
        auto clkNode = singleBit(c, *clkEv.signal, "a clock");
        std::optional<NodeId> rstNode;
        if (haveRst) rstNode = singleBit(c, *ab.edges[rstEdge].signal, "an asynchronous reset");
        if (!clkNode || (haveRst && !rstNode)) return;

        BlockCtx normal;
        normal.seq = true;
        runBlock(c, *normalBranch, normal);
        BlockCtx rst;
        rst.seq = true;
        if (haveRst) runBlock(c, *resetBranch, rst);

        std::set<BitKey> keys = normal.assigned;
        keys.insert(rst.assigned.begin(), rst.assigned.end());
        for (const BitKey& key : keys) {
            Signal& sig = sigs_[static_cast<size_t>(key.first)];
            const NodeId hold = sig.bits[static_cast<size_t>(key.second)];
            if (sig.isTemp) {  // a temporary of an inlined function: plain combinational wire, not a register
                auto ti = normal.state.find(key);
                drive(sig, key.second, ti != normal.state.end() ? ti->second : c0(), DrvAlways, ab.loc);
                continue;
            }
            PendingReg r;
            r.kind = RegKind::Dff;
            r.d = finalValue(normal, key, hold);
            r.clk = *clkNode;
            r.negEdge = !clkEv.positive;
            if (haveRst) {
                if (!rst.assigned.count(key)) {
                    diag_.error(ab.loc, "register bit '" + bitName(sig, key.second) +
                                            "' is not assigned in the asynchronous reset branch");
                    continue;
                }
                NodeId rv = finalValue(rst, key, hold);
                if (net_.type(rv) != NodeType::Constant) {
                    diag_.error(ab.loc, "the asynchronous reset value of '" + bitName(sig, key.second) +
                                            "' must be a constant");
                    continue;
                }
                r.hasRst = true;
                r.rst = *rstNode;
                r.rstActiveLow = !ab.edges[rstEdge].positive;
                r.rstValue = net_.node(rv).constValue;
            }
            makeState(key, ab.loc, r);
            pending_.push_back(r);
        }
    }

    void elabAlways(Ctx& c, const AlwaysBlock& ab) {
        if (ab.hasEdge) {
            elabSeqBlock(c, ab);
            return;
        }
        BlockCtx blk;
        std::set<std::string> reads;
        curState_ = &blk.state;
        readSet_ = &reads;
        execStmt(c, *ab.body, blk);
        curState_ = nullptr;
        readSet_ = nullptr;
        if (!ab.star) {
            for (const auto& r : reads)
                if (!blk.writes.count(r) && std::find(ab.level.begin(), ab.level.end(), r) == ab.level.end())
                    diag_.warning(
                        ab.loc,
                        "signal '" + r + "' is read but missing from the sensitivity list; treated as @(*)");
        }
        std::set<std::string> latchNames;
        for (const BitKey& key : blk.assigned) {
            Signal& s = sigs_[static_cast<size_t>(key.first)];
            const NodeId val = blk.state.at(key);
            const NodeId en = blk.cond.at(key);
            if (net_.type(en) == NodeType::Constant && net_.node(en).constValue) {
                drive(s, key.second, val, DrvAlways, ab.loc);
                continue;
            }
            if (!opts_.allowLatches || ab.kind == AlwaysKind::Comb) {
                if (latchNames.insert(s.name).second)
                    diag_.error(
                        ab.loc,
                        "latch inferred for '" + s.name +
                            "': it is not assigned on every path through the always block" +
                            (ab.kind == AlwaysKind::Comb ? " (always_comb must not infer latches)" : ""));
                continue;
            }
            if (latchNames.insert(s.name).second)
                diag_.warning(ab.loc, "latch inferred for '" + s.name + "'");
            PendingReg r;
            r.kind = RegKind::Latch;
            r.d = val;
            r.en = en;
            makeState(key, ab.loc, r);
            pending_.push_back(r);
        }
    }

    /// Adds the D / derived clock / reset / enable pseudo-outputs and fills Network::registers().
    void finalizeRegisters() {
        std::map<NodeId, int> inputIdx;
        for (size_t i = 0; i < net_.inputs().size(); ++i) inputIdx[net_.inputs()[i]] = static_cast<int>(i);
        std::set<NodeId> stateIn;
        for (const PendingReg& p : pending_) stateIn.insert(p.q);
        // Follows buffers and inverters back to a primary input; `inverted` reports the net polarity.
        auto skipBuf = [&](NodeId n) {
            while (net_.type(n) == NodeType::Buffer) n = net_.fanin(n)[0];
            return n;
        };
        auto resolve = [&](NodeId n, const char* what, SourceLoc loc,
                           bool& inverted) -> std::optional<NodeId> {
            inverted = false;
            for (int guard = 0; guard < 100000; ++guard) {
                if (net_.type(n) == NodeType::Buffer) {
                    n = net_.fanin(n)[0];
                } else if (net_.type(n) == NodeType::Not) {
                    inverted = !inverted;
                    n = net_.fanin(n)[0];
                } else if ((net_.type(n) == NodeType::And || net_.type(n) == NodeType::Or ||
                            net_.type(n) == NodeType::Nand || net_.type(n) == NodeType::Nor) &&
                           skipBuf(net_.fanin(n)[0]) ==
                               skipBuf(net_.fanin(n)[1])) {  // tied-input gate = buffer / inverter
                    if (net_.type(n) == NodeType::Nand || net_.type(n) == NodeType::Nor) inverted = !inverted;
                    n = net_.fanin(n)[0];
                } else {
                    break;
                }
            }
            if (net_.type(n) != NodeType::Input || stateIn.count(n)) {
                diag_.error(loc,
                            std::string(what) +
                                " must be a primary input of the top module, optionally inverted (derived or "
                                "gated clocks/resets are not supported)");
                return std::nullopt;
            }
            return n;
        };
        std::map<std::pair<NodeId, std::string>, int> derived;
        auto inverted = [&](NodeId in, const char* tag) -> SigRef {
            auto key = std::make_pair(in, std::string(tag));
            auto it = derived.find(key);
            if (it == derived.end()) {
                net_.addOutput(std::string("$") + tag + ":" + std::string(net_.name(in)), b_.mkNot(in));
                it = derived.emplace(key, static_cast<int>(net_.outputs().size()) - 1).first;
            }
            return SigRef{it->second, true};
        };
        for (const PendingReg& p : pending_) {
            Register r;
            r.name = p.name;
            r.signal = p.signal;
            r.bit = p.bit;
            r.kind = p.kind;
            r.qIn = p.qIdx;
            net_.addOutput(p.name + "$d", p.d, p.loc);
            r.dOut = static_cast<int>(net_.outputs().size()) - 1;
            if (p.kind == RegKind::Latch) {
                net_.addOutput(p.name + "$en", p.en, p.loc);
                r.clk = SigRef{static_cast<int>(net_.outputs().size()) - 1, true};
            } else {
                bool clkInv = false, rstInv = false;
                auto in = resolve(p.clk, "a clock", p.loc, clkInv);
                if (!in) continue;
                r.negEdge = p.negEdge != clkInv;
                r.clk = r.negEdge ? inverted(*in, "clkn") : SigRef{inputIdx[*in], false};
                if (p.hasRst) {
                    auto rin = resolve(p.rst, "an asynchronous reset", p.loc, rstInv);
                    if (!rin) continue;
                    const bool activeLow = p.rstActiveLow != rstInv;  // polarity seen at the primary input
                    r.rst = activeLow ? SigRef{inputIdx[*rin], false} : inverted(*rin, "rstn");
                    r.rstValue = p.rstValue;
                }
            }
            net_.registers().push_back(r);
        }
    }

    // ================================================================== module elaboration
    Ctx* elabModule(const Module& surface, const std::string& prefix, const Instance* inst, Ctx* parent,
                    int depth, bool isTop) {
        if (depth > 32) {
            diag_.error(surface.loc,
                        "module hierarchy too deep (recursive instantiation of '" + surface.name + "'?)");
            return nullptr;
        }
        // parameter overrides (positional or named) of this instance
        std::vector<const ParamDecl*> overridable;
        for (const auto& p : surface.params)
            if (!p.isLocal) overridable.push_back(&p);
        std::map<std::string, int64_t> overrides;
        if (inst && parent) {
            for (size_t i = 0; i < inst->params.size(); ++i) {
                const PortConn& pc = inst->params[i];
                std::string pname = pc.name;
                if (pname.empty()) {
                    if (i >= overridable.size()) {
                        diag_.error(pc.loc, "too many parameter overrides for module '" + surface.name + "'");
                        break;
                    }
                    pname = overridable[i]->name;
                } else if (std::none_of(overridable.begin(), overridable.end(),
                                        [&](auto* p) { return p->name == pname; })) {
                    diag_.error(pc.loc, "module '" + surface.name + "' has no parameter '" + pname + "'");
                    continue;
                }
                if (auto v = requireConst(*parent, *pc.expr, "parameter override")) overrides[pname] = *v;
            }
        }
        // expand generate blocks, loops, functions, typedefs ... for these parameter values
        const size_t errsBefore = diag_.errorCount();
        const Module& m = spec_.specialize(surface, overrides);
        if (diag_.errorCount() > errsBefore) return nullptr;
        ctxs_.push_back(std::make_unique<Ctx>());
        Ctx* c = ctxs_.back().get();
        c->mod = &m;
        c->prefix = prefix;
        c->inst = inst;
        buildSignals(*c, isTop);

        for (const Decl& d : m.decls)
            if (d.init) {
                Signal* s = lookup(*c, d.name, d.loc);
                if (!s) continue;
                if (s->net == NetKind::Reg || s->net == NetKind::Logic) {
                    diag_.error(d.loc, "initial value on variable '" + d.name +
                                           "' is not synthesizable (declare a 'wire', use 'assign', reset "
                                           "it, or pass --ignore-initial)");
                    continue;
                }
                size_t W = std::max<size_t>(static_cast<size_t>(s->width),
                                            static_cast<size_t>(selfWidth(*c, *d.init)));
                Bits v = eval(*c, *d.init, W);
                for (int o = 0; o < s->width; ++o) drive(*s, o, v[static_cast<size_t>(o)], DrvAssign, d.loc);
            }
        for (const ContAssign& a : m.assigns) {
            auto bits = lvalueBits(*c, *a.lhs);
            size_t W = std::max(bits.size(), static_cast<size_t>(selfWidth(*c, *a.rhs)));
            Bits v = eval(*c, *a.rhs, W);
            for (size_t i = 0; i < bits.size(); ++i) {
                Signal& s = sigs_[static_cast<size_t>(bits[i].sig)];
                if (s.net == NetKind::Reg) {
                    diag_.error(a.loc, "continuous assignment to 'reg " + s.name +
                                           "' (use a wire, or assign it in an always block)");
                    break;
                }
                drive(s, bits[i].off, v[i], DrvAssign, a.loc);
            }
        }
        for (const AlwaysBlock& ab : m.always) elabAlways(*c, ab);
        for (const Instance& in : m.instances) elabInstance(*c, in, depth);
        return c;
    }

    void elabInstance(Ctx& parent, const Instance& in, int depth) {
        const Module* cm = design_.find(in.moduleName);
        if (!cm) {
            diag_.error(in.loc, "module '" + in.moduleName + "' is not defined");
            return;
        }
        Ctx* child = elabModule(*cm, parent.prefix + in.instName + ".", &in, &parent, depth + 1, false);
        if (!child) return;
        std::set<std::string> connected;
        for (size_t i = 0; i < in.conns.size(); ++i) {
            const PortConn& pc = in.conns[i];
            std::string port = pc.name;
            if (port.empty()) {
                if (i >= cm->portOrder.size()) {
                    diag_.error(pc.loc, "too many positional connections for module '" + cm->name + "'");
                    break;
                }
                port = cm->portOrder[i];
            }
            auto it = child->sigs.find(port);
            if (it == child->sigs.end() || sigs_[static_cast<size_t>(it->second)].dir == Direction::None) {
                diag_.error(pc.loc, "module '" + cm->name + "' has no port '" + port + "'");
                continue;
            }
            if (!connected.insert(port).second) {
                diag_.error(pc.loc, "port '" + port + "' is connected more than once");
                continue;
            }
            if (!pc.expr) continue;  // explicitly unconnected
            Signal& ps = sigs_[static_cast<size_t>(it->second)];
            if (ps.dir == Direction::Input) {
                size_t W = std::max<size_t>(static_cast<size_t>(ps.width),
                                            static_cast<size_t>(selfWidth(parent, *pc.expr)));
                Bits v = eval(parent, *pc.expr, W);
                for (int o = 0; o < ps.width; ++o)
                    drive(ps, o, v[static_cast<size_t>(o)], DrvInstance, pc.loc);
            } else {
                auto lhs = lvalueBits(parent, *pc.expr);
                if (lhs.size() < static_cast<size_t>(ps.width))
                    diag_.warning(pc.loc, "connection to output port '" + port + "' truncates the port");
                if (lhs.size() > static_cast<size_t>(ps.width))
                    diag_.warning(pc.loc, "output port '" + port +
                                              "' is narrower than its connection; upper bits are 0");
                for (size_t i2 = 0; i2 < lhs.size(); ++i2) {
                    Signal& ls = sigs_[static_cast<size_t>(lhs[i2].sig)];
                    if (ls.net == NetKind::Reg) {
                        diag_.error(pc.loc, "instance output connected to 'reg " + ls.name + "'");
                        break;
                    }
                    NodeId val = i2 < static_cast<size_t>(ps.width) ? ps.bits[i2] : c0();
                    drive(ls, lhs[i2].off, val, DrvInstance, pc.loc);
                }
            }
        }
        for (const std::string& p : cm->portOrder) {
            auto it = child->sigs.find(p);
            if (it == child->sigs.end()) continue;
            const Signal& ps = sigs_[static_cast<size_t>(it->second)];
            if (ps.dir == Direction::Input && !connected.count(p))
                diag_.error(in.loc,
                            "input port '" + p + "' of instance '" + in.instName + "' is not connected");
        }
    }

    const Design& design_;
    Diagnostics& diag_;
    Network net_;
    NetBuilder b_;
    std::deque<Signal> sigs_;
    std::vector<std::unique_ptr<Ctx>> ctxs_;
    std::vector<PortInfo> ports_;
    std::vector<PendingReg> pending_;
    ElabOptions opts_;
    Specializer spec_;
    State* curState_ = nullptr;
    std::set<std::string>* readSet_ = nullptr;
};

}  // namespace

namespace {
void collectInstantiated(const Items& it, std::set<std::string>& out) {
    for (const auto& i : it.instances) out.insert(i.moduleName);
    for (const auto& g : it.gens) {
        if (g.body) collectInstantiated(*g.body, out);
        if (g.elseBody) collectInstantiated(*g.elseBody, out);
        for (const auto& a : g.arms)
            if (a.body) collectInstantiated(*a.body, out);
    }
}
}  // namespace

std::string findTopModule(const Design& design, Diagnostics& diag) {
    std::set<std::string> instantiated;
    for (const auto& m : design.modules) collectInstantiated(m, instantiated);
    std::vector<std::string> tops;
    for (const auto& m : design.modules)
        if (!instantiated.count(m.name)) tops.push_back(m.name);
    if (design.modules.empty()) {
        diag.error({}, "no module found in the input");
        diag.throwIfErrors();
    }
    if (tops.size() == 1) return tops[0];
    std::string list;
    for (const auto& t : tops) list += (list.empty() ? "" : ", ") + t;
    diag.error({}, tops.empty() ? "cannot determine the top module (recursive hierarchy); use --top"
                                : "multiple candidate top modules (" + list + "); use --top to choose one");
    diag.throwIfErrors();
    return {};
}

ElabResult elaborate(const Design& design, const std::string& top, Diagnostics& diag,
                     const ElabOptions& opts) {
    Elaborator e(design, diag, opts);
    return e.run(top);
}

}  // namespace coreflow::frontend
