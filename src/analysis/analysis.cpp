#include "coreflow/analysis/analysis.hpp"

#include <algorithm>

namespace coreflow {

NetlistAnalysis analyze(const MappedNetlist& nl) {
    NetlistAnalysis a;
    for (NetId in : nl.inputs)
        if (nl.nets[in].kind != MappedNet::Kind::State) ++a.numInputBits;
    for (const auto& o : nl.outputs)
        if (!o.pseudo) ++a.numOutputBits;
    a.arrival.assign(nl.nets.size(), 0.0);
    std::vector<unsigned> netLevel(nl.nets.size(), 0);
    std::vector<int> pred(nl.nets.size(), -1);  // the input net that determines the arrival of a cell output
    std::vector<size_t> loads(nl.nets.size(), 0);
    a.cellLevel.assign(nl.cells.size(), 0);
    for (size_t ri = 0; ri < nl.registers.size(); ++ri) {  // registers: a path starts at Q after clock-to-Q
        const SeqCell& sc = nl.library->seqCells[nl.regCell[ri]];
        const Register& r = nl.registers[ri];
        a.arrival[nl.inputs[static_cast<size_t>(r.qIn)]] = sc.delay;
        ++a.registerCount;
        ++a.cellCount;
        ++a.cellsByType[sc.name];
        a.areaByType[sc.name] += sc.area;
        a.totalArea += sc.area;
        a.registerArea += sc.area;
        ++loads[nl.outputs[static_cast<size_t>(r.dOut)].net];
        ++loads[nl.netOf(r.clk)];
        if (r.rst.valid()) ++loads[nl.netOf(r.rst)];
    }
    for (size_t ci = 0; ci < nl.cells.size(); ++ci) {
        const MappedCell& c = nl.cells[ci];
        const Cell& lc = nl.cellOf(c);
        double worst = 0;
        unsigned lvl = 0;
        int worstNet = -1;
        for (NetId in : c.inputs) {
            ++loads[in];
            if (worstNet < 0 || a.arrival[in] > worst) {
                worst = a.arrival[in];
                worstNet = static_cast<int>(in);
            }
            lvl = std::max(lvl, netLevel[in]);
        }
        a.arrival[c.output] = worst + lc.delay;
        netLevel[c.output] = lvl + 1;
        a.cellLevel[ci] = lvl + 1;
        pred[c.output] = worstNet;
        ++a.cellCount;
        ++a.cellsByType[lc.name];
        a.areaByType[lc.name] += lc.area;
        a.totalArea += lc.area;
    }
    for (const auto& o : nl.outputs)
        if (!o.pseudo) ++loads[o.net];
    size_t drivers = 0, loadSum = 0;
    for (NetId id = 0; id < nl.nets.size(); ++id) {
        auto k = nl.nets[id].kind;
        if ((k == MappedNet::Kind::Input || k == MappedNet::Kind::Cell || k == MappedNet::Kind::State) &&
            loads[id] > 0) {
            ++drivers;
            loadSum += loads[id];
            a.maxFanout = std::max(a.maxFanout, loads[id]);
        }
    }
    a.avgFanout = drivers ? static_cast<double>(loadSum) / static_cast<double>(drivers) : 0.0;
    // critical path
    // endpoints: real outputs, and register D pins (arrival + setup time)
    int endNet = -1;
    std::vector<double> setup(nl.outputs.size(), 0.0);
    std::vector<std::string> endName(nl.outputs.size());
    for (size_t ri = 0; ri < nl.registers.size(); ++ri) {
        const size_t d = static_cast<size_t>(nl.registers[ri].dOut);
        setup[d] = nl.library->seqCells[nl.regCell[ri]].setup;
        endName[d] = nl.registers[ri].name + " (D pin)";
    }
    for (size_t k = 0; k < nl.outputs.size(); ++k) {
        const auto& o = nl.outputs[k];
        a.maxDepth = std::max(a.maxDepth, netLevel[o.net]);
        const double t = a.arrival[o.net] + setup[k];
        if (endNet < 0 || t > a.criticalDelay) {
            a.criticalDelay = t;
            endNet = static_cast<int>(o.net);
            a.criticalOutput = endName[k].empty() ? o.name : endName[k];
        }
    }
    std::vector<PathStep> rev;
    for (int n = endNet; n >= 0;) {
        const MappedNet& net = nl.nets[static_cast<size_t>(n)];
        PathStep s;
        s.net = net.name;
        s.arrival = a.arrival[static_cast<size_t>(n)];
        if (net.kind == MappedNet::Kind::Cell) {
            const MappedCell& c = nl.cells[static_cast<size_t>(net.driver)];
            s.instance = c.name;
            s.cellType = nl.cellOf(c).name;
            s.delay = nl.cellOf(c).delay;
            n = pred[static_cast<size_t>(n)];
        } else if (net.kind == MappedNet::Kind::State) {
            const size_t ri = static_cast<size_t>(net.driver);
            s.instance = nl.regInst[ri];
            s.cellType = nl.library->seqCells[nl.regCell[ri]].name;
            s.delay = nl.library->seqCells[nl.regCell[ri]].delay;
            n = -1;
        } else {
            s.instance = net.name;
            n = -1;
        }
        rev.push_back(std::move(s));
    }
    a.criticalPath.assign(rev.rbegin(), rev.rend());
    return a;
}

Json toJson(const NetlistAnalysis& a, bool includeArrivals) {
    Json j = Json::object();
    j["cells"] = a.cellCount;
    j["total_area"] = a.totalArea;
    j["registers"] = a.registerCount;
    j["register_area"] = a.registerArea;
    j["max_depth"] = a.maxDepth;
    j["average_fanout"] = a.avgFanout;
    j["max_fanout"] = a.maxFanout;
    j["critical_path_delay"] = a.criticalDelay;
    j["critical_output"] = a.criticalOutput;
    Json byType = Json::object();
    for (const auto& [k, v] : a.cellsByType) {
        Json e = Json::object();
        e["count"] = v;
        e["area"] = a.areaByType.at(k);
        byType[k] = std::move(e);
    }
    j["cells_by_type"] = std::move(byType);
    Json path = Json::array();
    for (const auto& s : a.criticalPath) {
        Json e = Json::object();
        e["instance"] = s.instance;
        e["cell"] = s.cellType;
        e["net"] = s.net;
        e["delay"] = s.delay;
        e["arrival"] = s.arrival;
        path.push(std::move(e));
    }
    j["critical_path"] = std::move(path);
    if (includeArrivals) {
        Json arr = Json::array();
        for (double d : a.arrival) arr.push(d);
        j["net_arrival_times"] = std::move(arr);
    }
    return j;
}

NetworkStats analyzeNetwork(const Network& n) {
    NetworkStats s;
    s.inputs = n.inputs().size();
    s.outputs = n.outputs().size();
    s.gates = n.gateCount();
    s.depth = n.depth();
    for (NodeId id : n.topologicalOrder())
        if (isGate(n.type(id)) && n.type(id) != NodeType::Buffer) ++s.byType[toString(n.type(id))];
    return s;
}

Json toJson(const NetworkStats& s) {
    Json j = Json::object();
    j["inputs"] = s.inputs;
    j["outputs"] = s.outputs;
    j["gates"] = s.gates;
    j["depth"] = s.depth;
    Json t = Json::object();
    for (const auto& [k, v] : s.byType) t[k] = v;
    j["by_type"] = std::move(t);
    return j;
}

}  // namespace coreflow
