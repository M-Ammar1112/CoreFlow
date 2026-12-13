// BLIF / AIGER readers and writers and the Yosys-compatible JSON writer.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>

#include "coreflow/io/exchange.hpp"
#include "coreflow/synthesis/flow.hpp"
#include "helpers.hpp"

using namespace cftest;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {
std::string errOf(const std::function<void()>& f) {
    try {
        f();
    } catch (const CoreFlowError& e) {
        return e.what();
    }
    return "";
}
bool sameBehaviour(const Network& a, const Network& b) {
    SimOptions so;
    so.mode = "auto";
    so.exhaustiveLimit = 20;
    const auto r = simulateEquivalence(a, b, so);
    return r.status == EquivStatus::ProvenEquivalent || r.status == EquivStatus::SimulationPassed;
}
std::vector<std::string> examplePaths() {
    std::vector<std::string> v;
    for (const char* dir : {"/examples", "/examples/sequential"})
        for (auto& e : fs::directory_iterator(std::string(COREFLOW_SOURCE_DIR) + dir))
            if (e.path().extension() == ".v") v.push_back(e.path().string());
    std::sort(v.begin(), v.end());
    return v;
}
Network elaborateFile(const std::string& path) {
    Diagnostics d;
    ast::Design des;
    frontend::parseFile(path, d, des);
    return frontend::elaborate(des, frontend::findTopModule(des, d), d).network;
}
bool hasAsyncReset(const Network& n) {
    for (const Register& r : n.registers())
        if (r.rst.valid()) return true;
    return false;
}
}  // namespace

TEST_CASE("Exchange: format detection by extension", "[exchange]") {
    CHECK(netFormatOfPath("a.blif") == NetFormat::Blif);
    CHECK(netFormatOfPath("a.BLIF") == NetFormat::Blif);
    CHECK(netFormatOfPath("a.aag") == NetFormat::Aiger);
    CHECK(netFormatOfPath("a.aig") == NetFormat::Aiger);
    CHECK(netFormatOfPath("a.v") == NetFormat::Verilog);
    CHECK(netFormatOfPath("noext") == NetFormat::Verilog);
}

TEST_CASE("Exchange: every example survives BLIF and AIGER round trips", "[exchange]") {
    for (const std::string& path : examplePaths()) {
        Network n = elaborateFile(path);
        if (hasAsyncReset(n)) {  // not expressible: must be refused, not silently altered
            CHECK_THAT(errOf([&] { (void)writeBlif(n); }), ContainsSubstring("asynchronous reset"));
            CHECK_THAT(errOf([&] { (void)writeAiger(n, false); }), ContainsSubstring("asynchronous reset"));
            continue;
        }
        DYNAMIC_SECTION(fs::path(path).filename().string()) {
            Network viaBlif = readBlif(writeBlif(n), "x.blif");
            CHECK(sameBehaviour(n, viaBlif));
            CHECK(viaBlif.registers().size() == n.registers().size());
            bool aigerOk = true;
            for (const Register& r : n.registers()) aigerOk = aigerOk && r.kind == RegKind::Dff && !r.negEdge;
            if (!aigerOk) {  // level latches / falling-edge flops are refused rather than altered
                CHECK_THAT(errOf([&] { (void)writeAiger(n, false); }),
                           ContainsSubstring("AIGER cannot express"));
                continue;
            }
            Network viaAag = readAiger(writeAiger(n, false), "x.aag");
            Network viaAig = readAiger(writeAiger(n, true), "x.aig");
            if (!n.isSequential()) {  // AIGER has no clock input: sequential networks gain an implicit one
                CHECK(sameBehaviour(n, viaAag));
                CHECK(sameBehaviour(n, viaAig));
            } else {
                CHECK(viaAag.registers().size() == n.registers().size());
                CHECK(viaAig.registers().size() == n.registers().size());
            }
        }
    }
    CHECK(examplePaths().size() >= 20);
}

TEST_CASE("Exchange: BLIF covers, forward references, constants and bit vectors", "[exchange][blif]") {
    const std::string src =
        ".model m\n.inputs a[0] a[1] b\n.outputs y z k0 k1\n"
        ".names t b y\n10 1\n"        // uses t before its definition
        ".names a[0] a[1] t\n11 0\n"  // off-set cover: t = NAND(a0, a1)
        ".names z\n1\n"               // constant 1
        ".names k0\n"                 // empty cover: constant 0
        ".names a[0] k1\n- 1\n"       // don't care only: constant 1
        ".end\n";
    Network n = readBlif(src, "t.blif");
    REQUIRE(n.ports().size() == 6);
    CHECK(n.ports()[0].name == "a");
    CHECK(n.ports()[0].isVector);
    CHECK(n.ports()[0].width == 2);
    for (uint64_t a = 0; a < 4; ++a)
        for (uint64_t b = 0; b < 2; ++b) {
            auto r = evalPorts(n, {{"a", a}, {"b", b}});
            const bool t = !((a & 1) && (a >> 1));
            CHECK(r["y"] == static_cast<uint64_t>(t && !b));
            CHECK(r["z"] == 1);
            CHECK(r["k0"] == 0);
            CHECK(r["k1"] == 1);
        }
}

TEST_CASE("Exchange: BLIF line continuations, comments and unusual signal names", "[exchange][blif]") {
    const std::string src =
        "# comment\n.model weird # trailing\n.inputs a \\\n b x[3]\n.outputs y\n"
        ".names a b x[3] y\n111 1\n.end\n";
    Network n = readBlif(src, "t.blif");
    // x[3] alone is not a contiguous vector: it becomes a scalar port x_3
    bool found = false;
    for (const PortInfo& p : n.ports()) found = found || p.name == "x_3";
    CHECK(found);
    CHECK(evalPorts(n, {{"a", 1}, {"b", 1}, {"x_3", 1}})["y"] == 1);
    CHECK(evalPorts(n, {{"a", 1}, {"b", 0}, {"x_3", 1}})["y"] == 0);
}

TEST_CASE("Exchange: BLIF latches (re, fe, ah, al, implicit clock)", "[exchange][blif]") {
    const std::string src =
        ".model m\n.inputs clk d en\n.outputs q1 q2 q3 q4 q5\n"
        ".latch d q1 re clk 0\n.latch d q2 fe clk 1\n.latch d q3 ah en 2\n.latch d q4 al en 2\n.latch d q5 "
        "0\n.end\n";
    std::vector<std::string> warn;
    Network n = readBlif(src, "t.blif", &warn);
    REQUIRE(n.registers().size() == 5);
    CHECK(n.registers()[0].kind == RegKind::Dff);
    CHECK_FALSE(n.registers()[0].negEdge);
    CHECK(n.registers()[1].negEdge);
    CHECK(n.registers()[2].kind == RegKind::Latch);
    CHECK(n.registers()[3].kind == RegKind::Latch);
    CHECK_FALSE(warn.empty());  // initial value 0/1 are ignored, and said so
    // round trip keeps the structure
    Network again = readBlif(writeBlif(n), "again.blif");
    REQUIRE(again.registers().size() == 5);
    CHECK(again.registers()[1].negEdge);
    CHECK(again.registers()[3].kind == RegKind::Latch);
}

TEST_CASE("Exchange: BLIF errors are located", "[exchange][blif]") {
    auto err = [](const std::string& s) { return errOf([&] { (void)readBlif(s, "bad.blif"); }); };
    CHECK_THAT(err(".model m\n.inputs a\n.outputs y\n.names a q y\n11 1\n.end\n"),
               ContainsSubstring("never defined"));
    CHECK_THAT(err(".model m\n.inputs a\n.outputs y\n.names y a y\n11 1\n.end\n"), ContainsSubstring("loop"));
    CHECK_THAT(err(".model m\n.inputs a\n.outputs y\n.names p y\n1 1\n.names y p\n1 1\n.end\n"),
               ContainsSubstring("loop"));
    CHECK_THAT(err(".model m\n.inputs a\n.outputs y\n.subckt foo a=a y=y\n.end\n"),
               ContainsSubstring("bad.blif:4:"));
    CHECK_THAT(err(".model m\n.inputs a b\n.outputs y\n.names a b y\n11 1\n00 0\n.end\n"),
               ContainsSubstring("mixes"));
    CHECK_THAT(err(".model m\n.inputs a b\n.outputs y\n.names a b y\n1 1\n.end\n"),
               ContainsSubstring("malformed cover"));
    CHECK_THAT(err(".model m\n.inputs a\n.outputs y\n.latch a y as clk 0\n.end\n"),
               ContainsSubstring("latch type"));
    CHECK_THAT(err(".model m\n.inputs a\n.outputs y\n.names a y\n1 1\n.names a y\n0 1\n.end\n"),
               ContainsSubstring("twice"));
    CHECK_THAT(err("1 1\n"), ContainsSubstring("outside"));
}

TEST_CASE("Exchange: AIGER half adder from the format description", "[exchange][aiger]") {
    const std::string src =
        "aag 7 2 0 2 3\n2\n4\n6\n12\n6 13 15\n12 2 4\n14 3 5\ni0 x\ni1 y\no0 s\no1 c\nc\ncomment\n";
    Network n = readAiger(src, "ha.aag");
    for (uint64_t x = 0; x < 2; ++x)
        for (uint64_t y = 0; y < 2; ++y) {
            auto r = evalPorts(n, {{"x", x}, {"y", y}});
            CHECK(r["s"] == (x ^ y));
            CHECK(r["c"] == (x & y));
        }
}

TEST_CASE("Exchange: AIGER latches, binary encoding and errors", "[exchange][aiger]") {
    // toggle flip-flop with enable: l = l xor en  (aag 3 1 1 1 1: input 2, latch 4 next 7? built from AND
    // gates)
    Network n = lower(
        "module t(input clk, input en, output q);\n reg r; always @(posedge clk) r <= r ^ en; assign q = "
        "r;\nendmodule");
    for (bool binary : {false, true}) {
        std::string bytes = writeAiger(n, binary);
        CHECK(bytes.rfind(binary ? "aig " : "aag ", 0) == 0);
        Network back = readAiger(bytes, "t.aig");
        REQUIRE(back.registers().size() == 1);
        CHECK(back.registers()[0].name == "r");
    }
    auto err = [](const std::string& s) { return errOf([&] { (void)readAiger(s, "bad.aag"); }); };
    CHECK_THAT(err("hello\n"), ContainsSubstring("not an AIGER"));
    CHECK_THAT(err("aag 1 1 0 1 0 1\n2\n2\n"), ContainsSubstring("not supported"));
    CHECK_THAT(err("aag 1 1 0 1 0\n2\n"), ContainsSubstring("unexpected end"));
    CHECK_THAT(err("aag 2 1 0 1 1\n2\n4\n4 4 2\n"), ContainsSubstring("loop"));
    CHECK_THAT(err("aig 2 1 0 1 1\n4\n\x01"), ContainsSubstring("AND section"));
}

TEST_CASE("Exchange: Yosys JSON structure", "[exchange][yosys]") {
    Config c;
    c.design.sources = {std::string(COREFLOW_SOURCE_DIR) + "/examples/full_adder.v"};
    c.verification.enabled = false;
    Logger log;
    SynthesisResult r = runSynthesis(c, log);
    Json j = writeYosysJson(r.netlist);
    REQUIRE(j.find("modules"));
    const Json* mod = j.at("modules").find("full_adder");
    REQUIRE(mod);
    CHECK(mod->find("ports") != nullptr);
    CHECK(mod->at("ports").members().size() == r.netlist.ports.size());
    CHECK(mod->at("cells").members().size() == r.netlist.cells.size());
    // every connection bit is an integer id or a constant string
    for (const auto& [name, cell] : mod->at("cells").members())
        for (const auto& [pin, bits] : cell.at("connections").members())
            for (const Json& b : bits.items()) CHECK((b.isString() || b.asInt() >= 2));
}

TEST_CASE("Exchange: synthesis from BLIF and AIGER files", "[exchange][integration]") {
    for (const char* rel : {"/examples/exchange/adder2.blif", "/examples/exchange/half_adder.aag",
                            "/examples/exchange/toggle.blif"}) {
        DYNAMIC_SECTION(rel) {
            Config c;
            c.design.sources = {std::string(COREFLOW_SOURCE_DIR) + rel};
            Logger log;
            SynthesisResult r = runSynthesis(c, log);
            CHECK(r.fromNetworkFile);
            CHECK(r.verification.overall == EquivStatus::ProvenEquivalent);
            CHECK(r.verification.rtlSimulation.detail.find("not against RTL") != std::string::npos);
            // the optimised network can be written out again and means the same thing
            CHECK(sameBehaviour(r.optimized, readBlif(writeBlif(r.optimized), "again.blif")));
        }
    }
    Config bad;
    bad.design.sources = {std::string(COREFLOW_SOURCE_DIR) + "/examples/full_adder.v",
                          std::string(COREFLOW_SOURCE_DIR) + "/examples/exchange/adder2.blif"};
    Logger log;
    CHECK_THROWS(runSynthesis(bad, log));
}

TEST_CASE("Exchange: emit option in configuration", "[exchange][config]") {
    Config c = Config::fromYamlText(
        "design:\n  sources:\n    - a.v\noutput:\n  emit:\n    - blif\n    - aag\n    - yosys\n");
    CHECK(c.output.emit == std::vector<std::string>{"blif", "aag", "yosys"});
    CHECK_THROWS(Config::fromYamlText("design:\n  sources:\n    - a.v\noutput:\n  emit:\n    - vhdl\n"));
    Config d = Config::fromYamlText("design:\n  sources:\n    - a.v\n");
    CHECK(d.output.emit == std::vector<std::string>{"blif", "yosys"});
}
