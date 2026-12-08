#include "coreflow/mapping/netlist.hpp"

#include <algorithm>
#include <set>
#include <unordered_map>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

NetId MappedNetlist::addInput(std::string name) {
    nets.push_back({std::move(name), MappedNet::Kind::Input, -1});
    inputs.push_back(static_cast<NetId>(nets.size() - 1));
    return inputs.back();
}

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
    for (NetId in : inputs) used.insert(nets[in].name);
    // the first output that reads a cell-driven net lends it its name (drives the port directly)
    std::set<NetId> named;
    for (const auto& o : outputs)
        if (nets[o.net].kind == MappedNet::Kind::Cell && !named.count(o.net)) {
            nets[o.net].name = o.name;
            named.insert(o.net);
            used.insert(o.name);
        }
    for (const auto& o : outputs) used.insert(o.name);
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
}

Network MappedNetlist::toNetwork() const {
    Network net;
    net.setModuleName(moduleName);
    net.ports() = ports;
    RuleSet rs;  // keep the cell structure: no simplification
    NetBuilder b(net, rs);
    std::vector<NodeId> val(nets.size(), kInvalidNode);
    for (NetId in : inputs) val[in] = net.addInput(nets[in].name);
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
        jo.push(std::move(x));
    }
    j["outputs"] = std::move(jo);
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
    for (const Json& o : j.at("outputs").items())
        nl.outputs.push_back({o.at("name").asString(), netIdx(o.at("net"))});
    return nl;
}

Cost computeCost(const MappedNetlist& nl) {
    Cost c;
    std::vector<double> arrival(nl.nets.size(), 0.0);
    std::vector<unsigned> level(nl.nets.size(), 0);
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
    c.gates = nl.cells.size();
    for (const auto& o : nl.outputs) {
        c.delay = std::max(c.delay, arrival[o.net]);
        c.depth = std::max(c.depth, level[o.net]);
    }
    return c;
}

}  // namespace coreflow
