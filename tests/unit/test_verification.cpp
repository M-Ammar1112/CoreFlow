#include <catch2/catch_test_macros.hpp>

#include "coreflow/verification/sat.hpp"
#include "coreflow/verification/simulator.hpp"
#include "helpers.hpp"

using namespace cftest;

TEST_CASE("Simulator: bit-parallel simulation agrees with scalar evaluation", "[verify][sim]") {
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        Network n = randomNetwork(seed, 6, 40, 3);
        std::mt19937_64 rng(seed);
        std::vector<uint64_t> words(n.inputs().size());
        for (auto& w : words) w = rng();
        auto out = simulate(n, words);
        for (unsigned lane = 0; lane < 64; ++lane) {
            std::vector<bool> in;
            for (uint64_t w : words) in.push_back((w >> lane) & 1);
            auto ref = n.evaluate(in);
            for (size_t k = 0; k < ref.size(); ++k) REQUIRE(((out[k] >> lane) & 1) == (ref[k] ? 1u : 0u));
        }
    }
}

TEST_CASE("Simulation equivalence: exhaustive is a proof, random is not", "[verify][sim]") {
    Network a = lower("module m(input [3:0] a, input [3:0] b, output [4:0] s); assign s = a + b; endmodule");
    SimOptions ex;
    ex.mode = "exhaustive";
    EquivResult r = simulateEquivalence(a, a, ex);
    CHECK(r.status == EquivStatus::ProvenEquivalent);
    CHECK(r.vectors == 256);
    CHECK(r.exhaustive);
    SimOptions rnd;
    rnd.mode = "random";
    rnd.randomVectors = 500;
    EquivResult q = simulateEquivalence(a, a, rnd);
    CHECK(q.status == EquivStatus::SimulationPassed);
    CHECK_FALSE(q.exhaustive);
}

TEST_CASE("Simulation equivalence: auto switches on the exhaustive limit", "[verify][sim]") {
    Network a = lower(
        "module m(input [9:0] a, input [9:0] b, output y); assign y = a == b; endmodule");  // 20 input bits
    SimOptions so;
    so.exhaustiveLimit = 18;
    CHECK(simulateEquivalence(a, a, so).status == EquivStatus::SimulationPassed);
    so.exhaustiveLimit = 20;
    CHECK(simulateEquivalence(a, a, so).status == EquivStatus::ProvenEquivalent);
}

TEST_CASE("Simulation equivalence: a one-minterm difference is found exhaustively", "[verify][sim]") {
    Network a = lower("module m(input [3:0] x, output y); assign y = 1'b0; endmodule");
    Network b = lower("module m(input [3:0] x, output y); assign y = (x == 4'd11); endmodule");
    SimOptions ex;
    ex.mode = "exhaustive";
    EquivResult r = simulateEquivalence(a, b, ex);
    REQUIRE(r.status == EquivStatus::NotEquivalent);
    REQUIRE(r.cex.valid);
    CHECK(r.cex.output == "y");
    CHECK(r.cex.expected == false);
    CHECK(r.cex.actual == true);
}

TEST_CASE("RTL evaluator is independent and matches lowering", "[verify][rtl]") {
    const char* src =
        "module m(input [3:0] a, input [3:0] b, input s, output [4:0] sum, output lt, output [3:0] m);\n"
        "assign sum = a + b; assign lt = a < b; assign m = s ? a : b; endmodule";
    Diagnostics d;
    ast::Design des;
    frontend::parseSource(src, "t.v", d, des);
    RtlEvaluator rtl(des, "m");
    Network n = frontend::elaborate(des, "m", d).network;
    SimOptions ex;
    ex.mode = "exhaustive";
    EquivResult r = simulateAgainstRtl(rtl, n, ex);
    REQUIRE(r.status == EquivStatus::ProvenEquivalent);
    REQUIRE(r.vectors == 512);
    // spot check the interpreter itself against arithmetic
    auto out = rtl.eval({9, 8, 1});
    CHECK(out[0] == 17);
    CHECK(out[1] == 0);
    CHECK(out[2] == 9);
}

TEST_CASE("RTL evaluator catches a deliberately wrong network", "[verify][rtl]") {
    Diagnostics d;
    ast::Design des;
    frontend::parseSource("module m(input a, input b, output y); assign y = a & b; endmodule", "t.v", d, des);
    RtlEvaluator rtl(des, "m");
    Network wrong = lower("module m(input a, input b, output y); assign y = a | b; endmodule");
    SimOptions ex;
    ex.mode = "exhaustive";
    CHECK(simulateAgainstRtl(rtl, wrong, ex).status == EquivStatus::NotEquivalent);
}

TEST_CASE("SAT: simple satisfiable, unsatisfiable and limit cases", "[verify][sat]") {
    // (x1 | x2) & (~x1 | x2) & (~x2 | x3)
    SatResult s = solveSat(3, {{1, 2}, {-1, 2}, {-2, 3}}, 1000, 3);
    REQUIRE(s.status == SatResult::Status::Sat);
    CHECK(s.model[2]);
    CHECK(s.model[3]);
    // x & ~x
    CHECK(solveSat(1, {{1}, {-1}}, 1000, 1).status == SatResult::Status::Unsat);
    // pigeonhole 4 into 3 is UNSAT but needs search; a tiny limit yields Unknown
    std::vector<std::vector<int>> php;
    auto v = [](int p, int h) { return p * 3 + h + 1; };
    for (int p = 0; p < 4; ++p) php.push_back({v(p, 0), v(p, 1), v(p, 2)});
    for (int h = 0; h < 3; ++h)
        for (int p = 0; p < 4; ++p)
            for (int q = p + 1; q < 4; ++q) php.push_back({-v(p, h), -v(q, h)});
    CHECK(solveSat(12, php, 100000, 12).status == SatResult::Status::Unsat);
    CHECK(solveSat(12, php, 1, 12).status == SatResult::Status::Unknown);
}

TEST_CASE("SAT miter agrees with BDD on random network pairs", "[verify][sat][property]") {
    for (uint32_t seed = 1; seed <= 15; ++seed) {
        Network a = randomNetwork(seed, 5, 20, 2);
        Network b = (seed % 2) ? a : randomNetwork(seed + 1000, 5, 20, 2);
        EquivResult bdd = checkEquivalenceBdd(a, b, {});
        EquivResult sat = checkEquivalenceSat(a, b, 1000000);
        INFO("seed " << seed);
        REQUIRE(bdd.status == sat.status);
        if (sat.status == EquivStatus::NotEquivalent) {
            REQUIRE(sat.cex.valid);
            std::vector<bool> in;
            for (const auto& [nm, val] : sat.cex.inputs) in.push_back(val);
            REQUIRE(a.evaluate(in) != b.evaluate(in));
        }
    }
}
