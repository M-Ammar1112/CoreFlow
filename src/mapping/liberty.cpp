#include "coreflow/mapping/liberty.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

// ===================================================================================== function syntax
namespace {

class LibFnParser {
  public:
    explicit LibFnParser(const std::string& s) : s_(s) {}
    std::string run() {
        std::string r = orExpr();
        skip();
        if (pos_ != s_.size()) fail("unexpected '" + std::string(1, s_[pos_]) + "'");
        return r;
    }

  private:
    [[noreturn]] void fail(const std::string& m) const {
        throw CoreFlowError("Liberty function '" + s_ + "': " + m);
    }
    void skip() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    bool peekIs(char c) {
        skip();
        return pos_ < s_.size() && s_[pos_] == c;
    }
    bool accept(char c) {
        if (!peekIs(c)) return false;
        ++pos_;
        return true;
    }
    bool startsOperand() {
        skip();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '(' || c == '!';
    }
    std::string orExpr() {
        std::string l = xorExpr();
        for (;;) {
            if (accept('+') || accept('|'))
                l = "(" + l + " | " + xorExpr() + ")";
            else
                return l;
        }
    }
    std::string xorExpr() {
        std::string l = andExpr();
        while (accept('^')) l = "(" + l + " ^ " + andExpr() + ")";
        return l;
    }
    std::string andExpr() {
        std::string l = unary();
        for (;;) {
            if (accept('*') || accept('&') || startsOperand())  // juxtaposition is AND
                l = "(" + l + " & " + unary() + ")";
            else
                return l;
        }
    }
    std::string unary() {
        std::string e;
        if (accept('!')) {
            e = "~" + unary();
            return e;
        }
        e = primary();
        while (accept('\'')) e = "~" + e;
        return e;
    }
    std::string primary() {
        skip();
        if (accept('(')) {
            std::string e = orExpr();
            if (!accept(')')) fail("expected ')'");
            return e;
        }
        size_t st = pos_;
        while (pos_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[pos_])) || s_[pos_] == '_'))
            ++pos_;
        if (st == pos_) fail("expected an operand");
        std::string id = s_.substr(st, pos_ - st);
        return id;
    }
    const std::string& s_;
    size_t pos_ = 0;
};

// ===================================================================================== Liberty syntax tree
struct LNode {
    std::string name;
    std::vector<std::string> args;  // arguments of a group or complex attribute
    std::string value;              // value of a simple attribute
    bool simple = false;
    bool group = false;
    int line = 0;
    std::vector<LNode> kids;

    [[nodiscard]] const LNode* find(const std::string& n) const {
        for (const LNode& k : kids)
            if (k.name == n) return &k;
        return nullptr;
    }
    [[nodiscard]] std::string attr(const std::string& n) const {
        const LNode* k = find(n);
        return k && k->simple ? k->value : std::string();
    }
};

class LibLexer {
  public:
    enum class T { Ident, String, Punct, End };
    struct Tok {
        T t = T::End;
        std::string s;
        int line = 1;
    };
    LibLexer(const std::string& text, const std::string& file) : s_(text), file_(file) {}
    Tok next() {
        if (hasPeek_) {
            hasPeek_ = false;
            return peeked_;
        }
        return lex();
    }
    const Tok& peek() {
        if (!hasPeek_) {
            peeked_ = lex();
            hasPeek_ = true;
        }
        return peeked_;
    }
    [[noreturn]] void fail(int line, const std::string& m) const {
        throw CoreFlowError(file_ + ":" + std::to_string(line) + ": error: " + m);
    }

  private:
    Tok lex() {
        skipSpace();
        Tok t;
        t.line = line_;
        if (pos_ >= s_.size()) return t;
        const char c = s_[pos_];
        if (c == '"') {
            ++pos_;
            t.t = T::String;
            while (pos_ < s_.size() && s_[pos_] != '"') {
                if (s_[pos_] == '\\' && pos_ + 1 < s_.size() &&
                    (s_[pos_ + 1] == '\n' || s_[pos_ + 1] == '\r')) {  // line continuation inside a string
                    ++pos_;
                    while (pos_ < s_.size() && (s_[pos_] == '\n' || s_[pos_] == '\r')) {
                        if (s_[pos_] == '\n') ++line_;
                        ++pos_;
                    }
                    continue;
                }
                if (s_[pos_] == '\n') ++line_;
                t.s += s_[pos_++];
            }
            if (pos_ >= s_.size()) fail(t.line, "unterminated string");
            ++pos_;
            return t;
        }
        if (std::string("(){}:;,").find(c) != std::string::npos) {
            t.t = T::Punct;
            t.s = std::string(1, c);
            ++pos_;
            return t;
        }
        t.t = T::Ident;
        while (pos_ < s_.size()) {
            const char d = s_[pos_];
            if (std::isspace(static_cast<unsigned char>(d)) ||
                std::string("(){}:;,\"").find(d) != std::string::npos)
                break;
            if (d == '\\' && pos_ + 1 < s_.size() && (s_[pos_ + 1] == '\n' || s_[pos_ + 1] == '\r')) break;
            t.s += d;
            ++pos_;
        }
        return t;
    }
    void skipSpace() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == '\n') {
                ++line_;
                ++pos_;
            } else if (std::isspace(static_cast<unsigned char>(c))) {
                ++pos_;
            } else if (c == '\\' && pos_ + 1 < s_.size() && (s_[pos_ + 1] == '\n' || s_[pos_ + 1] == '\r')) {
                ++pos_;  // backslash-newline continuation
            } else if (c == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '*') {
                const int start = line_;
                pos_ += 2;
                while (pos_ + 1 < s_.size() && !(s_[pos_] == '*' && s_[pos_ + 1] == '/')) {
                    if (s_[pos_] == '\n') ++line_;
                    ++pos_;
                }
                if (pos_ + 1 >= s_.size()) fail(start, "unterminated comment");
                pos_ += 2;
            } else if (c == '/' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '/') {
                while (pos_ < s_.size() && s_[pos_] != '\n') ++pos_;
            } else {
                break;
            }
        }
    }
    const std::string& s_;
    std::string file_;
    size_t pos_ = 0;
    int line_ = 1;
    bool hasPeek_ = false;
    Tok peeked_;
};

class LibParser {
  public:
    LibParser(const std::string& text, const std::string& file) : lx_(text, file) {}
    LNode parseRoot() {
        LNode root;
        root.group = true;
        body(root, true);
        return root;
    }

  private:
    void body(LNode& parent, bool top) {
        for (;;) {
            auto t = lx_.next();
            if (t.t == LibLexer::T::End) {
                if (top) return;
                lx_.fail(t.line, "unexpected end of file (missing '}')");
            }
            if (t.t == LibLexer::T::Punct && t.s == "}") {
                if (top) lx_.fail(t.line, "unexpected '}'");
                return;
            }
            if (t.t == LibLexer::T::Punct && t.s == ";") continue;
            if (t.t == LibLexer::T::Punct) lx_.fail(t.line, "unexpected '" + t.s + "'");
            LNode n;
            n.name = t.s;
            n.line = t.line;
            auto p = lx_.next();
            if (p.t == LibLexer::T::Punct && p.s == ":") {
                n.simple = true;
                std::string v;
                for (;;) {
                    const auto& pk = lx_.peek();
                    if (pk.t == LibLexer::T::End)
                        lx_.fail(pk.line, "unexpected end of file in attribute '" + n.name + "'");
                    if (pk.t == LibLexer::T::Punct && (pk.s == ";" || pk.s == "}")) break;
                    auto vt = lx_.next();
                    v += (v.empty() ? "" : " ") + vt.s;
                }
                if (lx_.peek().t == LibLexer::T::Punct && lx_.peek().s == ";") lx_.next();
                n.value = v;
            } else if (p.t == LibLexer::T::Punct && p.s == "(") {
                for (;;) {
                    auto a = lx_.next();
                    if (a.t == LibLexer::T::End)
                        lx_.fail(a.line, "unexpected end of file in '" + n.name + "(...)'");
                    if (a.t == LibLexer::T::Punct && a.s == ")") break;
                    if (a.t == LibLexer::T::Punct && a.s == ",") continue;
                    if (a.t == LibLexer::T::Punct)
                        lx_.fail(a.line, "unexpected '" + a.s + "' in '" + n.name + "(...)'");
                    n.args.push_back(a.s);
                }
                const auto& pk = lx_.peek();
                if (pk.t == LibLexer::T::Punct && pk.s == "{") {
                    lx_.next();
                    n.group = true;
                    body(n, false);
                } else if (pk.t == LibLexer::T::Punct && pk.s == ";") {
                    lx_.next();
                }
            } else {
                lx_.fail(p.line, "expected ':' or '(' after '" + n.name + "'");
            }
            parent.kids.push_back(std::move(n));
        }
    }
    LibLexer lx_;
};

// ===================================================================================== helpers
std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool plainIdent(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
    return true;
}

double toNumber(const std::string& s, double dflt) {
    try {
        size_t used = 0;
        double v = std::stod(trim(s), &used);
        return v;
    } catch (...) {
        return dflt;
    }
}

/// Seconds-to-nanoseconds factor of `time_unit : "1ns"` style values (default 1 ns).
double timeUnitToNs(const std::string& v) {
    std::string s = trim(v);
    size_t i = 0;
    while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.')) ++i;
    const double mag = i ? toNumber(s.substr(0, i), 1.0) : 1.0;
    std::string unit = trim(s.substr(i));
    double f = 1.0;
    if (unit == "ps")
        f = 1e-3;
    else if (unit == "fs")
        f = 1e-6;
    else if (unit == "us")
        f = 1e3;
    else if (unit == "ms")
        f = 1e6;
    else if (unit == "s")
        f = 1e9;
    return mag * f;
}

void tableStats(const LNode& table, double& sum, size_t& n) {
    if (const LNode* v = table.find("values"))
        for (const std::string& row : v->args) {
            size_t st = 0;
            while (st <= row.size()) {
                size_t e = row.find(',', st);
                if (e == std::string::npos) e = row.size();
                const std::string cell = trim(row.substr(st, e - st));
                if (!cell.empty()) {
                    try {
                        sum += std::stod(cell);
                        ++n;
                    } catch (...) {
                    }
                }
                st = e + 1;
            }
        }
}

/// Mean of the table entries of `names` found inside the `timing` groups of `pin` whose timing_type satisfies
/// `typeOk`.
template <class Pred>
double meanOfTables(const LNode& pin, const std::set<std::string>& names, Pred typeOk, bool& found) {
    double sum = 0;
    size_t n = 0;
    for (const LNode& t : pin.kids) {
        if (t.name != "timing" || !t.group) continue;
        if (!typeOk(trim(t.attr("timing_type")))) continue;
        for (const LNode& tab : t.kids)
            if (names.count(tab.name) && tab.group) tableStats(tab, sum, n);
    }
    found = n > 0;
    return n ? sum / static_cast<double>(n) : 0.0;
}

}  // namespace

bool globMatch(const std::string& p, const std::string& t) {
    size_t pi = 0, ti = 0, star = std::string::npos, mark = 0;
    while (ti < t.size()) {
        if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
            ++pi;
            ++ti;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = ti;
        } else if (star != std::string::npos) {
            pi = star + 1;
            ti = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

std::string libertyFunctionToExpr(const std::string& fn) {
    return LibFnParser(fn).run();
}

// ===================================================================================== library construction
Library parseLiberty(const std::string& text, const std::string& fileName,
                     const std::vector<std::string>& dontUse) {
    LibParser parser(text, fileName);
    LNode root = parser.parseRoot();
    const LNode* lib = root.find("library");
    if (!lib || !lib->group)
        throw CoreFlowError(fileName +
                            ":1: error: not a Liberty file (no top-level 'library (...) { ... }' group)");

    Library out;
    out.name = lib->args.empty() ? "liberty" : lib->args[0];
    out.description = "Liberty library read from " + fileName;
    out.disclaimer =
        "Area is the Liberty 'area' attribute (library units). Delay is a rough ESTIMATE: the mean of all "
        "cell_rise / "
        "cell_fall table entries of the cell (ns); slew and load are not modelled. Not a timing signoff.";
    const double tUnit = lib->find("time_unit") ? timeUnitToNs(lib->attr("time_unit")) : 1.0;

    std::map<std::string, int> skipped;
    std::map<std::string, std::string> skippedExample;
    auto skip = [&](const std::string& reason, const std::string& cell) {
        if (skipped[reason]++ == 0) skippedExample[reason] = cell;
    };
    size_t noDelay = 0;

    for (const LNode& c : lib->kids) {
        if (c.name != "cell" || !c.group || c.args.empty()) continue;
        const std::string cname = c.args[0];
        if (!plainIdent(cname)) {
            skip("cell name is not a plain identifier", cname);
            continue;
        }
        bool matched = false;
        for (const std::string& pat : dontUse)
            if (globMatch(pat, cname)) matched = true;
        if (matched) {
            skip("excluded by --dont-use", cname);
            continue;
        }
        if (trim(c.attr("dont_use")) == "true") {
            skip("marked dont_use", cname);
            continue;
        }
        if (c.find("bus") || c.find("bundle") || c.find("statetable") || c.find("ff_bank") ||
            c.find("latch_bank")) {
            skip("bus / bundle / statetable / multi-bit cell", cname);
            continue;
        }
        if (!c.attr("clock_gating_integrated_cell").empty()) {
            skip("clock-gating cell", cname);
            continue;
        }
        const double area = toNumber(c.attr("area"), -1);
        if (area < 0) {
            skip("no area attribute", cname);
            continue;
        }
        std::vector<const LNode*> ins, outs;
        bool bad = false;
        for (const LNode& p : c.kids) {
            if (p.name != "pin" || !p.group) continue;
            const std::string dir = trim(p.attr("direction"));
            if (p.args.empty() || !plainIdent(p.args[0])) {
                bad = true;
                break;
            }
            if (dir == "input")
                ins.push_back(&p);
            else if (dir == "output")
                outs.push_back(&p);
            else
                bad = true;  // inout / internal
        }
        if (bad) {
            skip("unsupported pin (inout, internal or non-identifier name)", cname);
            continue;
        }
        const LNode* ff = c.find("ff");
        const LNode* latch = c.find("latch");

        if (!ff &&
            !latch) {  // ------------------------------------------------------------------ combinational
            if (outs.size() != 1) {
                skip(outs.empty() ? "no output pin" : "multi-output cell", cname);
                continue;
            }
            const LNode& op = *outs[0];
            if (!op.attr("three_state").empty()) {
                skip("tri-state output", cname);
                continue;
            }
            const std::string fn = trim(op.attr("function"));
            if (fn.empty()) {
                skip("output without a function", cname);
                continue;
            }
            if (ins.empty() || ins.size() > 6) {
                skip(ins.empty() ? "tie cell (no inputs)" : "more than 6 inputs", cname);
                continue;
            }
            Cell cell;
            cell.name = cname;
            for (const LNode* p : ins) cell.inputs.push_back(p->args[0]);
            cell.output = op.args[0];
            try {
                cell.function = libertyFunctionToExpr(fn);
                cell.func = CellFunction::parse(cell.function, cell.inputs);
            } catch (const CoreFlowError&) {
                skip("function is not a plain Boolean expression of the input pins", cname);
                continue;
            }
            for (uint64_t m = 0; m < (uint64_t{1} << cell.inputs.size()); ++m)
                if (cell.func.eval(m)) cell.truthTable |= uint64_t{1} << m;
            cell.area = area;
            bool found = false;
            cell.delay = meanOfTables(
                             op, {"cell_rise", "cell_fall"}, [](const std::string&) { return true; }, found) *
                         tUnit;
            if (!found) ++noDelay;
            out.cells.push_back(std::move(cell));
            continue;
        }

        // ------------------------------------------------------------------------------------ sequential
        if ((ff && latch) || (ff && ff->args.empty()) || (latch && latch->args.empty())) {
            skip("unsupported sequential group", cname);
            continue;
        }
        const LNode& sg = ff ? *ff : *latch;
        const std::string iq = trim(sg.args[0]);
        auto activeLow = [&](const std::string& v, std::string& pin) {  // "!X" or "X'" -> X
            std::string s = trim(v);
            if (!s.empty() && s[0] == '!')
                s = trim(s.substr(1));
            else if (!s.empty() && s.back() == '\'')
                s = trim(s.substr(0, s.size() - 1));
            else
                return false;
            pin = s;
            return plainIdent(s);
        };
        SeqCell sc;
        sc.name = cname;
        sc.area = area;
        std::string clkPin, dPin, rstPin, reason;
        if (ff) {
            clkPin = trim(ff->attr("clocked_on"));
            dPin = trim(ff->attr("next_state"));
            const std::string clear = trim(ff->attr("clear")), preset = trim(ff->attr("preset"));
            if (!plainIdent(clkPin))
                reason = "flip-flop clock is not a plain rising-edge pin (falling edge or expression)";
            else if (!plainIdent(dPin))
                reason = "flip-flop next_state is not a single data pin (scan / enable cell)";
            else if (!clear.empty() && !preset.empty())
                reason = "flip-flop with both clear and preset";
            else if (!clear.empty() && !activeLow(clear, rstPin))
                reason = "active-high asynchronous clear";
            else if (!preset.empty() && !activeLow(preset, rstPin))
                reason = "active-high asynchronous preset";
            sc.kind = !clear.empty() ? SeqKind::DffReset : !preset.empty() ? SeqKind::DffSet : SeqKind::Dff;
        } else {
            clkPin = trim(latch->attr("enable"));
            dPin = trim(latch->attr("data_in"));
            if (!plainIdent(clkPin))
                reason = "latch enable is not an active-high pin";
            else if (!plainIdent(dPin))
                reason = "latch data_in is not a single pin";
            else if (!latch->attr("clear").empty() || !latch->attr("preset").empty())
                reason = "latch with clear/preset";
            sc.kind = SeqKind::Latch;
        }
        if (reason.empty()) {
            for (const LNode* p : ins) {
                const std::string& pn = p->args[0];
                if (pn != clkPin && pn != dPin && pn != rstPin)
                    reason = "extra input pin '" + pn + "' (scan / enable / test cell)";
            }
        }
        const LNode* qpin = nullptr;
        if (reason.empty()) {
            for (const LNode* p : outs)
                if (trim(p->attr("function")) == iq) qpin = p;
            if (!qpin) reason = "no output pin with the stored value as its function";
        }
        if (!reason.empty()) {
            skip(reason, cname);
            continue;
        }
        sc.dName = dPin;
        sc.clkName = clkPin;
        sc.rstName = rstPin;
        sc.qName = qpin->args[0];
        bool found = false;
        sc.delay =
            meanOfTables(
                *qpin, {"cell_rise", "cell_fall"},
                [](const std::string& t) {
                    return t.empty() || t == "rising_edge" || t == "falling_edge" || t == "combinational";
                },
                found) *
            tUnit;
        if (!found) ++noDelay;
        for (const LNode* p : ins)
            if (p->args[0] == dPin) {
                bool sf = false;
                sc.setup = meanOfTables(
                               *p, {"rise_constraint", "fall_constraint"},
                               [](const std::string& t) { return t.rfind("setup", 0) == 0; }, sf) *
                           tUnit;
                break;
            }
        out.seqCells.push_back(std::move(sc));
    }

    // Smallest cells first: the mapper takes the first buffer / flip-flop of a kind it finds.
    std::stable_sort(out.cells.begin(), out.cells.end(),
                     [](const Cell& a, const Cell& b) { return a.area < b.area; });
    std::stable_sort(out.seqCells.begin(), out.seqCells.end(),
                     [](const SeqCell& a, const SeqCell& b) { return a.area < b.area; });
    {  // duplicate names would break the netlist
        std::set<std::string> seen;
        for (const Cell& c : out.cells)
            if (!seen.insert(c.name).second)
                throw CoreFlowError(fileName + ": error: duplicate cell '" + c.name + "'");
        for (const SeqCell& c : out.seqCells)
            if (!seen.insert(c.name).second)
                throw CoreFlowError(fileName + ": error: duplicate cell '" + c.name + "'");
    }
    out.notes.push_back("read " + std::to_string(out.cells.size()) + " combinational and " +
                        std::to_string(out.seqCells.size()) + " sequential cell(s) from '" + fileName + "'");
    for (const auto& [reason, count] : skipped)
        out.notes.push_back("skipped " + std::to_string(count) + " cell(s): " + reason + " (e.g. " +
                            skippedExample[reason] + ")");
    if (noDelay)
        out.notes.push_back(std::to_string(noDelay) +
                            " cell(s) have no cell_rise/cell_fall tables: their delay is taken as 0");
    if (out.cells.empty())
        throw CoreFlowError(fileName + ": error: the Liberty library has no usable combinational cell" +
                            (skipped.empty()
                                 ? std::string()
                                 : " (see skipped reasons: " + skipped.begin()->first + ", ...)"));
    return out;
}

}  // namespace coreflow
