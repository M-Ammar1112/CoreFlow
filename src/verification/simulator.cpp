#include "coreflow/verification/simulator.hpp"

namespace coreflow {

std::vector<uint64_t> simulate(const Network& net, const std::vector<uint64_t>& in) {
    std::vector<uint64_t> val(net.size(), 0);
    for (size_t i = 0; i < net.inputs().size(); ++i) val[net.inputs()[i]] = in[i];
    for (NodeId id : net.topologicalOrder()) {
        const Node& n = net.node(id);
        switch (n.type) {
            case NodeType::Input:
                break;
            case NodeType::Constant:
                val[id] = n.constValue ? ~0ull : 0ull;
                break;
            default:
                val[id] = evalGateWord(n.type, val[n.fanin[0]], n.nfanin > 1 ? val[n.fanin[1]] : 0,
                                       n.nfanin > 2 ? val[n.fanin[2]] : 0);
        }
    }
    std::vector<uint64_t> out;
    for (NodeId o : net.outputs()) out.push_back(val[o]);
    return out;
}

std::vector<uint64_t> simulate(const MappedNetlist& nl, const std::vector<uint64_t>& in) {
    std::vector<uint64_t> val(nl.nets.size(), 0);
    for (size_t i = 0; i < nl.inputs.size(); ++i) val[nl.inputs[i]] = in[i];
    for (size_t id = 0; id < nl.nets.size(); ++id)
        if (nl.nets[id].kind == MappedNet::Kind::Const1) val[id] = ~0ull;
    for (const MappedCell& c : nl.cells) {
        const Cell& cell = nl.cellOf(c);
        const size_t k = c.inputs.size();
        uint64_t r = 0;
        for (uint64_t m = 0; m < (uint64_t{1} << k); ++m) {
            if (!((cell.truthTable >> m) & 1)) continue;
            uint64_t term = ~0ull;
            for (size_t p = 0; p < k; ++p) term &= ((m >> p) & 1) ? val[c.inputs[p]] : ~val[c.inputs[p]];
            r |= term;
        }
        val[c.output] = r;
    }
    std::vector<uint64_t> out;
    for (const auto& o : nl.outputs) out.push_back(val[o.net]);
    return out;
}

}  // namespace coreflow
