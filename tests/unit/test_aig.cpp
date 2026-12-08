#include <catch2/catch_test_macros.hpp>

#include "coreflow/synthesis/aig.hpp"
#include "helpers.hpp"

using namespace cftest;

TEST_CASE("AIG: structural hashing and trivial simplification", "[aig]") {
    Aig g;
    Lit a = g.addInput("a"), b = g.addInput("b");
    REQUIRE(g.mkAnd(a, b) == g.mkAnd(b, a));
    REQUIRE(g.mkAnd(a, kLitFalse) == kLitFalse);
    REQUIRE(g.mkAnd(a, kLitTrue) == a);
    REQUIRE(g.mkAnd(a, a) == a);
    REQUIRE(g.mkAnd(a, litNot(a)) == kLitFalse);
    REQUIRE(g.numAnds() == 1);
}

TEST_CASE("AIG: conversion to and from Network preserves function", "[aig][property]") {
    for (uint32_t seed = 1; seed <= 30; ++seed) {
        Network n = randomNetwork(seed, 5, 30, 3);
        Aig g = Aig::fromNetwork(n);
        INFO("seed " << seed);
        REQUIRE(equivalent(n, g.toNetwork()));
        Aig r = g.rewritten();
        REQUIRE(equivalent(n, r.toNetwork()));
        Aig bal = g.balanced();
        REQUIRE(equivalent(n, bal.toNetwork()));
    }
}

TEST_CASE("AIG: balancing reduces the depth of a chain", "[aig]") {
    Aig g;
    std::vector<Lit> in;
    for (int i = 0; i < 16; ++i) in.push_back(g.addInput("i" + std::to_string(i)));
    Lit acc = in[0];
    for (int i = 1; i < 16; ++i) acc = g.mkAnd(acc, in[static_cast<size_t>(i)]);
    g.addOutput("o", acc);
    REQUIRE(g.depth() == 15);
    Aig b = g.balanced();
    REQUIRE(b.depth() == 4);
    REQUIRE(b.numAnds() == 15);
}

TEST_CASE("AIG: rewriting never increases the AND count", "[aig]") {
    for (uint32_t seed = 40; seed < 55; ++seed) {
        Aig g = Aig::fromNetwork(randomNetwork(seed, 6, 40, 2));
        REQUIRE(g.rewritten().numAnds() <= g.numAnds());
    }
}
