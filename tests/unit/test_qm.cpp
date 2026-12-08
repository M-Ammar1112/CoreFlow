#include <catch2/catch_test_macros.hpp>

#include "coreflow/synthesis/qm.hpp"
#include "helpers.hpp"

using namespace cftest;

namespace {
bool coverMatches(const std::vector<Implicant>& cover, const std::vector<uint32_t>& on,
                  const std::vector<uint32_t>& dc, unsigned n) {
    for (uint32_t m = 0; m < (1u << n); ++m) {
        bool covered = false;
        for (const auto& i : cover) covered |= i.covers(m);
        bool isOn = std::find(on.begin(), on.end(), m) != on.end();
        bool isDc = std::find(dc.begin(), dc.end(), m) != dc.end();
        if (isOn && !covered) return false;
        if (!isOn && !isDc && covered) return false;
    }
    return true;
}
}  // namespace

TEST_CASE("QM: textbook example (4 variables)", "[qm]") {
    // f = sum m(4,8,10,11,12,15) + d(9,14)  -> 3 terms: BC' ... classic result has 4 primes / minimal 3-4
    // terms
    std::vector<uint32_t> on{4, 8, 10, 11, 12, 15}, dc{9, 14};
    QmResult r = quineMcCluskey(4, on, dc);
    REQUIRE(coverMatches(r.cover, on, dc, 4));
    REQUIRE(r.exactCover);
    REQUIRE(r.cover.size() <= 4);
}

TEST_CASE("QM: constants and single minterm", "[qm]") {
    REQUIRE(quineMcCluskey(3, {}).cover.empty());
    QmResult all = quineMcCluskey(2, {0, 1, 2, 3});
    REQUIRE(all.cover.size() == 1);
    REQUIRE(all.cover[0].mask == 3);  // tautology: every variable is don't-care
    QmResult one = quineMcCluskey(3, {5});
    REQUIRE(one.cover.size() == 1);
    REQUIRE(one.cover[0].literals(3) == 3);
}

TEST_CASE("QM: XOR parity has no merging - 2^(n-1) primes", "[qm]") {
    std::vector<uint32_t> on;
    for (uint32_t m = 0; m < 16; ++m)
        if (__builtin_popcount(m) & 1) on.push_back(m);
    QmResult r = quineMcCluskey(4, on);
    REQUIRE(r.primes.size() == 8);
    REQUIRE(r.cover.size() == 8);
}

TEST_CASE("QM: result is a correct cover for random functions", "[qm][property]") {
    std::mt19937 rng(5);
    for (int t = 0; t < 60; ++t) {
        unsigned n = 2 + rng() % 5;
        std::vector<uint32_t> on, dc;
        for (uint32_t m = 0; m < (1u << n); ++m) {
            unsigned r = rng() % 8;
            if (r < 3)
                on.push_back(m);
            else if (r == 3)
                dc.push_back(m);
        }
        QmResult r = quineMcCluskey(n, on, dc);
        INFO("trial " << t << " n=" << n);
        REQUIRE(coverMatches(r.cover, on, dc, n));
        for (const auto& e : r.essentials)
            REQUIRE(std::find(r.primes.begin(), r.primes.end(), e) != r.primes.end());
    }
}

TEST_CASE("QM: every prime is an implicant and none is subsumed", "[qm]") {
    std::vector<uint32_t> on{0, 1, 2, 5, 6, 7, 8, 9, 10, 14};
    QmResult r = quineMcCluskey(4, on);
    for (size_t i = 0; i < r.primes.size(); ++i) {
        for (uint32_t m = 0; m < 16; ++m)
            if (r.primes[i].covers(m)) REQUIRE(std::find(on.begin(), on.end(), m) != on.end());
        for (size_t j = 0; j < r.primes.size(); ++j)
            if (i != j)
                REQUIRE_FALSE(((r.primes[i].mask & r.primes[j].mask) == r.primes[j].mask &&
                               r.primes[j].covers(r.primes[i].value)));
    }
}

TEST_CASE("QM: buildMinimized reproduces the truth table", "[qm][build]") {
    std::mt19937 rng(11);
    for (int t = 0; t < 30; ++t) {
        unsigned n = 2 + rng() % 4;
        std::vector<uint64_t> table((1u << n) / 64 + 1, 0);
        for (uint32_t m = 0; m < (1u << n); ++m)
            if (rng() & 1) table[m / 64] |= 1ull << (m % 64);
        Network net;
        NetBuilder b(net, RuleSet::lowering());
        std::vector<NodeId> vars;
        for (unsigned i = 0; i < n; ++i) vars.push_back(net.addInput("x" + std::to_string(i)));
        NodeId out = buildMinimized(b, table, vars);
        net.addOutput("o", out);
        for (uint32_t m = 0; m < (1u << n); ++m) {
            std::vector<bool> in(n);
            for (unsigned i = 0; i < n; ++i) in[i] = (m >> i) & 1;
            REQUIRE(net.evaluate(in)[0] == (((table[m / 64] >> (m % 64)) & 1) != 0));
        }
    }
}
