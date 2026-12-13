// Source-level options (-D, -I, --ignore-initial, --x-as-zero) and real-world RTL idioms.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "coreflow/ir/network.hpp"
#include "helpers.hpp"

using namespace cftest;
using Catch::Matchers::ContainsSubstring;

namespace {
std::string errWith(const std::string& src, const frontend::ParseOptions& o = {}) {
    try {
        lowerWith(src, o);
    } catch (const FrontendError& e) {
        return e.what();
    }
    return "";
}
}  // namespace

TEST_CASE("Options: -D defines a macro, SYNTHESIS is predefined", "[options][preprocess]") {
    frontend::ParseOptions o;
    o.defines = {"WIDTH=3", "FAST"};
    Network n = lowerWith(
        "module m(input [`WIDTH:0] a, output y, output z);\n"
        "`ifdef FAST\n assign y = &a;\n`else\n assign y = |a;\n`endif\n"
        "`ifndef SYNTHESIS\n assign z = 1'b0;\n`else\n assign z = ^a;\n`endif\nendmodule",
        o);
    auto r = evalPorts(n, {{"a", 0xf}});
    CHECK(r["y"] == 1);
    CHECK(r["z"] == 0);
    r = evalPorts(n, {{"a", 0x7}});
    CHECK(r["y"] == 0);
    CHECK(r["z"] == 1);
}

TEST_CASE("Options: initial blocks are rejected unless --ignore-initial", "[options]") {
    const std::string src =
        "module m(input clk, input d, output reg q);\n initial q = 1'b0;\n always @(posedge clk) q <= "
        "d;\nendmodule";
    CHECK_THAT(errWith(src), ContainsSubstring("ignore-initial"));
    frontend::ParseOptions o;
    o.ignoreInitial = true;
    Network n = lowerWith(src, o);
    CHECK(n.registers().size() == 1);
}

TEST_CASE("Options: x/z bits are rejected unless --x-as-zero, then resolve to 0", "[options]") {
    const std::string src = "module m(input a, output [3:0] y); assign y = a ? 4'bx1x1 : 4'd5; endmodule";
    CHECK_THAT(errWith(src), ContainsSubstring("X/Z"));
    frontend::ParseOptions o;
    o.xAsZero = true;
    Network n = lowerWith(src, o);
    CHECK(evalPorts(n, {{"a", 0}})["y"] == 5);
    CHECK(evalPorts(n, {{"a", 1}})["y"] == 0b0101);
}

TEST_CASE("Frontend: string literals are 8-bit-per-character vectors", "[frontend]") {
    Network n =
        lower("module m(output [15:0] y, output [7:0] z); assign y = \"AB\"; assign z = \"\"; endmodule");
    auto r = evalPorts(n, {});
    CHECK(r["y"] == 0x4142);
    CHECK(r["z"] == 0);
    // longer strings are hashed (equality only) and accepted with a warning
    CHECK(errWith("module m(output [63:0] y); assign y = \"abcdefghi\"; endmodule").empty());
}

TEST_CASE("Frontend: escaped identifiers survive a netlist round trip", "[frontend][netlist]") {
    Network n = lower(
        "module m(\\a[0] , \\a[1] , \\y[0] );\n input \\a[0] , \\a[1] ; output \\y[0] ;\n"
        " assign \\y[0] = \\a[0] ^ \\a[1] ;\nendmodule");
    auto r = evalPorts(n, {{"a[0]", 1}, {"a[1]", 0}});
    CHECK(r["y[0]"] == 1);
}

TEST_CASE("Elaboration: registers that cannot influence an output are removed", "[seq][elab]") {
    Diagnostics d;
    ast::Design des;
    frontend::parseSource(
        "module m(input clk, input [3:0] a, output reg [3:0] q);\n"
        " reg [3:0] unused, loop_a, loop_b;\n"
        " always @(posedge clk) begin q <= a; unused <= a + 1; loop_a <= loop_b; loop_b <= loop_a ^ a; end\n"
        "endmodule",
        "t.v", d, des);
    frontend::ElabResult r = frontend::elaborate(des, "m", d);
    CHECK(r.removedRegisters == 12);
    CHECK(r.network.registers().size() == 4);
    CHECK(r.network.inputs().size() == 1 + 4 + 4);  // clk, a, q state
    CHECK(r.network.outputs().size() == 4 + 4);     // q, q$d
}

TEST_CASE("Elaboration: constant switches do not count dead branches as reads", "[elab]") {
    // `unused` is never driven; with FEATURE = 0 it is only mentioned in dead branches
    Network n = lower(
        "module m #(parameter FEATURE = 0) (input a, output y, output z);\n"
        " wire unused;\n"
        " assign y = (FEATURE && unused) ? 1'b1 : a;\n"
        " assign z = FEATURE ? unused : a;\nendmodule");
    CHECK(evalPorts(n, {{"a", 1}})["y"] == 1);
    CHECK(evalPorts(n, {{"a", 0}})["z"] == 0);
}

TEST_CASE("Frontend: unpacked structs use the packed layout", "[frontend][struct]") {
    Network n = lowerWith(
        "module m(input [3:0] a, input [3:0] b, output [3:0] y);\n"
        " typedef struct { logic [3:0] x; logic [3:0] z; } pair_t;\n"
        " pair_t p;\n assign p.x = a; assign p.z = b;\n assign y = p.x ^ p.z;\nendmodule",
        {});
    auto r = evalPorts(n, {{"a", 0x9}, {"b", 0x5}});
    CHECK(r["y"] == 0xc);
}

TEST_CASE("Frontend: unpacked unions are still rejected", "[frontend][struct]") {
    CHECK_THAT(errWith("module m(input a, output y); typedef union { logic p; logic q; } u_t; u_t v; "
                       "assign v.p = a; assign y = v.q; endmodule"),
               ContainsSubstring("unpacked union"));
}

TEST_CASE("Frontend: elaboration system tasks in generate blocks", "[frontend][elab]") {
    const std::string bad =
        "module m #(parameter W = 0)(input a, output y);\n"
        " if (W < 1) begin : chk\n  $error(\"W must be positive\");\n end\n assign y = a;\nendmodule";
    CHECK_THAT(errWith(bad), ContainsSubstring("W must be positive"));
    const std::string ok =
        "module m #(parameter W = 2)(input a, output y);\n"
        " if (W < 1) begin : chk\n  $error(\"W must be positive\");\n end\n assign y = a;\nendmodule";
    CHECK(errWith(ok).empty());
}

TEST_CASE("Frontend: zero replication yields no bits", "[frontend]") {
    Network n = lowerWith(
        "module m #(parameter W = 4, parameter N = 4)(input [N-1:0] a, output [W-1:0] y);\n"
        " assign y = {{W-N{1'b0}}, a};\nendmodule",
        {});
    auto r = evalPorts(n, {{"a", 0xa}});
    CHECK(r["y"] == 0xa);
}

TEST_CASE("Frontend: long string parameters compare by value", "[frontend][string]") {
    const std::string src =
        "module m #(parameter S = \"FIBONACCI_STYLE\")(input a, output y);\n"
        " assign y = (S == \"FIBONACCI_STYLE\") ? a : ~a;\nendmodule";
    Network n = lowerWith(src, {});
    CHECK(evalPorts(n, {{"a", 1}})["y"] == 1);
}

TEST_CASE("Frontend: declaration initialisers follow --ignore-initial", "[options]") {
    const std::string src =
        "module m(input clk, input d, output q);\n reg r = 1'b0;\n always @(posedge clk) r <= d;\n assign q "
        "= r;\n"
        "endmodule";
    CHECK_THAT(errWith(src), ContainsSubstring("ignore-initial"));
    frontend::ParseOptions o;
    o.ignoreInitial = true;
    CHECK(lowerWith(src, o).registers().size() == 1);
}

TEST_CASE("Frontend: function-local arrays", "[frontend][function]") {
    Network n = lowerWith(
        "module m(input [1:0] a, output [3:0] y);\n"
        " function [3:0] f(input [1:0] i);\n"
        "  reg [3:0] t [0:3]; integer k;\n"
        "  begin for (k = 0; k < 4; k = k + 1) t[k] = k * 3; f = t[i]; end\n"
        " endfunction\n assign y = f(a);\nendmodule",
        {});
    for (uint64_t v = 0; v < 4; ++v) CHECK(evalPorts(n, {{"a", v}})["y"] == v * 3);
}

TEST_CASE("Frontend: undriven reads that cannot reach an output are only warnings", "[frontend]") {
    const std::string unused =
        "module m(input a, output y);\n wire dead; wire dead2 = dead & a;\n assign y = a;\nendmodule";
    CHECK(errWith(unused).empty());
    const std::string used = "module m(input a, output y);\n wire w;\n assign y = a & w;\nendmodule";
    CHECK_THAT(errWith(used), ContainsSubstring("never driven"));
}
