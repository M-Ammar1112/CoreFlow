#include "coreflow/io/exchange.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

#include "coreflow/ir/builder.hpp"
#include "coreflow/synthesis/aig.hpp"
#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

NetFormat netFormatOfPath(const std::string& path) {
    const auto dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == "blif") return NetFormat::Blif;
    if (ext == "aag" || ext == "aig") return NetFormat::Aiger;
    return NetFormat::Verilog;
}

namespace {

[[noreturn]] void fail(const std::string& file, int line, const std::string& msg) {
    throw CoreFlowError(file + ":" + std::to_string(line) + ": error: " + msg);
}

// =============================================================================== port grouping (shared)
struct PortGroup {
    std::string name;
    bool isVector = false;
    std::vector<std::string> sigs;  // original signal names, LSB first
    [[nodiscard]] std::string bitName(size_t i) const {
        return isVector ? name + "[" + std::to_string(i) + "]" : name;
    }
};

bool plainName(const std::string& s) {
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
    for (char c : s)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$')) return false;
    return true;
}

bool splitIndex(const std::string& s, std::string& base, int& idx) {
    if (s.size() < 4 || s.back() != ']') return false;
    const auto lb = s.rfind('[');
    if (lb == std::string::npos || lb == 0 || lb + 2 > s.size() - 1) return false;
    const std::string digits = s.substr(lb + 1, s.size() - lb - 2);
    if (digits.size() > 6) return false;
    for (char c : digits)
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    base = s.substr(0, lb);
    if (!plainName(base)) return false;
    idx = std::stoi(digits);
    return true;
}

/// `a[0] a[1] a[2]` become one 3-bit port `a`; other bracketed names are flattened (`x[2]` alone -> `x_2`).
std::vector<PortGroup> groupSignals(const std::vector<std::string>& names) {
    std::map<std::string, std::map<int, std::string>> vecs;
    std::set<std::string> plain;
    std::set<std::string> dup;  // bases with a repeated index
    for (const std::string& n : names) {
        std::string base;
        int idx = 0;
        if (splitIndex(n, base, idx)) {
            if (!vecs[base].emplace(idx, n).second) dup.insert(base);
        } else {
            plain.insert(n);
        }
    }
    auto isValid = [&](const std::string& base) {
        if (plain.count(base) || dup.count(base)) return false;
        int k = 0;
        for (const auto& [idx, nm] : vecs.at(base))
            if (idx != k++) return false;
        return true;
    };
    std::set<std::string> taken(plain);
    for (const auto& [base, v] : vecs)
        if (isValid(base)) taken.insert(base);
    std::vector<PortGroup> out;
    std::set<std::string> emitted;
    for (const std::string& n : names) {
        std::string base;
        int idx = 0;
        if (!splitIndex(n, base, idx)) {
            PortGroup g;
            g.name = n;
            g.sigs = {n};
            out.push_back(std::move(g));
            continue;
        }
        if (!emitted.insert(base).second) continue;
        if (isValid(base)) {
            PortGroup g;
            g.name = base;
            g.isVector = true;
            for (const auto& [i, nm] : vecs.at(base)) g.sigs.push_back(nm);
            out.push_back(std::move(g));
        } else {
            for (const auto& [i, nm] : vecs.at(base)) {
                std::string flat = nm;
                for (char& c : flat)
                    if (c == '[') c = '_';
                flat.erase(std::remove(flat.begin(), flat.end(), ']'), flat.end());
                while (taken.count(flat)) flat += "_";
                taken.insert(flat);
                PortGroup g;
                g.name = flat;
                g.sigs = {nm};
                out.push_back(std::move(g));
            }
        }
    }
    return out;
}

// =============================================================================== sequential assembly
// (shared)
struct LatchInfo {
    std::string name;  // register name; Q input is "<name>$q", D output "<name>$d"
    enum class Mode { Rising, Falling, High, Low } mode = Mode::Rising;
    std::string clock;              // Rising/Falling: primary input; High/Low: unused
    NodeId control = kInvalidNode;  // High/Low: the enable signal
    NodeId d = kInvalidNode;
    NodeId q = kInvalidNode;
    int line = 0;
};

/// Creates inputs/outputs/registers of a Network from names and drivers.
class Assembler {
  public:
    Assembler(const std::string& module, const std::string& file)
        : file_(file), b_(net_, RuleSet::lowering()) {
        net_.setModuleName(module);
    }
    Network& net() { return net_; }
    NetBuilder& b() { return b_; }

    /// Primary inputs in port order. Returns signal -> node.
    void addInputs(const std::vector<std::string>& names, std::map<std::string, NodeId>& sig) {
        for (const PortGroup& g : groupSignals(names)) {
            PortInfo p;
            p.name = g.name;
            p.isInput = true;
            p.isVector = g.isVector;
            p.width = static_cast<int>(g.sigs.size());
            p.msb = p.width - 1;
            net_.ports().push_back(p);
            for (size_t i = 0; i < g.sigs.size(); ++i) sig[g.sigs[i]] = net_.addInput(g.bitName(i));
        }
    }
    /// State outputs (Q) of the latches become extra inputs.
    void addStates(std::vector<LatchInfo>& latches) {
        for (LatchInfo& l : latches) l.q = net_.addInput(l.name + "$q");
    }
    void finish(const std::vector<std::string>& outNames, const std::map<std::string, NodeId>& outDriver,
                std::vector<LatchInfo>& latches, const std::map<std::string, NodeId>& inputSig) {
        for (const PortGroup& g : groupSignals(outNames)) {
            PortInfo p;
            p.name = g.name;
            p.isInput = false;
            p.isVector = g.isVector;
            p.width = static_cast<int>(g.sigs.size());
            p.msb = p.width - 1;
            net_.ports().push_back(p);
            for (size_t i = 0; i < g.sigs.size(); ++i) net_.addOutput(g.bitName(i), outDriver.at(g.sigs[i]));
        }
        std::map<NodeId, int> inIdx;
        for (size_t i = 0; i < net_.inputs().size(); ++i) inIdx[net_.inputs()[i]] = static_cast<int>(i);
        std::map<std::string, int> inverted;
        for (LatchInfo& l : latches) {
            Register r;
            r.name = l.name;
            std::string base;
            int idx = 0;
            if (splitIndex(l.name, base, idx)) {
                r.signal = base;
                r.bit = idx;
            } else {
                r.signal = l.name;
            }
            r.qIn = inIdx.at(l.q);
            net_.addOutput(l.name + "$d", l.d);
            r.dOut = static_cast<int>(net_.outputs().size()) - 1;
            if (l.mode == LatchInfo::Mode::High || l.mode == LatchInfo::Mode::Low) {
                r.kind = RegKind::Latch;
                const NodeId en = l.mode == LatchInfo::Mode::High ? l.control : b_.mkNot(l.control);
                net_.addOutput(l.name + "$en", en);
                r.clk = SigRef{static_cast<int>(net_.outputs().size()) - 1, true};
            } else {
                auto it = inputSig.find(l.clock);
                if (it == inputSig.end())
                    fail(file_, l.line,
                         "the clock '" + l.clock + "' of latch '" + l.name + "' must be a primary input");
                const int ci = inIdx.at(it->second);
                if (l.mode == LatchInfo::Mode::Rising) {
                    r.clk = SigRef{ci, false};
                } else {
                    auto inv = inverted.find(l.clock);
                    if (inv == inverted.end()) {
                        net_.addOutput("$clkn:" + l.clock, b_.mkNot(it->second));
                        inv = inverted.emplace(l.clock, static_cast<int>(net_.outputs().size()) - 1).first;
                    }
                    r.clk = SigRef{inv->second, true};
                    r.negEdge = true;
                }
            }
            net_.registers().push_back(r);
        }
    }

  private:
    std::string file_;
    Network net_;
    NetBuilder b_;
};

// =============================================================================== BLIF writer
std::string blifSafe(std::string s) {
    for (char& c : s)
        if (std::isspace(static_cast<unsigned char>(c)) || c == '#' || c == '\\') c = '_';
    return s;
}

void wrapped(std::string& out, const std::string& head, const std::vector<std::string>& items) {
    std::string line = head;
    for (const std::string& it : items) {
        if (line.size() + it.size() + 1 > 78) {
            out += line + " \\\n";
            line = " ";
        }
        line += " " + it;
    }
    out += line + "\n";
}

void rejectAsyncReset(const Network& net, const char* fmt) {
    for (const Register& r : net.registers())
        if (r.rst.valid())
            throw CoreFlowError(
                std::string("register '") + r.name + "' has an asynchronous reset/set, which " + fmt +
                " cannot express; use the structural netlist (netlist.v / netlist.json) instead");
}

}  // namespace

std::string writeBlif(const Network& net) {
    rejectAsyncReset(net, "BLIF");
    const std::vector<bool> pIn = net.pseudoInputMask(), pOut = net.pseudoOutputMask();
    std::set<std::string> used;
    auto uniq = [&](std::string s) {
        s = blifSafe(std::move(s));
        std::string t = s;
        for (int k = 1; !used.insert(t).second; ++k) t = s + "_" + std::to_string(k);
        return t;
    };
    std::vector<std::string> nm(net.size());
    for (size_t i = 0; i < net.inputs().size(); ++i)
        nm[net.inputs()[i]] = uniq(std::string(net.name(net.inputs()[i])));
    std::vector<NodeId> order = net.topologicalOrder();
    for (NodeId id : order) {
        const NodeType t = net.type(id);
        if (t == NodeType::Input || t == NodeType::Output) continue;
        nm[id] = uniq(t == NodeType::Constant ? (net.node(id).constValue ? "const1" : "const0")
                                              : "n" + std::to_string(id));
    }
    std::vector<std::string> ins, outs;
    for (size_t i = 0; i < net.inputs().size(); ++i)
        if (!pIn[i]) ins.push_back(nm[net.inputs()[i]]);
    std::string out = "# Generated by CoreFlow\n.model " + blifSafe(net.moduleName()) + "\n";
    wrapped(out, ".inputs", ins);
    std::set<std::string> outUsed;
    std::vector<std::pair<std::string, NodeId>> outList;
    for (size_t i = 0; i < net.outputs().size(); ++i) {
        if (pOut[i]) continue;
        std::string n = blifSafe(std::string(net.name(net.outputs()[i])));
        if (!outUsed.insert(n).second) throw CoreFlowError("duplicate output name '" + n + "'");
        outs.push_back(n);
        outList.emplace_back(n, net.driverOf(net.outputs()[i]));
    }
    wrapped(out, ".outputs", outs);
    for (const Register& r : net.registers()) {
        const NodeId q = net.inputs()[static_cast<size_t>(r.qIn)];
        const NodeId d = net.driverOf(net.outputs()[static_cast<size_t>(r.dOut)]);
        std::string type, ctl;
        if (r.kind == RegKind::Latch) {
            type = "ah";
            ctl = nm[net.driverOf(net.outputs()[static_cast<size_t>(r.clk.idx)])];
        } else if (!r.clk.viaOutput) {
            type = "re";
            ctl = nm[net.inputs()[static_cast<size_t>(r.clk.idx)]];
        } else {
            type = "fe";  // derived inverted clock: the output driver is NOT(clock input)
            const NodeId inv = net.driverOf(net.outputs()[static_cast<size_t>(r.clk.idx)]);
            ctl = nm[net.fanin(inv)[0]];
        }
        out += ".latch " + nm[d] + " " + nm[q] + " " + type + " " + ctl + " 2\n";
    }
    for (NodeId id : order) {
        const Node& n = net.node(id);
        if (n.type == NodeType::Input || n.type == NodeType::Output) continue;
        if (n.type == NodeType::Constant) {
            out += ".names " + nm[id] + "\n";
            if (n.constValue) out += "1\n";
            continue;
        }
        std::string head = ".names";
        for (unsigned i = 0; i < n.nfanin; ++i) head += " " + nm[n.fanin[i]];
        out += head + " " + nm[id] + "\n";
        switch (n.type) {
            case NodeType::Buffer:
                out += "1 1\n";
                break;
            case NodeType::Not:
                out += "0 1\n";
                break;
            case NodeType::And:
                out += "11 1\n";
                break;
            case NodeType::Or:
                out += "1- 1\n-1 1\n";
                break;
            case NodeType::Xor:
                out += "10 1\n01 1\n";
                break;
            case NodeType::Nand:
                out += "0- 1\n-0 1\n";
                break;
            case NodeType::Nor:
                out += "00 1\n";
                break;
            case NodeType::Xnor:
                out += "11 1\n00 1\n";
                break;
            case NodeType::Mux:  // fan-ins: select, data0, data1
                out += "01- 1\n1-1 1\n";
                break;
            default:
                throw CoreFlowError("BLIF writer: unexpected node type");
        }
    }
    for (const auto& [name, drv] : outList)
        if (nm[drv] != name) out += ".names " + nm[drv] + " " + name + "\n1 1\n";
    out += ".end\n";
    return out;
}

// =============================================================================== BLIF reader
namespace {
struct BlifNames {
    std::vector<std::string> ins;
    std::string out;
    std::vector<std::pair<std::string, char>> rows;
    int line = 0;
};
}  // namespace

Network readBlif(const std::string& text, const std::string& fileName, std::vector<std::string>* warnings) {
    // logical lines: comments stripped, backslash continuations joined
    struct Line {
        int no;
        std::vector<std::string> tok;
    };
    std::vector<Line> lines;
    {
        std::istringstream in(text);
        std::string raw, acc;
        int no = 0, startNo = 0;
        while (std::getline(in, raw)) {
            ++no;
            if (!raw.empty() && raw.back() == '\r') raw.pop_back();
            const auto h = raw.find('#');
            if (h != std::string::npos) raw.erase(h);
            if (acc.empty()) startNo = no;
            const auto last = raw.find_last_not_of(" \t");
            if (last != std::string::npos && raw[last] == '\\') {
                acc += raw.substr(0, last) + " ";
                continue;
            }
            acc += raw;
            std::istringstream ts(acc);
            Line l{startNo, {}};
            std::string t;
            while (ts >> t) l.tok.push_back(t);
            if (!l.tok.empty()) lines.push_back(std::move(l));
            acc.clear();
        }
    }
    std::string model = "top";
    std::vector<std::string> inputs, outputs;
    std::vector<BlifNames> names;
    struct RawLatch {
        std::string d, q, type, ctrl;
        int line;
    };
    std::vector<RawLatch> raw;
    bool sawModel = false, ended = false;
    for (const Line& l : lines) {
        const std::string& d = l.tok[0];
        if (d[0] != '.') {
            if (names.empty()) fail(fileName, l.no, "cover line outside a .names block");
            BlifNames& nn = names.back();
            if (nn.ins.empty()) {
                if (l.tok.size() != 1 || (l.tok[0] != "0" && l.tok[0] != "1"))
                    fail(fileName, l.no, "a constant .names block takes a single '0' or '1' line");
                nn.rows.emplace_back("", l.tok[0][0]);
            } else {
                if (l.tok.size() != 2 || l.tok[0].size() != nn.ins.size() || l.tok[1].size() != 1 ||
                    (l.tok[1][0] != '0' && l.tok[1][0] != '1'))
                    fail(fileName, l.no,
                         "malformed cover line (expected '<cube of " + std::to_string(nn.ins.size()) +
                             " characters> <0|1>')");
                for (char c : l.tok[0])
                    if (c != '0' && c != '1' && c != '-')
                        fail(fileName, l.no, "cube characters must be 0, 1 or -");
                nn.rows.emplace_back(l.tok[0], l.tok[1][0]);
            }
            continue;
        }
        if (ended) fail(fileName, l.no, "content after .end (only one model per file is supported)");
        if (d == ".model") {
            if (sawModel) fail(fileName, l.no, "only one .model per file is supported");
            sawModel = true;
            if (l.tok.size() > 1) model = l.tok[1];
        } else if (d == ".inputs" || d == ".clock") {
            inputs.insert(inputs.end(), l.tok.begin() + 1, l.tok.end());
        } else if (d == ".outputs") {
            outputs.insert(outputs.end(), l.tok.begin() + 1, l.tok.end());
        } else if (d == ".names") {
            if (l.tok.size() < 2) fail(fileName, l.no, ".names needs at least an output");
            BlifNames nn;
            nn.ins.assign(l.tok.begin() + 1, l.tok.end() - 1);
            nn.out = l.tok.back();
            nn.line = l.no;
            names.push_back(std::move(nn));
        } else if (d == ".latch") {
            if (l.tok.size() < 3 || l.tok.size() > 6) fail(fileName, l.no, "malformed .latch");
            RawLatch r{l.tok[1], l.tok[2], "", "", l.no};
            size_t k = 3;
            if (l.tok.size() >= 5) {  // type control [init]
                r.type = l.tok[3];
                r.ctrl = l.tok[4];
                k = 5;
            } else if (l.tok.size() == 4 && l.tok[3] != "0" && l.tok[3] != "1" && l.tok[3] != "2" &&
                       l.tok[3] != "3") {
                fail(fileName, l.no, "malformed .latch (type needs a control signal)");
            }
            if (k < l.tok.size() && warnings && l.tok[k] != "2" && l.tok[k] != "3")
                warnings->push_back(
                    fileName + ":" + std::to_string(l.no) +
                    ": warning: latch initial value ignored (power-up values are not synthesised)");
            raw.push_back(std::move(r));
        } else if (d == ".end") {
            ended = true;
        } else {
            fail(fileName, l.no,
                 "unsupported BLIF construct '" + d +
                     "' (hierarchy, mapped gates, don't-care networks and asynchronous latches are not "
                     "supported)");
        }
    }
    // signals
    std::map<std::string, const BlifNames*> def;
    for (const BlifNames& n : names) {
        if (!def.emplace(n.out, &n).second) fail(fileName, n.line, "signal '" + n.out + "' is defined twice");
    }
    std::set<std::string> inSet(inputs.begin(), inputs.end());
    if (inSet.size() != inputs.size()) fail(fileName, 1, "duplicate name in .inputs");
    for (const BlifNames& n : names)
        if (inSet.count(n.out))
            fail(fileName, n.line, "signal '" + n.out + "' is both an input and defined by .names");
    std::set<std::string> qSet;
    for (const RawLatch& r : raw) {
        if (!qSet.insert(r.q).second || def.count(r.q) || inSet.count(r.q))
            fail(fileName, r.line, "latch output '" + r.q + "' is defined more than once");
    }
    bool needClk = false;
    for (const RawLatch& r : raw)
        if (r.type.empty()) needClk = true;
    std::vector<std::string> realInputs = inputs;
    if (needClk && !inSet.count("clk")) realInputs.push_back("clk");

    Assembler as(model, fileName);
    std::map<std::string, NodeId> inputSig;
    as.addInputs(realInputs, inputSig);
    std::vector<LatchInfo> latches(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        std::string nm = raw[i].q;
        if (nm.size() > 2 && nm.compare(nm.size() - 2, 2, "$q") == 0) nm.erase(nm.size() - 2);
        latches[i].name = nm;
        latches[i].line = raw[i].line;
        const std::string& t = raw[i].type;
        if (t.empty() || t == "re") {
            latches[i].mode = LatchInfo::Mode::Rising;
            latches[i].clock = t.empty() ? "clk" : raw[i].ctrl;
        } else if (t == "fe") {
            latches[i].mode = LatchInfo::Mode::Falling;
            latches[i].clock = raw[i].ctrl;
        } else if (t == "ah" || t == "al") {
            latches[i].mode = t == "ah" ? LatchInfo::Mode::High : LatchInfo::Mode::Low;
        } else {
            fail(fileName, raw[i].line,
                 "unsupported latch type '" + t + "' (re, fe, ah and al are supported)");
        }
    }
    as.addStates(latches);
    std::map<std::string, NodeId> sig = inputSig;
    for (size_t i = 0; i < raw.size(); ++i) sig[raw[i].q] = latches[i].q;
    NetBuilder& b = as.b();
    auto build = [&](const BlifNames& n) {
        if (n.ins.empty()) {
            bool v = false;
            for (const auto& r : n.rows) v = r.second == '1';
            return b.constant(v);
        }
        if (n.rows.empty()) return b.constant(false);
        const char val = n.rows[0].second;
        NodeId any = kInvalidNode;
        for (const auto& [cube, v] : n.rows) {
            if (v != val) fail(fileName, n.line, "cover of '" + n.out + "' mixes on-set and off-set rows");
            NodeId term = kInvalidNode;
            for (size_t i = 0; i < cube.size(); ++i) {
                if (cube[i] == '-') continue;
                NodeId lit = sig.at(n.ins[i]);
                if (cube[i] == '0') lit = b.mkNot(lit);
                term = term == kInvalidNode ? lit : b.mkAnd(term, lit);
            }
            if (term == kInvalidNode) term = b.constant(true);
            any = any == kInvalidNode ? term : b.mkOr(any, term);
        }
        return val == '1' ? any : b.mkNot(any);
    };
    enum { White = 0, Grey = 1, Black = 2 };
    std::map<std::string, int> state;
    auto resolve = [&](const std::string& root, int line) {
        std::vector<std::string> st{root};
        while (!st.empty()) {
            const std::string cur = st.back();
            if (sig.count(cur)) {
                st.pop_back();
                continue;
            }
            auto it = def.find(cur);
            if (it == def.end()) fail(fileName, line, "signal '" + cur + "' is used but never defined");
            int& s = state[cur];
            if (s == White) {
                s = Grey;
                for (const std::string& in : it->second->ins) {
                    if (sig.count(in)) continue;
                    if (state[in] == Grey)
                        fail(fileName, it->second->line, "combinational loop through '" + in + "'");
                    st.push_back(in);
                }
            } else {
                sig[cur] = build(*it->second);
                state[cur] = Black;
                st.pop_back();
            }
        }
        return sig.at(root);
    };
    std::map<std::string, NodeId> outDriver;
    for (const std::string& o : outputs) outDriver[o] = resolve(o, 1);
    for (size_t i = 0; i < raw.size(); ++i) {
        latches[i].d = resolve(raw[i].d, raw[i].line);
        if (latches[i].mode == LatchInfo::Mode::High || latches[i].mode == LatchInfo::Mode::Low)
            latches[i].control = resolve(raw[i].ctrl, raw[i].line);
    }
    std::set<std::string> outSet(outputs.begin(), outputs.end());
    if (outSet.size() != outputs.size()) fail(fileName, 1, "duplicate name in .outputs");
    as.finish(outputs, outDriver, latches, inputSig);
    return std::move(as.net());
}

// =============================================================================== AIGER
namespace {

void putVarint(std::string& out, uint32_t x) {
    while (x & ~0x7fu) {
        out += static_cast<char>((x & 0x7f) | 0x80);
        x >>= 7;
    }
    out += static_cast<char>(x);
}

}  // namespace

std::string writeAiger(const Network& net, bool binary) {
    rejectAsyncReset(net, "AIGER");
    for (const Register& r : net.registers())
        if (r.kind == RegKind::Latch || r.negEdge)
            throw CoreFlowError(
                "register '" + r.name +
                "' is a level-sensitive latch or falling-edge flip-flop, which AIGER cannot express (one "
                "implicit rising-edge clock only); use BLIF or the structural netlist instead");
    const Aig g = Aig::fromNetwork(net);
    const std::vector<bool> pIn = net.pseudoInputMask(), pOut = net.pseudoOutputMask();
    // variables: PIs, then latches, then reachable ANDs in construction order (children first)
    std::vector<uint32_t> newVar(g.numVars(), 0);
    uint32_t next = 1;
    std::vector<size_t> piIdx;
    for (size_t i = 0; i < g.inputVars().size(); ++i)
        if (!pIn[i]) {
            newVar[g.inputVars()[i]] = next++;
            piIdx.push_back(i);
        }
    for (const Register& r : net.registers()) newVar[g.inputVars()[static_cast<size_t>(r.qIn)]] = next++;
    const uint32_t numIn = static_cast<uint32_t>(piIdx.size()),
                   numLatch = static_cast<uint32_t>(net.registers().size());
    std::vector<Lit> roots;
    std::vector<size_t> outIdx;
    for (size_t i = 0; i < g.outputs().size(); ++i)
        if (!pOut[i]) {
            roots.push_back(g.outputs()[i].lit);
            outIdx.push_back(i);
        }
    for (const Register& r : net.registers()) roots.push_back(g.outputs()[static_cast<size_t>(r.dOut)].lit);
    std::vector<uint8_t> reach(g.numVars(), 0);
    {
        std::vector<uint32_t> st;
        for (Lit l : roots) st.push_back(litVar(l));
        while (!st.empty()) {
            const uint32_t v = st.back();
            st.pop_back();
            if (v == 0 || reach[v]) continue;
            reach[v] = 1;
            if (g.isAnd(v)) {
                st.push_back(litVar(g.fanin0(v)));
                st.push_back(litVar(g.fanin1(v)));
            }
        }
    }
    std::vector<uint32_t> ands;
    for (uint32_t v = 1; v < g.numVars(); ++v)
        if (g.isAnd(v) && reach[v]) {
            newVar[v] = next++;
            ands.push_back(v);
        }
    auto lit = [&](Lit l) -> uint32_t { return 2 * newVar[litVar(l)] + (litIsCompl(l) ? 1u : 0u); };
    const uint32_t maxVar = next - 1;
    std::string out = std::string(binary ? "aig " : "aag ") + std::to_string(maxVar) + " " +
                      std::to_string(numIn) + " " + std::to_string(numLatch) + " " +
                      std::to_string(roots.size() - numLatch) + " " + std::to_string(ands.size()) + "\n";
    if (!binary)
        for (uint32_t k = 0; k < numIn; ++k) out += std::to_string(2 * (k + 1)) + "\n";
    for (uint32_t k = 0; k < numLatch; ++k) {
        const uint32_t nxt = lit(roots[roots.size() - numLatch + k]);
        out += (binary ? "" : std::to_string(2 * (numIn + k + 1)) + " ") + std::to_string(nxt) + "\n";
    }
    for (size_t k = 0; k < roots.size() - numLatch; ++k) out += std::to_string(lit(roots[k])) + "\n";
    for (uint32_t v : ands) {
        uint32_t lhs = 2 * newVar[v], a = lit(g.fanin0(v)), b = lit(g.fanin1(v));
        if (a < b) std::swap(a, b);
        if (binary) {
            putVarint(out, lhs - a);
            putVarint(out, a - b);
        } else {
            out += std::to_string(lhs) + " " + std::to_string(a) + " " + std::to_string(b) + "\n";
        }
    }
    for (uint32_t k = 0; k < numIn; ++k)
        out += "i" + std::to_string(k) + " " + std::string(net.name(net.inputs()[piIdx[k]])) + "\n";
    for (uint32_t k = 0; k < numLatch; ++k)
        out += "l" + std::to_string(k) + " " + net.registers()[k].name + "\n";
    for (size_t k = 0; k < outIdx.size(); ++k)
        out += "o" + std::to_string(k) + " " + std::string(net.name(net.outputs()[outIdx[k]])) + "\n";
    out += "c\nGenerated by CoreFlow";
    if (numLatch) out += "; latches share one implicit rising-edge clock, initial values are not specified";
    out += "\n";
    return out;
}

Network readAiger(const std::string& bytes, const std::string& fileName, std::vector<std::string>* warnings) {
    size_t pos = 0;
    int lineNo = 0;
    auto getLine = [&](std::string& s) {
        if (pos >= bytes.size()) return false;
        const size_t e = bytes.find('\n', pos);
        s = bytes.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        if (!s.empty() && s.back() == '\r') s.pop_back();
        pos = e == std::string::npos ? bytes.size() : e + 1;
        ++lineNo;
        return true;
    };
    std::string line;
    if (!getLine(line)) fail(fileName, 1, "empty file");
    std::istringstream hs(line);
    std::string magic;
    uint64_t M = 0, I = 0, L = 0, O = 0, A = 0;
    hs >> magic >> M >> I >> L >> O >> A;
    if (!hs || (magic != "aag" && magic != "aig"))
        fail(fileName, 1, "not an AIGER file (expected 'aag M I L O A' or 'aig M I L O A')");
    uint64_t extra = 0, tmp = 0;
    while (hs >> tmp) extra += tmp;
    if (extra) fail(fileName, 1, "AIGER bad-state/constraint/justice/fairness sections are not supported");
    const bool binary = magic == "aig";
    if (binary ? M != I + L + A : M < I + L + A)
        fail(fileName, 1, "inconsistent header: M must equal I + L + A (binary) or be at least that (ASCII)");
    if (M > (1u << 28)) fail(fileName, 1, "file too large");
    auto parseLits = [&](size_t n, std::vector<std::vector<uint64_t>>& v, size_t cols) {
        for (size_t i = 0; i < n; ++i) {
            if (!getLine(line)) fail(fileName, lineNo + 1, "unexpected end of file");
            std::istringstream ls(line);
            std::vector<uint64_t> row;
            uint64_t x = 0;
            while (ls >> x) row.push_back(x);
            if (row.size() < cols) fail(fileName, lineNo, "malformed line");
            v.push_back(std::move(row));
        }
    };
    std::vector<std::vector<uint64_t>> inL, latL, outL, andL;
    if (!binary) parseLits(I, inL, 1);
    parseLits(L, latL, binary ? 1 : 2);
    parseLits(O, outL, 1);
    if (!binary) {
        parseLits(A, andL, 3);
    } else {
        for (uint64_t i = 0; i < A; ++i) {
            const uint64_t lhs = 2 * (I + L + 1 + i);
            uint64_t d[2];
            for (int k = 0; k < 2; ++k) {
                uint64_t x = 0;
                int shift = 0;
                for (;;) {
                    if (pos >= bytes.size())
                        fail(fileName, lineNo + 1, "unexpected end of file in the AND section");
                    const unsigned char c = static_cast<unsigned char>(bytes[pos++]);
                    x |= static_cast<uint64_t>(c & 0x7f) << shift;
                    if (!(c & 0x80)) break;
                    shift += 7;
                    if (shift > 35) fail(fileName, lineNo + 1, "malformed AND section");
                }
                d[k] = x;
            }
            if (d[0] > lhs || d[1] > lhs - d[0]) fail(fileName, lineNo + 1, "malformed AND section");
            const uint64_t r0 = lhs - d[0];
            andL.push_back({lhs, r0, r0 - d[1]});
        }
    }
    // symbol table
    std::map<std::string, std::string> sym;
    while (getLine(line)) {
        if (line == "c") break;
        if (line.empty()) continue;
        const auto sp = line.find(' ');
        if (sp == std::string::npos || sp < 2) continue;
        sym[line.substr(0, sp)] = line.substr(sp + 1);
    }
    auto symName = [&](char kind, size_t k, const std::string& dflt) {
        auto it = sym.find(std::string(1, kind) + std::to_string(k));
        return it == sym.end() ? dflt : it->second;
    };
    std::vector<std::string> inNames, outNames;
    for (size_t k = 0; k < I; ++k) inNames.push_back(symName('i', k, "i" + std::to_string(k)));
    for (size_t k = 0; k < O; ++k) outNames.push_back(symName('o', k, "o" + std::to_string(k)));
    {
        std::set<std::string> a(inNames.begin(), inNames.end()), b(outNames.begin(), outNames.end());
        if (a.size() != inNames.size() || b.size() != outNames.size())
            fail(fileName, 1, "duplicate symbol names");
    }
    std::vector<LatchInfo> latches(L);
    for (size_t k = 0; k < L; ++k) {
        latches[k].name = symName('l', k, "l" + std::to_string(k));
        latches[k].mode = LatchInfo::Mode::Rising;
        latches[k].clock = "clk";
    }
    std::vector<std::string> realInputs = inNames;
    if (L && std::find(inNames.begin(), inNames.end(), "clk") == inNames.end()) realInputs.push_back("clk");
    if (L && warnings)
        warnings->push_back(fileName +
                            ": warning: AIGER has no clock: all latches use the rising edge of input 'clk'; "
                            "initial values are ignored");

    std::string mod = fileName;
    if (const auto sl = mod.find_last_of("/\\"); sl != std::string::npos) mod.erase(0, sl + 1);
    if (const auto dt = mod.rfind('.'); dt != std::string::npos) mod.erase(dt);
    for (char& c : mod)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) c = '_';
    if (mod.empty() || std::isdigit(static_cast<unsigned char>(mod[0]))) mod = "m_" + mod;
    Assembler as(mod, fileName);
    std::map<std::string, NodeId> inputSig;
    as.addInputs(realInputs, inputSig);
    as.addStates(latches);
    NetBuilder& b = as.b();
    std::vector<NodeId> node(M + 1, kInvalidNode), neg(M + 1, kInvalidNode);
    node[0] = b.constant(false);
    for (size_t k = 0; k < I; ++k) {
        const uint64_t lit = binary ? 2 * (k + 1) : inL[k][0];
        if (lit < 2 || (lit & 1) || lit / 2 > M)
            fail(fileName, static_cast<int>(2 + k), "invalid input literal");
        node[lit / 2] = inputSig.at(inNames[k]);
    }
    for (size_t k = 0; k < L; ++k) {
        const uint64_t lit = binary ? 2 * (I + k + 1) : latL[k][0];
        if (lit < 2 || (lit & 1) || lit / 2 > M)
            fail(fileName, static_cast<int>(2 + I + k), "invalid latch literal");
        node[lit / 2] = latches[k].q;
    }
    std::vector<int64_t> andOf(M + 1, -1);
    for (size_t i = 0; i < andL.size(); ++i) {
        const auto& r = andL[i];
        if ((r[0] & 1) || r[0] / 2 > M || r[0] < 2) fail(fileName, 1, "invalid AND literal");
        andOf[r[0] / 2] = static_cast<int64_t>(i);
    }
    std::vector<uint8_t> visit(M + 1, 0);
    std::function<NodeId(uint64_t, int)> get;
    // AND gates may be listed in any order in an ASCII file: resolve dependencies with an explicit stack
    auto resolveVar = [&](uint64_t root, int ln) {
        std::vector<uint64_t> st{root};
        while (!st.empty()) {
            const uint64_t v = st.back();
            if (v > M) fail(fileName, ln, "literal out of range");
            if (node[v] != kInvalidNode) {
                st.pop_back();
                continue;
            }
            if (andOf[v] < 0)
                fail(fileName, ln, "literal " + std::to_string(2 * v) + " is used but never defined");
            const auto& r = andL[static_cast<size_t>(andOf[v])];
            if (visit[v] == 0) {
                visit[v] = 1;
                for (size_t k = 1; k <= 2; ++k) {
                    const uint64_t c = r[k] / 2;
                    if (c > M) fail(fileName, ln, "literal out of range");
                    if (node[c] != kInvalidNode) continue;
                    if (visit[c] == 1) fail(fileName, ln, "combinational loop in the AND gates");
                    st.push_back(c);
                }
            } else {
                node[v] = b.mkAnd(get(r[1], ln), get(r[2], ln));
                st.pop_back();
            }
        }
    };
    get = [&](uint64_t l, int ln) -> NodeId {
        resolveVar(l / 2, ln);
        if (!(l & 1)) return node[l / 2];
        NodeId& n = neg[l / 2];
        if (n == kInvalidNode) n = b.mkNot(node[l / 2]);
        return n;
    };
    std::map<std::string, NodeId> outDriver;
    for (size_t k = 0; k < O; ++k) outDriver[outNames[k]] = get(outL[k][0], 1);
    for (size_t k = 0; k < L; ++k) latches[k].d = get(binary ? latL[k][0] : latL[k][1], 1);
    as.finish(outNames, outDriver, latches, inputSig);
    return std::move(as.net());
}

Network readNetworkFile(const std::string& path, std::vector<std::string>* warnings) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw CoreFlowError("cannot open '" + path + "'");
    std::stringstream ss;
    ss << in.rdbuf();
    switch (netFormatOfPath(path)) {
        case NetFormat::Blif:
            return readBlif(ss.str(), path, warnings);
        case NetFormat::Aiger:
            return readAiger(ss.str(), path, warnings);
        case NetFormat::Verilog:
            break;
    }
    throw CoreFlowError("'" + path + "' is not a .blif, .aag or .aig file");
}

// =============================================================================== Yosys JSON
Json writeYosysJson(const MappedNetlist& nl) {
    auto bit = [&](NetId n) -> Json {
        const MappedNet& m = nl.nets[n];
        if (m.kind == MappedNet::Kind::Const0) return Json("0");
        if (m.kind == MappedNet::Kind::Const1) return Json("1");
        return Json(static_cast<int64_t>(n) + 2);
    };
    auto bits = [&](std::initializer_list<NetId> ids) {
        Json a = Json::array();
        for (NetId n : ids) a.push(bit(n));
        return a;
    };
    Json mod = Json::object();
    {
        Json attrs = Json::object();
        attrs["top"] = 1;
        attrs["src"] = "CoreFlow";
        mod["attributes"] = std::move(attrs);
    }
    // ports: inputs in order, outputs in order (pseudo state ports are internal)
    Json ports = Json::object();
    std::set<std::string> portBitNames;
    {
        size_t inPos = 0, outPos = 0;
        std::vector<NetId> realIn;
        for (NetId n : nl.inputs)
            if (nl.nets[n].kind != MappedNet::Kind::State) realIn.push_back(n);
        std::vector<NetId> realOut;
        for (const auto& o : nl.outputs)
            if (!o.pseudo) realOut.push_back(o.net);
        for (const PortInfo& p : nl.ports) {
            Json jp = Json::object();
            jp["direction"] = p.isInput ? "input" : "output";
            Json bs = Json::array();
            for (int i = 0; i < p.width; ++i) {
                const NetId n = p.isInput ? realIn.at(inPos++) : realOut.at(outPos++);
                bs.push(bit(n));
                portBitNames.insert(nl.nets[n].name);
            }
            jp["bits"] = std::move(bs);
            ports[p.name] = std::move(jp);
        }
    }
    mod["ports"] = std::move(ports);
    Json cells = Json::object();
    for (const MappedCell& c : nl.cells) {
        const Cell& lc = nl.cellOf(c);
        Json jc = Json::object();
        jc["hide_name"] = 0;
        jc["type"] = lc.name;
        jc["parameters"] = Json::object();
        jc["attributes"] = Json::object();
        Json dirs = Json::object(), conns = Json::object();
        for (size_t i = 0; i < c.inputs.size(); ++i) {
            dirs[lc.inputs[i]] = "input";
            conns[lc.inputs[i]] = bits({c.inputs[i]});
        }
        dirs[lc.output] = "output";
        conns[lc.output] = bits({c.output});
        jc["port_directions"] = std::move(dirs);
        jc["connections"] = std::move(conns);
        cells[c.name] = std::move(jc);
    }
    for (size_t i = 0; i < nl.registers.size(); ++i) {
        const Register& r = nl.registers[i];
        const SeqCell& sc = nl.library->seqCells[nl.regCell[i]];
        Json jc = Json::object();
        jc["hide_name"] = 0;
        jc["type"] = sc.name;
        jc["parameters"] = Json::object();
        jc["attributes"] = Json::object();
        Json dirs = Json::object(), conns = Json::object();
        dirs[sc.dPin()] = "input";
        conns[sc.dPin()] = bits({nl.outputs[static_cast<size_t>(r.dOut)].net});
        dirs[sc.clkPin()] = "input";
        conns[sc.clkPin()] = bits({nl.netOf(r.clk)});
        if (r.rst.valid()) {
            dirs[sc.rstPin()] = "input";
            conns[sc.rstPin()] = bits({nl.netOf(r.rst)});
        }
        dirs[sc.qPin()] = "output";
        conns[sc.qPin()] = bits({nl.inputs[static_cast<size_t>(r.qIn)]});
        jc["port_directions"] = std::move(dirs);
        jc["connections"] = std::move(conns);
        cells[nl.regInst[i]] = std::move(jc);
    }
    mod["cells"] = std::move(cells);
    Json netnames = Json::object();
    for (const PortInfo& p : nl.ports) {
        Json nn = Json::object();
        nn["hide_name"] = 0;
        nn["bits"] = mod["ports"][p.name]["bits"];
        nn["attributes"] = Json::object();
        netnames[p.name] = std::move(nn);
    }
    for (size_t n = 0; n < nl.nets.size(); ++n) {
        const MappedNet& m = nl.nets[n];
        if (m.kind == MappedNet::Kind::Const0 || m.kind == MappedNet::Kind::Const1) continue;
        if (portBitNames.count(m.name) || m.name.empty() || netnames.find(m.name)) continue;
        Json nn = Json::object();
        nn["hide_name"] = 0;
        nn["bits"] = bits({static_cast<NetId>(n)});
        nn["attributes"] = Json::object();
        netnames[m.name] = std::move(nn);
    }
    mod["netnames"] = std::move(netnames);
    Json modules = Json::object();
    modules[nl.moduleName] = std::move(mod);
    Json root = Json::object();
    root["creator"] = std::string("CoreFlow ") + COREFLOW_VERSION_STRING;
    root["modules"] = std::move(modules);
    return root;
}

}  // namespace coreflow
