#include <catch2/catch_test_macros.hpp>

#include "coreflow/analysis/analysis.hpp"
#include "coreflow/mapping/mapper.hpp"
#include "helpers.hpp"

using namespace cftest;

TEST_CASE("Library: built-ins load and are labelled illustrative", "[map][library]") {
    for (const char* name : {"generic", "nand", "nor"}) {
        Library l = Library::load(name);
        REQUIRE_FALSE(l.cells.empty());
        REQUIRE_FALSE(l.disclaimer.empty());
        for (const Cell& c : l.cells) REQUIRE(c.area > 0);
    }
    REQUIRE_THROWS_AS(Library::load("no_such_library_anywhere"), CoreFlowError);
}

TEST_CASE("Library: cell truth tables follow the function strings", "[map][library]") {
    Library l = Library::load("generic");
    const Cell* nand = l.find("NAND2");
    const Cell* mux = l.find("MUX2");
    REQUIRE(nand);
    REQUIRE(mux);
    CHECK(nand->truthTable == 0b0111);
    for (uint64_t m = 0; m < 8; ++m) {  // pins A,B,S: S ? B : A
        bool a = m & 1, b = (m >> 1) & 1, s = (m >> 2) & 1;
        CHECK(mux->func.eval(m) == (s ? b : a));
    }
}

TEST_CASE("Library: function parser rejects garbage", "[map][library]") {
    CHECK_THROWS_AS(CellFunction::parse("A & (B", {"A", "B"}), CoreFlowError);
    CHECK_THROWS_AS(CellFunction::parse("A & Z", {"A", "B"}), CoreFlowError);
}

TEST_CASE("Mapping: result is functionally identical for random networks, all libraries and objectives",
          "[map][property]") {
    for (const char* libName : {"generic", "nand", "nor"}) {
        auto lib = std::make_shared<const Library>(Library::load(libName));
        for (Objective obj : {Objective::Area, Objective::Delay, Objective::Balanced}) {
            for (uint32_t seed = 1; seed <= 12; ++seed) {
                Network n = randomNetwork(seed, 5, 25, 3);
                MapOptions mo;
                mo.objective = obj;
                MapResult r = mapNetwork(n, lib, mo);
                INFO(libName << " obj=" << toString(obj) << " seed=" << seed);
                REQUIRE(equivalent(n, r.netlist.toNetwork()));
                for (const MappedCell& c : r.netlist.cells) REQUIRE(c.cellIdx < lib->cells.size());
            }
        }
    }
}

TEST_CASE("Mapping: nand/nor libraries use only their cells", "[map][library]") {
    Network n = lower(
        "module m(input a, input b, input c, output y, output z); assign y = (a ^ b) | c; assign z = a ? b : "
        "c; endmodule");
    for (const char* libName : {"nand", "nor"}) {
        auto lib = std::make_shared<const Library>(Library::load(libName));
        MapResult r = mapNetwork(n, lib);
        for (const MappedCell& c : r.netlist.cells) REQUIRE(lib->find(lib->cells[c.cellIdx].name) != nullptr);
        REQUIRE(equivalent(n, r.netlist.toNetwork()));
    }
}

TEST_CASE("Mapping: NAND2-only cost is pure area arithmetic", "[map][cost]") {
    Network n = lower("module m(input a, input b, output y); assign y = ~(a & b); endmodule");
    auto lib = std::make_shared<const Library>(Library::load("generic"));
    MapResult r = mapNetwork(n, lib);
    Cost c = computeCost(r.netlist);
    REQUIRE(c.gates == 1);
    REQUIRE(c.area == lib->find("NAND2")->area);
    REQUIRE(c.delay == lib->find("NAND2")->delay);
}

TEST_CASE("Mapping: constant and aliased outputs are legal", "[map][edge]") {
    Network n = lower(
        "module m(input a, output y0, output y1, output y2, output y3); assign y0 = 1'b0; assign y1 = 1'b1; "
        "assign y2 = a; assign y3 = a; endmodule");
    auto lib = std::make_shared<const Library>(Library::load("generic"));
    MapResult r = mapNetwork(n, lib);
    REQUIRE(equivalent(n, r.netlist.toNetwork()));
    REQUIRE(r.netlist.outputs.size() == 4);
}

TEST_CASE("Mapping: JSON round trip", "[map][json]") {
    Network n = randomNetwork(3, 4, 15, 2);
    auto lib = std::make_shared<const Library>(Library::load("generic"));
    MapResult r = mapNetwork(n, lib);
    r.netlist.assignNames();
    MappedNetlist back = MappedNetlist::fromJson(Json::parse(r.netlist.toJson().dump()), lib);
    REQUIRE(back.cells.size() == r.netlist.cells.size());
    REQUIRE(equivalent(n, back.toNetwork()));
}

TEST_CASE("Analysis: depth, fan-out and critical path are consistent", "[analysis]") {
    Network n = lower(
        "module m(input a, input b, input c, output y); wire t = a & b; assign y = (t | c) ^ t; endmodule");
    auto lib = std::make_shared<const Library>(Library::load("generic"));
    MapResult r = mapNetwork(n, lib);
    r.netlist.assignNames();
    NetlistAnalysis an = analyze(r.netlist);
    Cost c = computeCost(r.netlist);
    REQUIRE(an.cellCount == c.gates);
    REQUIRE(an.totalArea == c.area);
    REQUIRE(an.criticalDelay == c.delay);
    REQUIRE_FALSE(an.criticalPath.empty());
}
