#include <catch2/catch_test_macros.hpp>

#include "helpers.hpp"

using namespace cftest;

static Network diamond() {
    Network n;
    NodeId a = n.addInput("a"), b = n.addInput("b");
    NodeId x = n.addGate(NodeType::And, a, b);
    NodeId y = n.addGate(NodeType::Or, a, x);
    NodeId z = n.addGate(NodeType::Xor, x, y);
    n.addOutput("z", z);
    return n;
}

TEST_CASE("Network: topological order puts fan-ins first", "[ir]") {
    Network n = diamond();
    auto order = n.topologicalOrder();
    std::vector<int> pos(n.size());
    for (size_t i = 0; i < order.size(); ++i) pos[order[i]] = static_cast<int>(i);
    for (NodeId id : order)
        for (NodeId f : n.fanin(id)) REQUIRE(pos[f] < pos[id]);
    REQUIRE_FALSE(n.hasCycle());
}

TEST_CASE("Network: cycle detection reports the cycle", "[ir]") {
    Network n;
    NodeId a = n.addInput("a");
    NodeId g1 = n.addGate(NodeType::And, a, a);
    NodeId g2 = n.addGate(NodeType::Not, g1);
    n.addOutput("o", g2);
    n.setFanin(g1, 1, g2);  // g1 = a & ~g1... closes a loop
    REQUIRE(n.hasCycle());
    auto cyc = n.findCycle();
    REQUIRE(cyc.size() == 2);
    REQUIRE_THROWS_AS(n.topologicalOrder(), CoreFlowError);
}

TEST_CASE("Network: fan-out, cones, support, levels", "[ir]") {
    Network n = diamond();
    NodeId a = n.inputs()[0], b = n.inputs()[1];
    REQUIRE(n.fanoutCount(a) == 2);  // x and y
    REQUIRE(n.fanoutCount(b) == 1);
    NodeId z = n.driverOf(n.outputs()[0]);
    REQUIRE(n.faninCone(z).size() == 5);  // a, b, x, y, z
    REQUIRE(n.supportOf(z).size() == 2);
    auto fo = n.fanoutCone(a);
    REQUIRE(fo.size() == 5);  // a, x, y, z, output
    REQUIRE(n.depth() == 3);
}

TEST_CASE("Network: replaceNode rewires users and dead nodes are removed", "[ir]") {
    Network n = diamond();
    NodeId x = n.driverOf(n.outputs()[0]);
    NodeId a = n.inputs()[0];
    n.replaceNode(x, a);  // output now driven directly by a
    REQUIRE(n.driverOf(n.outputs()[0]) == a);
    size_t removed = n.eliminateDead();
    REQUIRE(removed == 3);  // and, or, xor
    REQUIRE(n.gateCount() == 0);
    Network c = n.compacted();
    REQUIRE(c.size() == 3);  // 2 inputs + output
}

TEST_CASE("Network: structural hashing merges duplicates", "[ir]") {
    Network n;
    NodeId a = n.addInput("a"), b = n.addInput("b");
    NodeId x1 = n.addGate(NodeType::And, a, b);
    NodeId x2 = n.addGate(NodeType::And, b, a);  // commuted duplicate
    n.addOutput("o", n.addGate(NodeType::Or, x1, x2));
    Network h = structuralHash(n);
    REQUIRE(h.gateCount() == 2);
    REQUIRE(equivalent(n, h));
}

TEST_CASE("Network: evaluate matches gate semantics for every type", "[ir]") {
    for (NodeType t :
         {NodeType::And, NodeType::Or, NodeType::Xor, NodeType::Nand, NodeType::Nor, NodeType::Xnor}) {
        Network n;
        NodeId a = n.addInput("a"), b = n.addInput("b");
        n.addOutput("o", n.addGate(t, a, b));
        for (int m = 0; m < 4; ++m)
            REQUIRE(n.evaluate({(m & 1) != 0, (m & 2) != 0})[0] == evalGate(t, m & 1, (m >> 1) & 1));
    }
    Network n;
    NodeId s = n.addInput("s"), d0 = n.addInput("d0"), d1 = n.addInput("d1");
    n.addOutput("o", n.addGate(NodeType::Mux, s, d0, d1));
    REQUIRE(n.evaluate({true, false, true})[0]);  // s=1 picks d1
    REQUIRE_FALSE(n.evaluate({false, false, true})[0]);
}
