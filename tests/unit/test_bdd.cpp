#include <catch2/catch_test_macros.hpp>

#include "coreflow/synthesis/bdd.hpp"
#include "helpers.hpp"

using namespace cftest;

TEST_CASE("BDD: canonicity - equal functions share one node", "[bdd]") {
    Bdd m(3);
    BddRef a = m.var(0), b = m.var(1), c = m.var(2);
    // a&(b|c) == (a&b)|(a&c)
    REQUIRE(m.andOp(a, m.orOp(b, c)) == m.orOp(m.andOp(a, b), m.andOp(a, c)));
    // De Morgan
    REQUIRE(m.notOp(m.andOp(a, b)) == m.orOp(m.notOp(a), m.notOp(b)));
    // x ^ x == 0, x | ~x == 1
    REQUIRE(m.xorOp(a, a) == kBddFalse);
    REQUIRE(m.orOp(a, m.notOp(a)) == kBddTrue);
}

TEST_CASE("BDD: reduction - redundant tests vanish", "[bdd]") {
    Bdd m(2);
    BddRef a = m.var(0), b = m.var(1);
    REQUIRE(m.ite(b, a, a) == a);
    REQUIRE(m.sharedSize({m.xorOp(a, b)}) == 3);  // classic XOR: 1 + 2 nodes
}

TEST_CASE("BDD: eval, anySat and sizes", "[bdd]") {
    Bdd m(3);
    BddRef f = m.andOp(m.var(0), m.notOp(m.var(2)));
    REQUIRE(m.eval(f, {true, false, false}));
    REQUIRE_FALSE(m.eval(f, {true, false, true}));
    auto sat = m.anySat(f);
    REQUIRE(sat.has_value());
    REQUIRE(m.eval(f, *sat));
    REQUIRE_FALSE(m.anySat(kBddFalse).has_value());
}

TEST_CASE("BDD: node limit is enforced", "[bdd][limits]") {
    // The middle bits of a multiplier-like / interleaved function blow up with a bad order;
    // here: the classic (x0&y0)|(x1&y1)|... with the order x0..xn,y0..yn is exponential.
    const unsigned n = 12;
    BddLimits lim;
    lim.maxNodes = 200;
    Bdd m(2 * n, lim);
    REQUIRE_THROWS_AS(([&] {
                          BddRef f = kBddFalse;
                          for (unsigned i = 0; i < n; ++i) f = m.orOp(f, m.andOp(m.var(i), m.var(n + i)));
                          return f;
                      })(),
                      BddLimitExceeded);
}

TEST_CASE("BDD: orderings change size but never the function", "[bdd][ordering]") {
    Network net = lower(
        "module m(input [3:0] a, input [3:0] b, output eq, output lt); assign eq = a == b; assign lt = a < "
        "b; endmodule");
    std::vector<unsigned> sizes;
    for (VarOrder o : {VarOrder::Natural, VarOrder::Reverse, VarOrder::Dependency}) {
        auto order = variableOrder(net, o);
        REQUIRE(order.size() == net.inputs().size());
        Bdd m(static_cast<unsigned>(net.inputs().size()));
        NetworkBdds nb = buildBdds(net, m, order);
        // check every input vector against the network
        for (unsigned v = 0; v < 256; ++v) {
            std::vector<bool> in(8), byLevel(8);
            for (unsigned i = 0; i < 8; ++i) in[i] = (v >> i) & 1;
            for (unsigned l = 0; l < 8; ++l) byLevel[l] = in[order[l]];
            auto ref = net.evaluate(in);
            for (size_t k = 0; k < nb.outputs.size(); ++k) REQUIRE(m.eval(nb.outputs[k], byLevel) == ref[k]);
        }
        sizes.push_back(static_cast<unsigned>(m.sharedSize(nb.outputs)));
    }
    REQUIRE(sizes.size() == 3);
}

TEST_CASE("BDD: BDD -> MUX network round trip", "[bdd][convert]") {
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        Network n = randomNetwork(seed, 5, 20, 2);
        auto order = variableOrder(n, VarOrder::Dependency);
        Bdd m(5);
        NetworkBdds nb = buildBdds(n, m, order);
        std::vector<NodeId> levelNode(5);
        Network dst;
        NetBuilder bd(dst, RuleSet::lowering());
        std::vector<NodeId> ins;
        for (NodeId in : n.inputs()) ins.push_back(dst.addInput(std::string(n.name(in))));
        for (unsigned l = 0; l < 5; ++l) levelNode[l] = ins[order[l]];
        std::unordered_map<BddRef, NodeId> memo;
        for (size_t k = 0; k < nb.outputs.size(); ++k)
            dst.addOutput(std::string(n.name(n.outputs()[k])),
                          bddToNodes(bd, m, nb.outputs[k], levelNode, memo));
        INFO("seed " << seed);
        REQUIRE(equivalent(n, dst));
    }
}

TEST_CASE("BDD equivalence check: proof and counterexample", "[bdd][equiv]") {
    Network a =
        lower("module m(input a, input b, input c, output y); assign y = (a & b) | (a & c); endmodule");
    Network b = lower("module m(input a, input b, input c, output y); assign y = a & (b | c); endmodule");
    Network bad = lower("module m(input a, input b, input c, output y); assign y = a & (b ^ c); endmodule");
    EquivResult ok = checkEquivalenceBdd(a, b, {});
    REQUIRE(ok.status == EquivStatus::ProvenEquivalent);
    EquivResult ne = checkEquivalenceBdd(a, bad, {});
    REQUIRE(ne.status == EquivStatus::NotEquivalent);
    REQUIRE(ne.cex.valid);
    // the counterexample must really distinguish the two networks
    std::vector<bool> in;
    for (const auto& [name, v] : ne.cex.inputs) in.push_back(v);
    REQUIRE(a.evaluate(in) != bad.evaluate(in));
}

TEST_CASE("BDD equivalence check: limit exceeded is INCONCLUSIVE, not a pass", "[bdd][equiv]") {
    Network a = randomNetwork(7, 10, 80, 2);
    BddLimits tiny;
    tiny.maxNodes = 4;
    EquivResult r = checkEquivalenceBdd(a, a, tiny);
    REQUIRE(r.status == EquivStatus::Inconclusive);
}
