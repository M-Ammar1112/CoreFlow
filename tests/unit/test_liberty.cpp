// Liberty (.lib) reader: function syntax, cell classification, delay/area extraction, and a full flow run.
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>

#include "coreflow/mapping/liberty.hpp"
#include "coreflow/synthesis/flow.hpp"

using namespace coreflow;
using Catch::Matchers::ContainsSubstring;

namespace {
const std::string kMini = std::string(COREFLOW_SOURCE_DIR) + "/tests/data/mini.lib";

uint64_t truth(const std::string& fn, const std::vector<std::string>& pins) {
    const std::string e = libertyFunctionToExpr(fn);
    CellFunction f = CellFunction::parse(e, pins);
    uint64_t t = 0;
    for (uint64_t m = 0; m < (uint64_t{1} << pins.size()); ++m)
        if (f.eval(m)) t |= uint64_t{1} << m;
    return t;
}
bool hasNote(const Library& l, const std::string& s) {
    return std::any_of(l.notes.begin(), l.notes.end(),
                       [&](const std::string& n) { return n.find(s) != std::string::npos; });
}
}  // namespace

TEST_CASE("Liberty: function syntax", "[liberty]") {
    CHECK(truth("!A", {"A"}) == 0b01);
    CHECK(truth("A'", {"A"}) == 0b01);
    CHECK(truth("A&B", {"A", "B"}) == 0b1000);
    CHECK(truth("A B", {"A", "B"}) == 0b1000);             // juxtaposition = AND
    CHECK(truth("A*B+C", {"A", "B", "C"}) == 0b11111000);  // AND binds tighter than OR
    CHECK(truth("(A+B)'", {"A", "B"}) == 0b0001);
    CHECK(truth("A^B", {"A", "B"}) == 0b0110);
    CHECK(truth("(A0&!S) | (A1&S)", {"A0", "A1", "S"}) == 0b11001010);
    CHECK(truth("!((A1&A2) | B1)", {"A1", "A2", "B1"}) == 0b00000111);
    CHECK(truth("1", {"A"}) == 0b11);
    CHECK_THROWS(libertyFunctionToExpr("A &"));
    CHECK_THROWS(libertyFunctionToExpr("A[0] & B"));
}

TEST_CASE("Liberty: glob patterns", "[liberty]") {
    CHECK(globMatch("*lpflow*", "sky_lpflow_buf_1"));
    CHECK(globMatch("a?c", "abc"));
    CHECK_FALSE(globMatch("a?c", "abbc"));
    CHECK(globMatch("*_1", "x_y_1"));
    CHECK_FALSE(globMatch("*_1", "x_y_12"));
}

TEST_CASE("Liberty: mini library is classified correctly", "[liberty]") {
    Library lib = Library::load(kMini);
    CHECK(lib.name == "mini_test_lib");
    CHECK(lib.source == kMini);
    CHECK(lib.cells.size() == 11);
    CHECK(lib.seqCells.size() == 4);
    CHECK(lib.find("mt_ha_1") == nullptr);      // multi-output
    CHECK(lib.find("mt_tie_1") == nullptr);     // no inputs
    CHECK(lib.find("mt_tri_1") == nullptr);     // tri-state
    CHECK(lib.find("mt_hidden_1") == nullptr);  // dont_use
    REQUIRE(lib.find("mt_mux2_1"));
    CHECK(lib.find("mt_mux2_1")->truthTable == 0b11001010);
    CHECK(lib.find("mt_nor2_1")->truthTable == 0b0001);
    CHECK(lib.find("mt_inv_1")->output == "Y");
    CHECK(lib.find("mt_buf_1")->output == "X");
    CHECK(lib.find("mt_inv_1")->area == 3.75);
    // delay: mean of all cell_rise/cell_fall entries (8 values): (0.14 + 0.10) / 8 = 0.03 ns
    CHECK(lib.find("mt_inv_1")->delay > 0.0299);
    CHECK(lib.find("mt_inv_1")->delay < 0.0301);
    // smallest cells come first (buffer/flip-flop selection relies on it)
    for (size_t i = 1; i < lib.cells.size(); ++i) CHECK(lib.cells[i - 1].area <= lib.cells[i].area);

    int dff = lib.seqIndex(SeqKind::Dff), dffr = lib.seqIndex(SeqKind::DffReset),
        dffs = lib.seqIndex(SeqKind::DffSet), lat = lib.seqIndex(SeqKind::Latch);
    REQUIRE(dff >= 0);
    REQUIRE(dffr >= 0);
    REQUIRE(dffs >= 0);
    REQUIRE(lat >= 0);
    CHECK(lib.seqCells[static_cast<size_t>(dff)].name == "mt_dff_1");
    CHECK(lib.seqCells[static_cast<size_t>(dff)].qPin() == "Q");
    CHECK(lib.seqCells[static_cast<size_t>(dff)].delay > 0.299);
    CHECK(lib.seqCells[static_cast<size_t>(dff)].setup > 0.149);
    CHECK(lib.seqCells[static_cast<size_t>(dff)].setup < 0.151);
    CHECK(lib.seqCells[static_cast<size_t>(dffr)].rstPin() == "RESET_B");
    CHECK(lib.seqCells[static_cast<size_t>(dffs)].rstPin() == "SET_B");
    CHECK(lib.seqCells[static_cast<size_t>(lat)].clkPin() == "GATE");

    CHECK(hasNote(lib, "multi-output"));
    CHECK(hasNote(lib, "falling edge"));
    CHECK(hasNote(lib, "scan"));
    CHECK(hasNote(lib, "tri-state"));
    CHECK(hasNote(lib, "dont_use"));
}

TEST_CASE("Liberty: --dont-use patterns drop cells", "[liberty]") {
    Library lib = Library::load(kMini, {"*lpflow*", "mt_xnor2_1"});
    CHECK(lib.cells.size() == 9);
    CHECK(lib.find("mt_lpflow_buf_1") == nullptr);
    CHECK(lib.find("mt_xnor2_1") == nullptr);
    CHECK(hasNote(lib, "--dont-use"));
}

TEST_CASE("Liberty: syntax errors carry file and line", "[liberty]") {
    try {
        parseLiberty("library (x) {\n  cell (a) {\n    area : 1;\n", "bad.lib");
        FAIL("expected an error");
    } catch (const CoreFlowError& e) {
        CHECK_THAT(std::string(e.what()), ContainsSubstring("bad.lib:"));
        CHECK_THAT(std::string(e.what()), ContainsSubstring("error"));
    }
    CHECK_THROWS(parseLiberty("cell (a) { area : 1; }", "x.lib"));                  // no library group
    CHECK_THROWS(parseLiberty("library (x) { cell (a) { area : 1; } }", "x.lib"));  // no usable cell
}

TEST_CASE("Liberty: comments, continuations and quoted names", "[liberty]") {
    const char* src =
        "/* header */ library (\"q\") { // trailing\n"
        " time_unit : \"1ps\";\n"
        " cell (\"c1\") { area : 2.0;\n"
        "  pin (\"A\") { direction : input; }\n"
        "  pin (\"Y\") { direction : output; function : \"!A\";\n"
        "   timing () { cell_rise (t) { values (\"10, 20\", \\\n \"30, 40\"); } } } }\n"
        "}\n";
    Library lib = parseLiberty(src, "t.lib");
    REQUIRE(lib.cells.size() == 1);
    CHECK(lib.cells[0].name == "c1");
    CHECK(lib.cells[0].delay > 0.0249);  // mean 25 ps = 0.025 ns
    CHECK(lib.cells[0].delay < 0.0251);
}

TEST_CASE("Liberty: combinational and sequential designs through the whole flow", "[liberty][integration]") {
    for (const char* ex : {"/examples/full_adder.v", "/examples/alu.v", "/examples/sequential/counter4.v",
                           "/examples/sequential/latch_dlatch.v"}) {
        DYNAMIC_SECTION(ex) {
            Config c;
            c.design.sources = {std::string(COREFLOW_SOURCE_DIR) + ex};
            c.technology.library = kMini;
            c.verification.sat = false;
            Logger log;
            SynthesisResult r = runSynthesis(c, log);
            CHECK(r.verification.overall == EquivStatus::ProvenEquivalent);
            CHECK(r.verification.reparse.status != EquivStatus::NotEquivalent);
            CHECK(r.verification.rtlSimulation.status != EquivStatus::NotEquivalent);
            for (const auto& cell : r.analysis.cellsByType) CHECK(cell.first.rfind("mt_", 0) == 0);
        }
    }
}
