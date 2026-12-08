#include <catch2/catch_test_macros.hpp>

#include "coreflow/optimization/pass_manager.hpp"
#include "coreflow/synthesis/cost.hpp"
#include "helpers.hpp"

using namespace cftest;

namespace {
Network build(const std::function<NodeId(Network&, NodeId, NodeId, NodeId)>& f) {
    Network n;
    NodeId a = n.addInput("a"), b = n.addInput("b"), c = n.addInput("c");
    n.addOutput("o", f(n, a, b, c));
    return n;
}
}  // namespace

TEST_CASE("Pass: constant folding and propagation", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId) {
        NodeId t = g.addGate(NodeType::And, a, g.addConst(false));  // 0
        NodeId u = g.addGate(NodeType::Or, t, b);                   // b
        return g.addGate(NodeType::Xor, u, g.addConst(true));       // ~b
    });
    Network r = passConstantFolding(n);
    REQUIRE(r.gateCount() == 1);
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Pass: identities and complement elimination", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId) {
        NodeId same = g.addGate(NodeType::And, a, a);                            // a
        NodeId comp = g.addGate(NodeType::And, b, g.addGate(NodeType::Not, b));  // 0
        return g.addGate(NodeType::Or, same, comp);
    });
    Network r = passBooleanIdentities(n);
    REQUIRE(r.gateCount() < n.gateCount());
    r = passConstantFolding(r);  // a | 0 remains for the folding family
    REQUIRE(r.gateCount() == 0);
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Pass: double negation", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId) {
        return g.addGate(NodeType::And, g.addGate(NodeType::Not, g.addGate(NodeType::Not, a)), b);
    });
    Network r = passDoubleNegation(n);
    REQUIRE(r.gateCount() == 1);
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Pass: absorption", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId c) {
        NodeId t = g.addGate(NodeType::And, a, b);
        NodeId u = g.addGate(NodeType::Or, a, t);  // a | (a & b) = a
        return g.addGate(NodeType::And, u, c);
    });
    Network r = passAbsorption(n);
    REQUIRE(r.gateCount() == 1);
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Pass: mux simplification", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId) {
        NodeId m1 = g.addGate(NodeType::Mux, a, g.addConst(false), g.addConst(true));  // a
        NodeId m2 = g.addGate(NodeType::Mux, a, b, b);                                 // b
        return g.addGate(NodeType::Xor, m1, m2);
    });
    Network r = passMuxSimplification(n);
    REQUIRE(r.gateCount() == 1);
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Pass: common-factor extraction", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId c) {
        return g.addGate(NodeType::Or, g.addGate(NodeType::And, a, b), g.addGate(NodeType::And, a, c));
    });
    REQUIRE(n.gateCount() == 3);
    Network r = passCommonFactor(n);
    REQUIRE(r.gateCount() == 2);  // a & (b | c)
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Pass: De Morgan fuses inverters into NAND/NOR", "[opt]") {
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId c) {
        NodeId nand = g.addGate(NodeType::Not, g.addGate(NodeType::And, a, b));  // -> NAND
        NodeId nor = g.addGate(NodeType::And, g.addGate(NodeType::Not, nand), g.addGate(NodeType::Not, c));
        return nor;
    });
    Network r = passDeMorgan(n);
    REQUIRE(r.gateCount() < n.gateCount());
    REQUIRE(equivalent(n, r));
}

TEST_CASE("Passes preserve function on random networks", "[opt][property]") {
    for (uint32_t seed = 1; seed <= 25; ++seed) {
        Network n = randomNetwork(seed, 5, 30, 3);
        for (const PassSpec& p : allPasses()) {
            Network r = p.run(n);
            INFO("pass " << p.name << " seed " << seed);
            REQUIRE(equivalent(n, r));
        }
    }
}

TEST_CASE("PassManager accepts only strictly improving passes", "[opt][passmanager]") {
    // A cost function that prefers MORE gates: no pass that removes logic may be adopted.
    Network n = build([](Network& g, NodeId a, NodeId b, NodeId) {
        return g.addGate(NodeType::And, g.addGate(NodeType::And, a, b),
                         g.addGate(NodeType::And, a, b));  // duplicate logic
    });
    CostFn backwards = [](const Network& x) {
        Cost c;
        c.area = 100.0 - static_cast<double>(x.gateCount());
        c.gates = 100 - x.gateCount();
        return c;
    };
    Network copy = n;
    PassManager pm(allPasses());
    auto res = pm.run(copy, backwards, Objective::Area, 5);
    REQUIRE(copy.gateCount() >= n.gateCount());
    for (const auto& r : res.records) REQUIRE((!r.accepted || r.after.area < r.before.area));
    REQUIRE(res.converged);
}

TEST_CASE("PassManager improves a redundant network and never worsens the cost", "[opt][passmanager]") {
    auto lib = std::make_shared<const Library>(Library::load("generic"));
    CostFn cost = makeMappedCostFn(lib, Objective::Area);
    for (uint32_t seed = 100; seed < 115; ++seed) {
        Network n = randomNetwork(seed, 4, 25, 2);
        Network copy = n;
        Cost before = cost(copy);
        PassManager(allPasses()).run(copy, cost, Objective::Area, 10);
        Cost after = cost(copy);
        REQUIRE(after.area <= before.area + 1e-9);
        REQUIRE(equivalent(n, copy));
    }
}
