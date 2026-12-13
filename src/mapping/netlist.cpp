#include "coreflow/mapping/netlist.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <unordered_map>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

NetId MappedNetlist::addInput(std::string name) {
    nets.push_back({std::move(name), MappedNet::Kind::Input, -1});
    inputs.push_back(static_cast<NetId>(nets.size() - 1));
    return inputs.back();
}

NetId MappedNetlist::addState(std::string name, int regIdx) {
    nets.push_back({std::move(name), MappedNet::Kind::State, regIdx});
    inputs.push_back(static_cast<NetId>(nets.size() - 1));
    return inputs.back();
}

namespace {
std::string sanitize(const std::string& s) {
    std::string r;
    for (char ch : s) r += (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') ? ch : '_';
    if (r.empty() || std::isdigit(static_cast<unsigned char>(r[0]))) r = "r_" + r;
    return r;
}
}  // namespace

NetId MappedNetlist::constNet(bool v) {
    NetId& slot = consts_[v ? 1 : 0];
    if (slot == ~0u) {
        nets.push_back({v ? "1'b1" : "1'b0", v ? MappedNet::Kind::Const1 : MappedNet::Kind::Const0, -1});
        slot = static_cast<NetId>(nets.size() - 1);
    }
    return slot;
}

NetId MappedNetlist::addCell(uint32_t cellIdx, std::vector<NetId> in) {
    MappedCell c;
    c.cellIdx = cellIdx;
    c.inputs = std::move(in);
    nets.push_back({"", MappedNet::Kind::Cell, static_cast<int>(cells.size())});
    c.output = static_cast<NetId>(nets.size() - 1);
    cells.push_back(std::move(c));
    return cells.back().output;
}

void MappedNetlist::assignNames() {
    std::set<std::string> used;
    for (const auto& p : ports) {
        used.insert(p.name);
    }
    for (NetId in : inputs)
        if (nets[in].kind != MappedNet::Kind::State) used.insert(nets[in].name);
    for (auto& n : nets)
        if (n.kind == MappedNet::Kind::State) n.name.clear();
    // the first real output that reads a cell- or register-driven net lends it its name (drives the port
    // directly)
    std::set<NetId> named;
    for (const auto& o : outputs)
        if (!o.pseudo &&
            (nets[o.net].kind == MappedNet::Kind::Cell || nets[o.net].kind == MappedNet::Kind::State) &&
            !named.count(o.net)) {
            nets[o.net].name = o.name;
            named.insert(o.net);
            used.insert(o.name);
        }
    for (const auto& o : outputs)
        if (!o.pseudo) used.insert(o.name);
    for (NetId id = 0; id < nets.size(); ++id) {  // registers: readable names from the source signal
        if (nets[id].kind != MappedNet::Kind::State || !nets[id].name.empty()) continue;
        std::string base = sanitize(registers[static_cast<size_t>(nets[id].driver)].name) + "_q", nm = base;
        for (int k = 1; used.count(nm); ++k) nm = base + std::to_string(k);
        used.insert(nm);
        nets[id].name = nm;
    }
    size_t counter = 0;
    for (NetId id = 0; id < nets.size(); ++id) {
        if (nets[id].kind != MappedNet::Kind::Cell || !nets[id].name.empty()) continue;
        std::string nm;
        do nm = "n" + std::to_string(counter++);
        while (used.count(nm));
        used.insert(nm);
        nets[id].name = nm;
    }
    std::unordered_map<std::string, int> perType;
    std::set<std::string> instNames;
    for (auto& c : cells) {
        const std::string& ty = cellOf(c).name;
        std::string nm;
        do nm = "g" + std::to_string(perType[ty]++) + "_" + ty;
        while (used.count(nm) || instNames.count(nm));
        instNames.insert(nm);
        c.name = nm;
    }
    regInst.assign(registers.size(), "");
    for (size_t i = 0; i < registers.size(); ++i) {
        std::string base = "r_" + sanitize(registers[i].name), nm = base;
        for (int k = 1; used.count(nm) || instNames.count(nm); ++k) nm = base + "_" + std::to_string(k);
        instNames.insert(nm);
        regInst[i] = nm;
    }
}

Network MappedNetlist::toNetwork() const {
    Network net;
    net.setModuleName(moduleName);
    net.ports() = ports;
    net.registers() = registers;
    RuleSet rs;  // keep the cell structure: no simplification
    NetBuilder b(net, rs);
    std::vector<NodeId> val(nets.size(), kInvalidNode);
    for (NetId in : inputs)
        val[in] = net.addInput(nets[in].kind == MappedNet::Kind::State
                                   ? registers[static_cast<size_t>(nets[in].driver)].name + "$q"
                                   : nets[in].name);
    for (NetId id = 0; id < nets.size(); ++id) {
        if (nets[id].kind == MappedNet::Kind::Const0) val[id] = net.addConst(false);
        if (nets[id].kind == MappedNet::Kind::Const1) val[id] = net.addConst(true);
    }
    for (const MappedCell& c : cells) {
        std::vector<NodeId> pins;
        for (NetId in : c.inputs) pins.push_back(val[in]);
        val[c.output] = cellOf(c).func.emit(b, pins);
    }
    for (const auto& o : outputs) net.addOutput(o.name, val[o.net]);
    return net;
}

Json MappedNetlist::toJson() const {
    Json j = Json::object();
    j["module"] = moduleName;
    j["library"] = library->name;
    if (!library->source.empty()) j["library_source"] = library->source;
    j["note"] = "area/delay values are illustrative estimates";
    Json jp = Json::array();
    for (const auto& p : ports) {
        Json o = Json::object();
        o["name"] = p.name;
        o["direction"] = p.isInput ? "input" : "output";
        o["width"] = p.width;
        o["msb"] = p.msb;
        o["lsb"] = p.lsb;
        o["vector"] = p.isVector;
        jp.push(std::move(o));
    }
    j["ports"] = std::move(jp);
    Json jn = Json::array();
    for (const auto& n : nets) {
        Json o = Json::object();
        o["name"] = n.name;
        o["kind"] = n.kind == MappedNet::Kind::Input    ? "input"
                    : n.kind == MappedNet::Kind::Cell   ? "cell"
                    : n.kind == MappedNet::Kind::State  ? "state"
                    : n.kind == MappedNet::Kind::Const0 ? "const0"
                                                        : "const1";
        jn.push(std::move(o));
    }
    j["nets"] = std::move(jn);
    Json ji = Json::array();
    for (NetId in : inputs) ji.push(static_cast<int>(in));
    j["inputs"] = std::move(ji);
    Json jc = Json::array();
    for (const auto& c : cells) {
        Json o = Json::object();
        o["name"] = c.name;
        o["type"] = cellOf(c).name;
        Json pins = Json::object();
        for (size_t i = 0; i < c.inputs.size(); ++i) pins[cellOf(c).inputs[i]] = nets[c.inputs[i]].name;
        o["inputs"] = std::move(pins);
        o["output"] = nets[c.output].name;
        o["input_nets"] = Json::array();
        for (NetId in : c.inputs) o["input_nets"].push(static_cast<int>(in));
        o["output_net"] = static_cast<int>(c.output);
        jc.push(std::move(o));
    }
    j["cells"] = std::move(jc);
    Json jo = Json::array();
    for (const auto& o : outputs) {
        Json x = Json::object();
        x["name"] = o.name;
        x["net"] = static_cast<int>(o.net);
        x["net_name"] = nets[o.net].name;
        if (o.pseudo) x["pseudo"] = true;
        jo.push(std::move(x));
    }
    j["outputs"] = std::move(jo);
    if (!registers.empty()) {
        Json jr = Json::array();
        auto ref = [](const SigRef& r) {
            Json x = Json::object();
            x["index"] = r.idx;
            x["via_output"] = r.viaOutput;
            return x;
        };
        for (size_t i = 0; i < registers.size(); ++i) {
            const Register& r = registers[i];
            Json x = Json::object();
            x["name"] = r.name;
            x["signal"] = r.signal;
            x["bit"] = r.bit;
            x["instance"] = i < regInst.size() ? regInst[i] : std::string();
            x["cell"] = library->seqCells[regCell[i]].name;
            x["kind"] = r.kind == RegKind::Latch ? "latch" : "dff";
            x["q_input"] = r.qIn;
            x["d_output"] = r.dOut;
            x[r.kind == RegKind::Latch ? "enable" : "clock"] = ref(r.clk);
            if (r.rst.valid()) {
                x["reset"] = ref(r.rst);
                x["reset_value"] = r.rstValue;
            }
            x["negedge"] = r.negEdge;
            jr.push(std::move(x));
        }
        j["registers"] = std::move(jr);
    }
    return j;
}

MappedNetlist MappedNetlist::fromJson(const Json& j, std::shared_ptr<const Library> lib) {
    MappedNetlist nl;
    nl.moduleName = j.at("module").asString();
    nl.library = std::move(lib);
    for (const Json& p : j.at("ports").items()) {
        PortInfo pi;
        pi.name = p.at("name").asString();
        pi.isInput = p.at("direction").asString() == "input";
        pi.width = static_cast<int>(p.at("width").asInt());
        pi.msb = static_cast<int>(p.at("msb").asInt());
        pi.lsb = static_cast<int>(p.at("lsb").asInt());
        pi.isVector = p.at("vector").asBool();
        nl.ports.push_back(pi);
    }
    for (const Json& n : j.at("nets").items()) {
        MappedNet mn;
        mn.name = n.at("name").asString();
        const std::string& k = n.at("kind").asString();
        mn.kind = k == "input"    ? MappedNet::Kind::Input
                  : k == "const0" ? MappedNet::Kind::Const0
                  : k == "const1" ? MappedNet::Kind::Const1
                  : k == "state"  ? MappedNet::Kind::State
                                  : MappedNet::Kind::Cell;
        nl.nets.push_back(mn);
    }
    const size_t nn = nl.nets.size();
    for (NetId id = 0; id < nn; ++id) {
        if (nl.nets[id].kind == MappedNet::Kind::Const0) nl.consts_[0] = id;
        if (nl.nets[id].kind == MappedNet::Kind::Const1) nl.consts_[1] = id;
    }
    auto netIdx = [&](const Json& v) {
        int64_t x = v.asInt();
        if (x < 0 || static_cast<size_t>(x) >= nn)
            throw CoreFlowError("netlist JSON: net index out of range");
        return static_cast<NetId>(x);
    };
    for (const Json& v : j.at("inputs").items()) nl.inputs.push_back(netIdx(v));
    for (const Json& c : j.at("cells").items()) {
        MappedCell mc;
        mc.name = c.at("name").asString();
        int idx = nl.library->indexOf(c.at("type").asString());
        if (idx < 0)
            throw CoreFlowError("netlist JSON: cell type '" + c.at("type").asString() +
                                "' is not in library '" + nl.library->name + "'");
        mc.cellIdx = static_cast<uint32_t>(idx);
        for (const Json& v : c.at("input_nets").items()) mc.inputs.push_back(netIdx(v));
        mc.output = netIdx(c.at("output_net"));
        nl.nets[mc.output].driver = static_cast<int>(nl.cells.size());
        nl.cells.push_back(std::move(mc));
    }
    for (const Json& o : j.at("outputs").items()) {
        const Json* ps = o.find("pseudo");
        nl.outputs.push_back({o.at("name").asString(), netIdx(o.at("net")), ps && ps->asBool()});
    }
    if (const Json* jr = j.find("registers")) {
        auto ref = [](const Json& x) {
            SigRef r;
            r.idx = static_cast<int>(x.at("index").asInt());
            r.viaOutput = x.at("via_output").asBool();
            return r;
        };
        for (const Json& x : jr->items()) {
            Register r;
            r.name = x.at("name").asString();
            r.signal = x.at("signal").asString();
            r.bit = static_cast<int>(x.at("bit").asInt());
            r.kind = x.at("kind").asString() == "latch" ? RegKind::Latch : RegKind::Dff;
            r.qIn = static_cast<int>(x.at("q_input").asInt());
            r.dOut = static_cast<int>(x.at("d_output").asInt());
            r.clk = ref(x.at(r.kind == RegKind::Latch ? "enable" : "clock"));
            if (const Json* rs = x.find("reset")) {
                r.rst = ref(*rs);
                r.rstValue = x.at("reset_value").asBool();
            }
            r.negEdge = x.at("negedge").asBool();
            int ci = -1;
            for (size_t k = 0; k < nl.library->seqCells.size(); ++k)
                if (nl.library->seqCells[k].name == x.at("cell").asString()) ci = static_cast<int>(k);
            if (ci < 0)
                throw CoreFlowError("netlist JSON: sequential cell '" + x.at("cell").asString() +
                                    "' is not in library '" + nl.library->name + "'");
            nl.regCell.push_back(static_cast<uint32_t>(ci));
            nl.regInst.push_back(x.at("instance").asString());
            nl.nets[nl.inputs[static_cast<size_t>(r.qIn)]].driver = static_cast<int>(nl.registers.size());
            nl.registers.push_back(std::move(r));
        }
    }
    return nl;
}

Cost computeCost(const MappedNetlist& nl) {
    Cost c;
    std::vector<double> arrival(nl.nets.size(), 0.0);
    std::vector<unsigned> level(nl.nets.size(), 0);
    for (size_t i = 0; i < nl.registers.size(); ++i) {  // register outputs start a new timing path
        const SeqCell& sc = nl.library->seqCells[nl.regCell[i]];
        arrival[nl.inputs[static_cast<size_t>(nl.registers[i].qIn)]] = sc.delay;
        c.area += sc.area;
    }
    for (const MappedCell& cell : nl.cells) {
        const Cell& lc = nl.cellOf(cell);
        double a = 0;
        unsigned l = 0;
        for (NetId in : cell.inputs) {
            a = std::max(a, arrival[in]);
            l = std::max(l, level[in]);
        }
        arrival[cell.output] = a + lc.delay;
        level[cell.output] = l + 1;
        c.area += lc.area;
    }
    c.gates = nl.cells.size() + nl.registers.size();
    std::vector<double> setup(nl.outputs.size(), 0.0);
    for (size_t i = 0; i < nl.registers.size(); ++i)  // D pins are timing endpoints that need setup time
        setup[static_cast<size_t>(nl.registers[i].dOut)] = nl.library->seqCells[nl.regCell[i]].setup;
    for (size_t k = 0; k < nl.outputs.size(); ++k) {
        const auto& o = nl.outputs[k];
        c.delay = std::max(c.delay, arrival[o.net] + setup[k]);
        c.depth = std::max(c.depth, level[o.net]);
    }
    return c;
}

}  // namespace coreflow
