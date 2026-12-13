#include "coreflow/mapping/library.hpp"

#include <fstream>
#include <sstream>

#include "coreflow/mapping/liberty.hpp"
#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

class FunctionParser {
  public:
    FunctionParser(const std::string& text, const std::vector<std::string>& pins, CellFunction& f)
        : s_(text), pins_(pins), f_(f) {}
    void run() {
        f_.root_ = ternary();
        skip();
        if (pos_ != s_.size()) fail("unexpected '" + std::string(1, s_[pos_]) + "'");
    }

  private:
    using Kind = CellFunction::Kind;
    [[noreturn]] void fail(const std::string& m) { throw CoreFlowError("cell function '" + s_ + "': " + m); }
    void skip() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    bool accept(char c) {
        skip();
        if (pos_ < s_.size() && s_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }
    int add(Kind k, int a = -1, int b = -1, int c = -1, int v = 0) {
        f_.nodes_.push_back({k, a, b, c, v});
        return static_cast<int>(f_.nodes_.size() - 1);
    }
    int ternary() {
        int c = orExpr();
        if (accept('?')) {
            int t = ternary();
            if (!accept(':')) fail("expected ':'");
            int e = ternary();
            return add(Kind::Mux, c, e, t);  // Mux{sel, d0, d1}
        }
        return c;
    }
    int orExpr() {
        int l = xorExpr();
        while (accept('|')) l = add(Kind::Or, l, xorExpr());
        return l;
    }
    int xorExpr() {
        int l = andExpr();
        while (accept('^')) l = add(Kind::Xor, l, andExpr());
        return l;
    }
    int andExpr() {
        int l = unary();
        while (accept('&')) l = add(Kind::And, l, unary());
        return l;
    }
    int unary() {
        if (accept('~') || accept('!')) return add(Kind::Not, unary());
        if (accept('(')) {
            int e = ternary();
            if (!accept(')')) fail("expected ')'");
            return e;
        }
        skip();
        if (pos_ < s_.size() && (s_[pos_] == '0' || s_[pos_] == '1'))
            return add(Kind::Const, -1, -1, -1, s_[pos_++] - '0');
        size_t st = pos_;
        while (pos_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[pos_])) || s_[pos_] == '_'))
            ++pos_;
        if (st == pos_) fail("expected an operand");
        std::string id = s_.substr(st, pos_ - st);
        for (size_t i = 0; i < pins_.size(); ++i)
            if (pins_[i] == id) return add(Kind::Pin, static_cast<int>(i));
        fail("unknown pin '" + id + "'");
    }
    const std::string& s_;
    const std::vector<std::string>& pins_;
    CellFunction& f_;
    size_t pos_ = 0;
};

CellFunction CellFunction::parse(const std::string& text, const std::vector<std::string>& pins) {
    CellFunction f;
    FunctionParser(text, pins, f).run();
    return f;
}

bool CellFunction::eval(uint64_t m) const {
    std::vector<uint8_t> v(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) {
        const FNode& n = nodes_[i];
        switch (n.kind) {
            case Kind::Pin:
                v[i] = (m >> n.a) & 1;
                break;
            case Kind::Const:
                v[i] = static_cast<uint8_t>(n.value);
                break;
            case Kind::Not:
                v[i] = !v[static_cast<size_t>(n.a)];
                break;
            case Kind::And:
                v[i] = v[static_cast<size_t>(n.a)] & v[static_cast<size_t>(n.b)];
                break;
            case Kind::Or:
                v[i] = v[static_cast<size_t>(n.a)] | v[static_cast<size_t>(n.b)];
                break;
            case Kind::Xor:
                v[i] = v[static_cast<size_t>(n.a)] ^ v[static_cast<size_t>(n.b)];
                break;
            case Kind::Mux:
                v[i] =
                    v[static_cast<size_t>(n.a)] ? v[static_cast<size_t>(n.c)] : v[static_cast<size_t>(n.b)];
                break;
        }
    }
    return v[static_cast<size_t>(root_)];
}

NodeId CellFunction::emit(NetBuilder& b, const std::vector<NodeId>& pins) const {
    std::vector<NodeId> v(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) {
        const FNode& n = nodes_[i];
        auto at = [&](int k) { return v[static_cast<size_t>(k)]; };
        switch (n.kind) {
            case Kind::Pin:
                v[i] = pins[static_cast<size_t>(n.a)];
                break;
            case Kind::Const:
                v[i] = b.constant(n.value != 0);
                break;
            case Kind::Not:
                v[i] = b.mkNot(at(n.a));
                break;
            case Kind::And:
                v[i] = b.mkAnd(at(n.a), at(n.b));
                break;
            case Kind::Or:
                v[i] = b.mkOr(at(n.a), at(n.b));
                break;
            case Kind::Xor:
                v[i] = b.mkXor(at(n.a), at(n.b));
                break;
            case Kind::Mux:
                v[i] = b.mkMux(at(n.a), at(n.b), at(n.c));
                break;
        }
    }
    return v[static_cast<size_t>(root_)];
}

std::string Cell::verilogExpression() const {
    std::string s = function;
    for (char& c : s)
        if (c == '!') c = '~';
    return s;
}

const char* toString(SeqKind k) {
    switch (k) {
        case SeqKind::Dff:
            return "dff";
        case SeqKind::DffReset:
            return "dff_reset";
        case SeqKind::DffSet:
            return "dff_set";
        case SeqKind::Latch:
            return "latch";
    }
    return "dff";
}

int Library::seqIndex(SeqKind k) const {
    for (size_t i = 0; i < seqCells.size(); ++i)
        if (seqCells[i].kind == k) return static_cast<int>(i);
    return -1;
}

Library Library::fromJson(const Json& j) {
    Library lib;
    lib.name = j.at("name").asString();
    if (auto* d = j.find("description")) lib.description = d->asString();
    if (auto* d = j.find("disclaimer")) lib.disclaimer = d->asString();
    for (const Json& c : j.at("cells").items()) {
        Cell cell;
        cell.name = c.at("name").asString();
        for (const Json& p : c.at("inputs").items()) cell.inputs.push_back(p.asString());
        if (auto* o = c.find("output")) cell.output = o->asString();
        cell.function = c.at("function").asString();
        cell.area = c.at("area").asDouble();
        cell.delay = c.at("delay").asDouble();
        if (cell.inputs.empty() || cell.inputs.size() > 6)
            throw CoreFlowError("cell '" + cell.name + "': 1 to 6 input pins are supported");
        if (cell.area < 0 || cell.delay < 0)
            throw CoreFlowError("cell '" + cell.name + "': area and delay must be non-negative");
        if (lib.indexOf(cell.name) >= 0)
            throw CoreFlowError("duplicate cell '" + cell.name + "' in library '" + lib.name + "'");
        cell.func = CellFunction::parse(cell.function, cell.inputs);
        for (uint64_t m = 0; m < (uint64_t{1} << cell.inputs.size()); ++m)
            if (cell.func.eval(m)) cell.truthTable |= uint64_t{1} << m;
        lib.cells.push_back(std::move(cell));
    }
    if (const Json* sq = j.find("sequential")) {
        for (const Json& c : sq->items()) {
            SeqCell sc;
            sc.name = c.at("name").asString();
            const std::string& k = c.at("kind").asString();
            if (k == "dff")
                sc.kind = SeqKind::Dff;
            else if (k == "dff_reset")
                sc.kind = SeqKind::DffReset;
            else if (k == "dff_set")
                sc.kind = SeqKind::DffSet;
            else if (k == "latch")
                sc.kind = SeqKind::Latch;
            else
                throw CoreFlowError("sequential cell '" + sc.name + "': unknown kind '" + k +
                                    "' (dff, dff_reset, dff_set, latch)");
            sc.area = c.at("area").asDouble();
            sc.delay = c.at("delay").asDouble();
            if (const Json* su = c.find("setup")) sc.setup = su->asDouble();
            if (const Json* pins = c.find("pins")) {
                auto get = [&](const char* key, std::string& dst) {
                    if (const Json* p = pins->find(key)) dst = p->asString();
                };
                get("d", sc.dName);
                get("q", sc.qName);
                get("clk", sc.clkName);
                get("rst", sc.rstName);
            }
            if (sc.area < 0 || sc.delay < 0 || sc.setup < 0)
                throw CoreFlowError("sequential cell '" + sc.name +
                                    "': area, delay and setup must be non-negative");
            if (lib.indexOf(sc.name) >= 0 || [&] {
                    for (const auto& o : lib.seqCells)
                        if (o.name == sc.name) return true;
                    return false;
                }())
                throw CoreFlowError("duplicate cell '" + sc.name + "' in library '" + lib.name + "'");
            lib.seqCells.push_back(std::move(sc));
        }
    }
    if (lib.cells.empty()) throw CoreFlowError("library '" + lib.name + "' contains no cells");
    return lib;
}

Library Library::load(const std::string& nameOrPath, const std::vector<std::string>& dontUse) {
    if (const char* js = builtinLibraryJson(nameOrPath)) {
        Library lib = fromJson(Json::parse(js));
        lib.source = nameOrPath;
        return lib;
    }
    std::ifstream in(nameOrPath, std::ios::binary);
    if (!in)
        throw CoreFlowError("unknown library '" + nameOrPath +
                            "' (built-in: generic, nand, nor; or give a JSON or Liberty .lib file path)");
    std::stringstream ss;
    ss << in.rdbuf();
    const auto dot = nameOrPath.rfind('.');
    std::string ext = dot == std::string::npos ? "" : nameOrPath.substr(dot + 1);
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    Library lib =
        ext == "lib" ? parseLiberty(ss.str(), nameOrPath, dontUse) : fromJson(Json::parse(ss.str()));
    lib.source = nameOrPath;
    return lib;
}

Json Library::toJson() const {
    Json j = Json::object();
    j["name"] = name;
    j["description"] = description;
    j["disclaimer"] = disclaimer;
    Json arr = Json::array();
    for (const Cell& c : cells) {
        Json jc = Json::object();
        jc["name"] = c.name;
        Json in = Json::array();
        for (const auto& p : c.inputs) in.push(p);
        jc["inputs"] = std::move(in);
        jc["output"] = c.output;
        jc["function"] = c.function;
        jc["area"] = c.area;
        jc["delay"] = c.delay;
        arr.push(std::move(jc));
    }
    j["cells"] = std::move(arr);
    if (!seqCells.empty()) {
        Json sq = Json::array();
        for (const SeqCell& c : seqCells) {
            Json o = Json::object();
            o["name"] = c.name;
            o["kind"] = toString(c.kind);
            o["area"] = c.area;
            o["delay"] = c.delay;
            o["setup"] = c.setup;
            if (!c.dName.empty() || !c.qName.empty() || !c.clkName.empty() || !c.rstName.empty()) {
                Json pins = Json::object();
                pins["d"] = c.dPin();
                pins["q"] = c.qPin();
                pins["clk"] = c.clkPin();
                pins["rst"] = c.rstPin();
                o["pins"] = std::move(pins);
            }
            sq.push(std::move(o));
        }
        j["sequential"] = std::move(sq);
    }
    return j;
}

int Library::indexOf(std::string_view cellName) const {
    for (size_t i = 0; i < cells.size(); ++i)
        if (cells[i].name == cellName) return static_cast<int>(i);
    return -1;
}

const Cell* Library::find(std::string_view cellName) const {
    int i = indexOf(cellName);
    return i < 0 ? nullptr : &cells[static_cast<size_t>(i)];
}

std::string Library::simulationModels() const {
    std::string s = "// Simulation models for the CoreFlow '" + name + "' cell library (generated).\n";
    s += "// Area/delay figures are illustrative estimates and are not modelled here.\n";
    for (const Cell& c : cells) {
        s += "module " + c.name + " (";
        for (const auto& p : c.inputs) s += "input " + p + ", ";
        s += "output " + c.output + ");\n  assign " + c.output + " = " + c.verilogExpression() +
             ";\nendmodule\n\n";
    }
    for (const SeqCell& c : seqCells) {
        const std::string d = c.dPin(), q = c.qPin(), clk = c.clkPin(), rst = c.rstPin();
        switch (c.kind) {
            case SeqKind::Dff:
                s += "module " + c.name + " (input " + d + ", input " + clk + ", output reg " + q +
                     ");\n  always @(posedge " + clk + ") " + q + " <= " + d + ";\nendmodule\n\n";
                break;
            case SeqKind::DffReset:
                s += "module " + c.name + " (input " + d + ", input " + clk + ", input " + rst +
                     ", output reg " + q + ");\n  always @(posedge " + clk + " or negedge " + rst +
                     ")\n    if (!" + rst + ") " + q + " <= 1'b0; else " + q + " <= " + d +
                     ";\nendmodule\n\n";
                break;
            case SeqKind::DffSet:
                s += "module " + c.name + " (input " + d + ", input " + clk + ", input " + rst +
                     ", output reg " + q + ");\n  always @(posedge " + clk + " or negedge " + rst +
                     ")\n    if (!" + rst + ") " + q + " <= 1'b1; else " + q + " <= " + d +
                     ";\nendmodule\n\n";
                break;
            case SeqKind::Latch:
                s += "module " + c.name + " (input " + d + ", input " + clk + ", output reg " + q +
                     ");\n  always @* if (" + clk + ") " + q + " = " + d + ";\nendmodule\n\n";
                break;
        }
    }
    return s;
}

}  // namespace coreflow
