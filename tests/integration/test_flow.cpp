// End-to-end: every example through every strategy, with verification that must PROVE equivalence.
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <set>

#include "coreflow/reporting/netlist_writer.hpp"
#include "coreflow/synthesis/flow.hpp"

using namespace coreflow;
namespace fs = std::filesystem;

namespace {
std::vector<std::string> exampleFiles() {
    std::vector<std::string> v;
    for (auto& e : fs::directory_iterator(std::string(COREFLOW_SOURCE_DIR) + "/examples"))
        if (e.path().extension() == ".v") v.push_back(e.path().string());
    std::sort(v.begin(), v.end());
    return v;
}
Config makeConfig(const std::string& file, Strategy s, const std::string& lib, Objective o) {
    Config c;
    c.design.sources = {file};
    c.synthesis.strategy = s;
    c.synthesis.objective = o;
    c.technology.library = lib;
    c.verification.sat = false;
    return c;
}
}  // namespace

TEST_CASE("Flow: every example x strategy is proven equivalent", "[integration][flow]") {
    auto files = exampleFiles();
    REQUIRE(files.size() >= 15);
    for (const auto& f : files) {
        for (Strategy s : {Strategy::Basic, Strategy::Bdd, Strategy::Aig, Strategy::Qm, Strategy::Hybrid}) {
            DYNAMIC_SECTION(fs::path(f).filename().string() << " / " << toString(s)) {
                Logger log;
                SynthesisResult r = runSynthesis(makeConfig(f, s, "generic", Objective::Area), log);
                CHECK(r.verification.overall == EquivStatus::ProvenEquivalent);
                CHECK(r.verification.rtlSimulation.status != EquivStatus::NotEquivalent);
                CHECK(r.verification.reparse.status != EquivStatus::NotEquivalent);
                // cost gating: the optimised result is never costlier than the unoptimised mapping
                CHECK(r.analysis.totalArea <= r.baselineAnalysis.totalArea + 1e-9);
            }
        }
    }
}

TEST_CASE("Flow: NAND-only and NOR-only libraries", "[integration][flow]") {
    for (const char* lib : {"nand", "nor"}) {
        for (const char* ex : {"full_adder", "mux4", "comparator", "alu"}) {
            DYNAMIC_SECTION(lib << " / " << ex) {
                Logger log;
                SynthesisResult r =
                    runSynthesis(makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/examples/" + ex + ".v",
                                            Strategy::Hybrid, lib, Objective::Area),
                                 log);
                CHECK(r.verification.overall == EquivStatus::ProvenEquivalent);
                for (const auto& c : r.analysis.cellsByType)
                    CHECK((c.first == "BUF" || c.first.rfind("N", 0) == 0));
            }
        }
    }
}

TEST_CASE("Flow: redundant logic is actually reduced", "[integration][flow]") {
    Logger log;
    SynthesisResult r =
        runSynthesis(makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/examples/redundant_logic.v",
                                Strategy::Hybrid, "generic", Objective::Area),
                     log);
    CHECK(r.analysis.totalArea < r.baselineAnalysis.totalArea);
    CHECK(r.analysis.cellCount < r.baselineAnalysis.cellCount);
}

TEST_CASE("Flow: all objectives produce verified results", "[integration][flow]") {
    for (Objective o : {Objective::Area, Objective::Delay, Objective::Balanced}) {
        Logger log;
        SynthesisResult r = runSynthesis(
            makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/examples/alu.v", Strategy::Hybrid, "generic", o),
            log);
        CHECK(r.verification.overall == EquivStatus::ProvenEquivalent);
    }
}

TEST_CASE("Flow: a wide design is not claimed as proven by random simulation alone", "[integration][flow]") {
    Logger log;
    Config c = makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/examples/ripple_adder8.v", Strategy::Basic,
                          "generic", Objective::Area);
    c.verification.formal = false;
    c.verification.exhaustiveLimit = 8;  // force random
    SynthesisResult r = runSynthesis(c, log);
    CHECK(r.verification.overall == EquivStatus::SimulationPassed);
}

TEST_CASE("Flow: invalid RTL throws FrontendError", "[integration][flow]") {
    Logger log;
    Config c = makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/tests/regression/invalid/latch.v",
                          Strategy::Basic, "generic", Objective::Area);
    c.synthesis.allowLatches = false;
    CHECK_THROWS_AS(runSynthesis(c, log), FrontendError);
}

TEST_CASE("Flow: the generated Verilog netlist is deterministic", "[integration][flow]") {
    Config c = makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/examples/alu.v", Strategy::Hybrid, "generic",
                          Objective::Area);
    Logger l1, l2;
    CHECK(runSynthesis(c, l1).netlistVerilog == runSynthesis(c, l2).netlistVerilog);
}

TEST_CASE("Flow: sequential examples map to flip-flops and latches", "[integration][flow][seq]") {
    std::vector<std::string> files;
    for (auto& e : fs::directory_iterator(std::string(COREFLOW_SOURCE_DIR) + "/examples/sequential"))
        if (e.path().extension() == ".v") files.push_back(e.path().string());
    std::sort(files.begin(), files.end());
    REQUIRE(files.size() >= 9);
    const std::pair<const char*, Strategy> cfgs[] = {{"generic", Strategy::Hybrid},
                                                     {"nand", Strategy::Basic},
                                                     {"nor", Strategy::Aig},
                                                     {"generic", Strategy::Bdd}};
    for (const auto& f : files) {
        for (const auto& [lib, s] : cfgs) {
            DYNAMIC_SECTION(fs::path(f).filename().string() << " / " << lib << " / " << toString(s)) {
                Logger log;
                SynthesisResult r = runSynthesis(makeConfig(f, s, lib, Objective::Area), log);
                CHECK(r.verification.overall != EquivStatus::NotEquivalent);
                CHECK(r.analysis.registerCount > 0);
                CHECK(r.netlist.registers.size() == r.lowered.registers().size());
                CHECK_FALSE(r.netlistVerilog.empty());
            }
        }
    }
}

TEST_CASE("Flow: SystemVerilog examples synthesize and are never non-equivalent", "[integration][flow][sv]") {
    std::vector<std::string> files;
    for (auto& e : fs::directory_iterator(std::string(COREFLOW_SOURCE_DIR) + "/examples/systemverilog"))
        if (e.path().extension() == ".sv") files.push_back(e.path().string());
    std::sort(files.begin(), files.end());
    REQUIRE(files.size() >= 15);
    // the multiplier/divider designs have hundreds of gates; they are covered by the Icarus cross-checks and
    // would make this test too slow under sanitizers
    const std::set<std::string> heavy = {"mul8.sv",  "smul8.sv",    "divmod8.sv",
                                         "sdiv8.sv", "mac_pipe.sv", "regfile.sv"};
    for (const auto& f : files) {
        const std::string base = fs::path(f).filename().string();
        if (heavy.count(base)) continue;
        DYNAMIC_SECTION(base) {
            Logger log;
            SynthesisResult r = runSynthesis(makeConfig(f, Strategy::Basic, "generic", Objective::Area), log);
            CHECK(r.verification.overall != EquivStatus::NotEquivalent);
            CHECK(r.verification.overall != EquivStatus::NotRun);
            CHECK_FALSE(r.netlistVerilog.empty());
        }
    }
}

TEST_CASE("Flow: counter4 is proven equivalent by induction", "[integration][flow][seq]") {
    Logger log;
    SynthesisResult r =
        runSynthesis(makeConfig(std::string(COREFLOW_SOURCE_DIR) + "/examples/sequential/counter4.v",
                                Strategy::Hybrid, "generic", Objective::Area),
                     log);
    CHECK(r.verification.overall == EquivStatus::ProvenEquivalent);
    CHECK(r.analysis.registerCount == 4);
}
