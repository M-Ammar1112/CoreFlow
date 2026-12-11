#include "coreflow/mapping/mapper.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <numeric>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {
namespace {

struct Match {
    uint32_t cell = 0;
    std::array<uint8_t, 3> pinOfLeaf{0, 0, 0};
    bool tied = false;  // 2-input cell used as an inverter with both pins on the same leaf
    double area = 0, delay = 0;
};

// All assignments of n (<= 3) leaves to distinct pins, written out explicitly.
const std::vector<std::array<uint8_t, 3>>& permutations(unsigned n) {
    static const std::vector<std::array<uint8_t, 3>> kPerms[4] = {
        {{0, 0, 0}},
        {{0, 0, 0}},
        {{0, 1, 0}, {1, 0, 0}},
        {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}},
    };
    return kPerms[n];
}

class MatchIndex {
  public:
    explicit MatchIndex(const Library& lib) {
        for (uint32_t ci = 0; ci < lib.cells.size(); ++ci) {
            const Cell& c = lib.cells[ci];
            const unsigned n = static_cast<unsigned>(c.numInputs());
            if (n <= 3) {
                for (const auto& p : permutations(n)) {  // p[leaf] = pin
                    uint32_t tt = 0;
                    for (uint32_t m = 0; m < (1u << n); ++m) {
                        uint64_t pm = 0;
                        for (unsigned l = 0; l < n; ++l) pm |= static_cast<uint64_t>((m >> l) & 1) << p[l];
                        if ((c.truthTable >> pm) & 1) tt |= 1u << m;
                    }
                    Match mt;
                    mt.cell = ci;
                    mt.area = c.area;
                    mt.delay = c.delay;
                    for (unsigned l = 0; l < n; ++l) mt.pinOfLeaf[l] = p[l];
                    add(n, tt, mt);
                }
            }
            if (n == 2) {  // inverter by tying both pins together
                uint32_t tt = 0;
                for (uint32_t m = 0; m < 2; ++m)
                    if ((c.truthTable >> (m ? 3 : 0)) & 1) tt |= 1u << m;
                if (tt == 1 || tt == 2) {
                    Match mt;
                    mt.cell = ci;
                    mt.area = c.area;
                    mt.delay = c.delay;
                    mt.tied = true;
                    add(1, tt, mt);
                }
            }
        }
    }
    [[nodiscard]] const std::vector<Match>* find(unsigned n, uint32_t tt) const {
        auto it = table_.find({n, tt});
        return it == table_.end() ? nullptr : &it->second;
    }
    [[nodiscard]] bool has(unsigned n, uint32_t tt) const { return find(n, tt) != nullptr; }

  private:
    void add(unsigned n, uint32_t tt, const Match& m) { table_[{n, tt}].push_back(m); }
    std::map<std::pair<unsigned, uint32_t>, std::vector<Match>> table_;
};

uint32_t typeTruthTable(NodeType t) {
    const unsigned n = arity(t);
    uint32_t tt = 0;
    for (uint32_t m = 0; m < (1u << n); ++m)
        if (evalGate(t, m & 1, (m >> 1) & 1, (m >> 2) & 1)) tt |= 1u << m;
    return tt;
}

constexpr NodeType kLogicTypes[] = {NodeType::Not,  NodeType::And, NodeType::Or,   NodeType::Xor,
                                    NodeType::Nand, NodeType::Nor, NodeType::Xnor, NodeType::Mux};

// Alternatives for implementing a gate type from other types; consulted when the library has no direct cell.
struct Alt {
    std::vector<NodeType> needs;
};
const std::vector<Alt>& alternatives(NodeType t) {
    using T = NodeType;
    static const std::map<NodeType, std::vector<Alt>> table = {
        {T::And, {{{T::Nand, T::Not}}, {{T::Nor, T::Not}}, {{T::Or, T::Not}}}},
        {T::Or, {{{T::Nor, T::Not}}, {{T::Nand, T::Not}}, {{T::And, T::Not}}}},
        {T::Nand, {{{T::And, T::Not}}, {{T::Or, T::Not}}, {{T::Nor, T::Not}}}},
        {T::Nor, {{{T::Or, T::Not}}, {{T::And, T::Not}}, {{T::Nand, T::Not}}}},
        {T::Xor, {{{T::Nand}}, {{T::Xnor, T::Not}}, {{T::And, T::Or, T::Not}}}},
        {T::Xnor, {{{T::Nor}}, {{T::Xor, T::Not}}, {{T::And, T::Or, T::Not}}}},
        {T::Mux, {{{T::And, T::Or, T::Not}}, {{T::Nand, T::Not}}, {{T::Nor, T::Not}}}},
    };
    static const std::vector<Alt> none;
    auto it = table.find(t);
    return it == table.end() ? none : it->second;
}

class Legalizer {
  public:
    Legalizer(const MatchIndex& idx, const std::string& libName) {
        for (NodeType t : kLogicTypes) avail_[static_cast<size_t>(t)] = idx.has(arity(t), typeTruthTable(t));
        for (NodeType t : kLogicTypes) impl_[static_cast<size_t>(t)] = avail_[static_cast<size_t>(t)];
        bool changed = true;
        while (changed) {
            changed = false;
            for (NodeType t : kLogicTypes) {
                if (impl_[static_cast<size_t>(t)]) continue;
                const auto& alts = alternatives(t);
                for (size_t a = 0; a < alts.size(); ++a) {
                    bool ok = std::all_of(alts[a].needs.begin(), alts[a].needs.end(),
                                          [&](NodeType n) { return impl_[static_cast<size_t>(n)]; });
                    if (ok) {
                        impl_[static_cast<size_t>(t)] = true;
                        alt_[static_cast<size_t>(t)] = static_cast<int>(a);
                        changed = true;
                        break;
                    }
                }
            }
        }
        for (NodeType t : kLogicTypes)
            if (!impl_[static_cast<size_t>(t)])
                throw CoreFlowError("library '" + libName + "' cannot implement " + toString(t) +
                                    " (not functionally complete)");
    }
    [[nodiscard]] bool needsDecomposition() const {
        return std::any_of(std::begin(kLogicTypes), std::end(kLogicTypes),
                           [&](NodeType t) { return !avail_[static_cast<size_t>(t)]; });
    }
    NodeId emit(NetBuilder& b, NodeType t, NodeId x, NodeId y = kInvalidNode, NodeId z = kInvalidNode) {
        if (avail_[static_cast<size_t>(t)]) return b.mk(t, x, y, z);
        using T = NodeType;
        auto E = [&](NodeType tt, NodeId p, NodeId q = kInvalidNode, NodeId r = kInvalidNode) {
            return emit(b, tt, p, q, r);
        };
        const int a = alt_[static_cast<size_t>(t)];
        switch (t) {
            case T::And:
                return a == 0   ? E(T::Not, E(T::Nand, x, y))
                       : a == 1 ? E(T::Nor, E(T::Not, x), E(T::Not, y))
                                : E(T::Not, E(T::Or, E(T::Not, x), E(T::Not, y)));
            case T::Or:
                return a == 0   ? E(T::Not, E(T::Nor, x, y))
                       : a == 1 ? E(T::Nand, E(T::Not, x), E(T::Not, y))
                                : E(T::Not, E(T::And, E(T::Not, x), E(T::Not, y)));
            case T::Nand:
                return a == 0   ? E(T::Not, E(T::And, x, y))
                       : a == 1 ? E(T::Or, E(T::Not, x), E(T::Not, y))
                                : E(T::Not, E(T::Nor, E(T::Not, x), E(T::Not, y)));
            case T::Nor:
                return a == 0   ? E(T::Not, E(T::Or, x, y))
                       : a == 1 ? E(T::And, E(T::Not, x), E(T::Not, y))
                                : E(T::Not, E(T::Nand, E(T::Not, x), E(T::Not, y)));
            case T::Xor:
                if (a == 0) {
                    NodeId n = E(T::Nand, x, y);
                    return E(T::Nand, E(T::Nand, x, n), E(T::Nand, y, n));
                }
                if (a == 1) return E(T::Not, E(T::Xnor, x, y));
                return E(T::Or, E(T::And, x, E(T::Not, y)), E(T::And, E(T::Not, x), y));
            case T::Xnor:
                if (a == 0) {
                    NodeId n = E(T::Nor, x, y);
                    return E(T::Nor, E(T::Nor, x, n), E(T::Nor, y, n));
                }
                if (a == 1) return E(T::Not, E(T::Xor, x, y));
                return E(T::Or, E(T::And, x, y), E(T::And, E(T::Not, x), E(T::Not, y)));
            case T::Mux:  // x = select, y = data0, z = data1
                if (a == 0) return E(T::Or, E(T::And, x, z), E(T::And, E(T::Not, x), y));
                if (a == 1) return E(T::Nand, E(T::Nand, z, x), E(T::Nand, y, E(T::Not, x)));
                return E(T::Not,
                         E(T::Nor, E(T::Nor, E(T::Not, x), E(T::Not, z)), E(T::Nor, x, E(T::Not, y))));
            default:
                return b.mk(t, x, y, z);
        }
    }

  private:
    bool avail_[16] = {};
    bool impl_[16] = {};
    int alt_[16] = {};
};

// ------------------------------------------------------------------ cuts
struct Cut {
    uint8_t n = 0;
    std::array<NodeId, 3> leaf{kInvalidNode, kInvalidNode, kInvalidNode};
    uint8_t tt = 0;
};

Cut reduceCut(Cut c) {
    for (unsigned v = 0; v < c.n;) {
        bool dep = false;
        for (uint32_t m = 0; m < (1u << c.n); ++m)
            if (!((m >> v) & 1) && (((c.tt >> m) & 1) != ((c.tt >> (m | (1u << v))) & 1))) {
                dep = true;
                break;
            }
        if (dep) {
            ++v;
            continue;
        }
        uint8_t nt = 0;
        for (uint32_t m = 0, k = 0; m < (1u << c.n); ++m) {
            if ((m >> v) & 1) continue;
            if ((c.tt >> m) & 1) nt |= static_cast<uint8_t>(1u << k);
            ++k;
        }
        // note: bits above v shift down by one, which the (m without v) enumeration already encodes
        for (unsigned j = v; j + 1 < c.n; ++j) c.leaf[j] = c.leaf[j + 1];
        c.leaf[c.n - 1] = kInvalidNode;
        --c.n;
        c.tt = nt;
    }
    return c;
}

struct Choice {
    enum class Kind : uint8_t { None, Cell, Alias, Const } kind = Kind::None;
    Cut cut;
    Match match;
    bool constValue = false;
    double flow = 0;  // un-divided area flow
    double arrival = 0;
};

enum class Mode { Direct, Cut };

class Mapper {
  public:
    Mapper(const Network& net, const std::shared_ptr<const Library>& lib, const MatchIndex& idx,
           Objective obj)
        : net_(net), lib_(lib), idx_(idx), obj_(obj) {
        areaRef_ = delayRef_ = 0;
        for (const Cell& c : lib->cells) {
            if (c.area > 0 && (areaRef_ == 0 || c.area < areaRef_)) areaRef_ = c.area;
            if (c.delay > 0 && (delayRef_ == 0 || c.delay < delayRef_)) delayRef_ = c.delay;
        }
        if (areaRef_ == 0) areaRef_ = 1;
        if (delayRef_ == 0) delayRef_ = 1;
    }

    MappedNetlist run(Mode mode) {
        order_ = net_.topologicalOrder();
        enumerateCuts();
        choose(mode);
        return extract();
    }

  private:
    void enumerateCuts() {
        cuts_.assign(net_.size(), {});
        for (NodeId id : order_) {
            const Node& n = net_.node(id);
            if (n.type == NodeType::Input) {
                cuts_[id] = {trivial(id)};
                continue;
            }
            if (n.type == NodeType::Constant) {
                Cut c;
                c.n = 0;
                c.tt = n.constValue ? 1 : 0;
                cuts_[id] = {c};
                continue;
            }
            if (n.type == NodeType::Output) continue;
            std::vector<Cut> list;
            std::vector<const std::vector<Cut>*> fc;
            for (unsigned i = 0; i < n.nfanin; ++i) fc.push_back(&cuts_[n.fanin[i]]);
            std::array<size_t, 3> ix{0, 0, 0};
            const unsigned k = n.nfanin;
            for (ix[0] = 0; ix[0] < fc[0]->size(); ++ix[0])
                for (ix[1] = 0; ix[1] < (k > 1 ? fc[1]->size() : 1); ++ix[1])
                    for (ix[2] = 0; ix[2] < (k > 2 ? fc[2]->size() : 1); ++ix[2]) {
                        Cut merged;
                        std::array<NodeId, 9> all{};
                        size_t cnt = 0;
                        for (unsigned i = 0; i < k; ++i) {
                            const Cut& c = (*fc[i])[ix[i]];
                            for (unsigned j = 0; j < c.n; ++j) all[cnt++] = c.leaf[j];
                        }
                        for (size_t a = 1; a < cnt; ++a)  // insertion sort (at most 9 entries)
                            for (size_t b = a; b > 0 && all[b - 1] > all[b]; --b)
                                std::swap(all[b - 1], all[b]);
                        size_t u = 0;
                        for (size_t a = 0; a < cnt; ++a)
                            if (u == 0 || all[u - 1] != all[a]) all[u++] = all[a];
                        if (u > 3) continue;
                        merged.n = static_cast<uint8_t>(u);
                        for (size_t j = 0; j < u; ++j) merged.leaf[j] = all[j];
                        uint8_t tt = 0;
                        for (uint32_t m = 0; m < (1u << u); ++m) {
                            bool v[3] = {false, false, false};
                            for (unsigned i = 0; i < k; ++i) {
                                const Cut& c = (*fc[i])[ix[i]];
                                uint32_t sub = 0;
                                for (unsigned j = 0; j < c.n; ++j) {
                                    size_t pos = static_cast<size_t>(
                                        std::find(merged.leaf.begin(),
                                                  merged.leaf.begin() + static_cast<long>(u), c.leaf[j]) -
                                        merged.leaf.begin());
                                    sub |= ((m >> pos) & 1u) << j;
                                }
                                v[i] = (c.tt >> sub) & 1;
                            }
                            if (evalGate(n.type, v[0], v[1], v[2])) tt |= static_cast<uint8_t>(1u << m);
                        }
                        merged.tt = tt;
                        merged = reduceCut(merged);
                        bool dup = std::any_of(list.begin(), list.end(), [&](const Cut& o) {
                            return o.n == merged.n && o.leaf == merged.leaf && o.tt == merged.tt;
                        });
                        if (!dup) list.push_back(merged);
                    }
            // Keep every cut the library can implement (they can become the chosen cover) plus a few
            // unmatched ones, which are still useful as building blocks for larger cuts of the fan-outs.
            auto matchable = [&](const Cut& c) {
                return c.n == 0 || (c.n == 1 && c.tt == 0b10) || idx_.has(c.n, c.tt);
            };
            std::stable_sort(list.begin(), list.end(), [&](const Cut& a, const Cut& b) {
                bool ma = matchable(a), mb = matchable(b);
                return ma != mb ? ma : a.n < b.n;
            });
            size_t keepMatch = 0, keepOther = 0;
            std::vector<Cut> kept;
            for (const Cut& c : list) {
                if (matchable(c)) {
                    if (keepMatch++ < 24) kept.push_back(c);
                } else if (keepOther++ < 8)
                    kept.push_back(c);
            }
            list = std::move(kept);
            nonTrivial_[id] = list;
            list.push_back(trivial(id));
            cuts_[id] = std::move(list);
        }
    }

    static Cut trivial(NodeId id) {
        Cut c;
        c.n = 1;
        c.leaf[0] = id;
        c.tt = 0b10;
        return c;
    }

    [[nodiscard]] double score(double flow, double arrival) const {
        switch (obj_) {
            case Objective::Area:
                return flow * 1e6 + arrival;
            case Objective::Delay:
                return arrival * 1e6 + flow;
            default:
                return flow / areaRef_ + arrival / delayRef_;
        }
    }
    [[nodiscard]] double fanoutOf(NodeId id) const {
        return std::max<double>(1.0, static_cast<double>(net_.fanoutCount(id)));
    }
    [[nodiscard]] double leafFlow(NodeId l) const {
        if (net_.type(l) == NodeType::Input || net_.type(l) == NodeType::Constant) return 0;
        return choice_[l].flow / fanoutOf(l);
    }
    [[nodiscard]] double leafArrival(NodeId l) const {
        if (net_.type(l) == NodeType::Input || net_.type(l) == NodeType::Constant) return 0;
        return choice_[l].arrival;
    }

    void choose(Mode mode) {
        choice_.assign(net_.size(), {});
        for (NodeId id : order_) {
            const Node& n = net_.node(id);
            if (!isGate(n.type)) continue;
            Choice best;
            double bestScore = 0;
            auto consider = [&](const Choice& c) {
                double s = score(c.flow, c.arrival);
                if (best.kind == Choice::Kind::None || s < bestScore - 1e-12) {
                    best = c;
                    bestScore = s;
                }
            };
            for (const Cut& cut : nonTrivial_[id]) {
                if (mode == Mode::Direct) {
                    bool direct = true;
                    for (unsigned j = 0; j < cut.n; ++j) {
                        bool isFanin = false;
                        for (unsigned i = 0; i < n.nfanin; ++i) isFanin |= n.fanin[i] == cut.leaf[j];
                        direct &= isFanin;
                    }
                    if (!direct) continue;
                }
                Choice c;
                c.cut = cut;
                double inFlow = 0, inArr = 0;
                for (unsigned j = 0; j < cut.n; ++j) {
                    inFlow += leafFlow(cut.leaf[j]);
                    inArr = std::max(inArr, leafArrival(cut.leaf[j]));
                }
                if (cut.n == 0) {
                    c.kind = Choice::Kind::Const;
                    c.constValue = cut.tt & 1;
                    consider(c);
                } else if (cut.n == 1 && cut.tt == 0b10) {
                    c.kind = Choice::Kind::Alias;
                    c.flow = inFlow * fanoutOf(id);
                    c.arrival = inArr;
                    consider(c);
                } else if (const auto* ms = idx_.find(cut.n, cut.tt)) {
                    for (const Match& m : *ms) {
                        c.kind = Choice::Kind::Cell;
                        c.match = m;
                        c.flow = m.area + inFlow;
                        c.arrival = m.delay + inArr;
                        consider(c);
                    }
                }
            }
            if (best.kind == Choice::Kind::None)
                throw CoreFlowError("technology mapping failed: no library cell matches node " +
                                    std::to_string(id) + " (" + toString(n.type) + ")");
            choice_[id] = best;
        }
    }

    MappedNetlist extract() {
        MappedNetlist nl;
        nl.moduleName = net_.moduleName();
        nl.library = lib_;
        nl.ports = net_.ports();
        std::vector<NetId> netOf(net_.size(), ~0u);
        nl.registers = net_.registers();
        std::vector<int> regOfInput(net_.inputs().size(), -1);
        for (size_t r = 0; r < nl.registers.size(); ++r) {
            const Register& reg = nl.registers[r];
            regOfInput[static_cast<size_t>(reg.qIn)] = static_cast<int>(r);
            SeqKind kind = reg.kind == RegKind::Latch ? SeqKind::Latch
                           : !reg.rst.valid()         ? SeqKind::Dff
                           : reg.rstValue             ? SeqKind::DffSet
                                                      : SeqKind::DffReset;
            int ci = lib_->seqIndex(kind);
            if (ci < 0)
                throw CoreFlowError(std::string("library '") + lib_->name +
                                    "' has no sequential cell of kind '" + toString(kind) +
                                    "' (needed for register '" + reg.name +
                                    "'); add it to the library's \"sequential\" section");
            nl.regCell.push_back(static_cast<uint32_t>(ci));
        }
        for (size_t i = 0; i < net_.inputs().size(); ++i) {
            NodeId in = net_.inputs()[i];
            netOf[in] = regOfInput[i] >= 0 ? nl.addState(std::string(net_.name(in)), regOfInput[i])
                                           : nl.addInput(std::string(net_.name(in)));
        }
        // required nodes
        std::vector<uint8_t> need(net_.size(), 0);
        std::vector<NodeId> st;
        for (NodeId o : net_.outputs()) st.push_back(net_.driverOf(o));
        while (!st.empty()) {
            NodeId id = st.back();
            st.pop_back();
            if (need[id]) continue;
            need[id] = 1;
            if (!isGate(net_.type(id))) continue;
            const Choice& c = choice_[id];
            if (c.kind == Choice::Kind::Cell || c.kind == Choice::Kind::Alias)
                for (unsigned j = 0; j < c.cut.n; ++j) st.push_back(c.cut.leaf[j]);
        }
        for (NodeId id : order_) {
            if (!need[id]) continue;
            const Node& n = net_.node(id);
            if (n.type == NodeType::Constant) {
                netOf[id] = nl.constNet(n.constValue);
                continue;
            }
            if (!isGate(n.type)) continue;
            const Choice& c = choice_[id];
            switch (c.kind) {
                case Choice::Kind::Const:
                    netOf[id] = nl.constNet(c.constValue);
                    break;
                case Choice::Kind::Alias:
                    netOf[id] = netOf[c.cut.leaf[0]];
                    break;
                case Choice::Kind::Cell: {
                    const Cell& cell = lib_->cells[c.match.cell];
                    std::vector<NetId> pins(cell.numInputs(), ~0u);
                    if (c.match.tied) {
                        for (auto& p : pins) p = netOf[c.cut.leaf[0]];
                    } else
                        for (unsigned l = 0; l < c.cut.n; ++l)
                            pins[c.match.pinOfLeaf[l]] = netOf[c.cut.leaf[l]];
                    netOf[id] = nl.addCell(c.match.cell, std::move(pins));
                    break;
                }
                case Choice::Kind::None:
                    break;
            }
        }
        // buffer cell (identity function), if any
        int bufIdx = -1;
        for (size_t i = 0; i < lib_->cells.size(); ++i)
            if (lib_->cells[i].numInputs() == 1 && lib_->cells[i].truthTable == 0b10) {
                bufIdx = static_cast<int>(i);
                break;
            }
        std::vector<uint8_t> used(nl.nets.size() + 4, 0);
        const std::vector<bool> pseudoOut = net_.pseudoOutputMask();
        for (size_t k = 0; k < net_.outputs().size(); ++k) {
            NodeId o = net_.outputs()[k];
            NetId nt = netOf[net_.driverOf(o)];
            if (pseudoOut[k]) {  // register pins accept any net: no buffer needed
                nl.outputs.push_back({std::string(net_.name(o)), nt, true});
                continue;
            }
            const auto kind = nl.nets[nt].kind;
            bool direct = kind == MappedNet::Kind::Cell || kind == MappedNet::Kind::State;
            if ((!direct || used[nt]) && kind != MappedNet::Kind::Const0 && kind != MappedNet::Kind::Const1 &&
                bufIdx >= 0) {
                nt = nl.addCell(static_cast<uint32_t>(bufIdx), {nt});
                used.resize(nl.nets.size() + 4, 0);
            }
            used[nt] = 1;
            nl.outputs.push_back({std::string(net_.name(o)), nt, false});
        }
        nl.assignNames();
        return nl;
    }

    const Network& net_;
    const std::shared_ptr<const Library>& lib_;
    const MatchIndex& idx_;
    Objective obj_;
    double areaRef_ = 1, delayRef_ = 1;
    std::vector<NodeId> order_;
    std::vector<std::vector<Cut>> cuts_;
    std::map<NodeId, std::vector<Cut>> nonTrivial_;
    std::vector<Choice> choice_;
};

}  // namespace

Network legalizeForLibrary(const Network& input, const Library& lib, bool* changed) {
    MatchIndex idx(lib);
    Legalizer lg(idx, lib.name);
    if (changed) *changed = lg.needsDecomposition();
    // Constant normalisation (required for mapping): after this no gate has a constant fan-in, e.g.
    // MUX(s, a, 0) becomes AND(~s, a), so every node's function is a function of real signals only.
    RuleSet norm;
    norm.constFold = norm.muxSimplify = norm.doubleNeg = true;
    Network src = rebuild(input, norm);
    if (!lg.needsDecomposition()) return src;
    Network dst;
    dst.copyInterfaceFrom(src);
    RuleSet rs;
    rs.constFold = rs.doubleNeg = rs.strash = true;
    NetBuilder b(dst, rs);
    std::vector<NodeId> map(src.size(), kInvalidNode);
    for (NodeId in : src.inputs()) map[in] = dst.addInput(std::string(src.name(in)), src.node(in).loc);
    for (NodeId id : src.topologicalOrder()) {
        const Node& n = src.node(id);
        if (n.type == NodeType::Input || n.type == NodeType::Output) continue;
        if (n.type == NodeType::Constant) {
            map[id] = dst.addConst(n.constValue);
            continue;
        }
        if (n.type == NodeType::Buffer) {
            map[id] = map[n.fanin[0]];
            continue;
        }
        NodeId f[3] = {kInvalidNode, kInvalidNode, kInvalidNode};
        for (unsigned i = 0; i < n.nfanin; ++i) f[i] = map[n.fanin[i]];
        map[id] = lg.emit(b, n.type, f[0], f[1], f[2]);
    }
    for (NodeId o : src.outputs())
        dst.addOutput(std::string(src.name(o)), map[src.driverOf(o)], src.node(o).loc);
    dst.eliminateDead();
    return dst.compacted();
}

MapResult mapNetwork(const Network& net, const std::shared_ptr<const Library>& lib, const MapOptions& opts) {
    MapResult r;
    MatchIndex idx(*lib);
    bool changed = false;
    Network legal = legalizeForLibrary(net, *lib, &changed);
    r.stats.decomposed = changed;
    r.stats.gatesBeforeLegalize = net.gateCount();
    r.stats.gatesAfterLegalize = legal.gateCount();
    Mapper mapper(legal, lib, idx, opts.objective);
    MappedNetlist direct = Mapper(legal, lib, idx, opts.objective).run(Mode::Direct);
    MappedNetlist cut = mapper.run(Mode::Cut);
    r.stats.directCost = computeCost(direct);
    r.stats.cutCost = computeCost(cut);
    if (isBetter(r.stats.directCost, r.stats.cutCost, opts.objective)) {
        r.stats.chosenMode = "direct";
        r.netlist = std::move(direct);
    } else {
        r.stats.chosenMode = "cut";
        r.netlist = std::move(cut);
    }
    return r;
}

}  // namespace coreflow
