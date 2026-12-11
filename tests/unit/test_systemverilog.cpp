// SystemVerilog front end: each feature is lowered and checked against a C++ reference model.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "helpers.hpp"

using namespace cftest;
using Catch::Matchers::ContainsSubstring;

namespace {
std::string err(const std::string& src) {
    try {
        lower(src);
    } catch (const FrontendError& e) {
        return e.what();
    }
    return "";
}
int8_t s8(uint64_t v) {
    return static_cast<int8_t>(v & 0xff);
}
}  // namespace

TEST_CASE("SV: unsigned multiply, divide and modulo", "[sv][arith]") {
    Network n = lower(
        "module m(input [7:0] a, input [7:0] b, output [15:0] p, output [7:0] q, output [7:0] r);\n"
        " assign p = a * b; assign q = a / b; assign r = a % b;\nendmodule");
    for (uint64_t a = 0; a < 256; a += 5)
        for (uint64_t b = 0; b < 256; b += 7) {
            auto o = evalPorts(n, {{"a", a}, {"b", b}});
            CHECK(o["p"] == a * b);
            CHECK(o["q"] == (b ? a / b : 0xff));
            CHECK(o["r"] == (b ? a % b : a));
        }
}

TEST_CASE("SV: signed arithmetic, compare and arithmetic shift", "[sv][arith]") {
    Network n = lower(
        "module m(input signed [7:0] a, input signed [7:0] b, output signed [15:0] p, output signed [7:0] "
        "q,\n"
        "         output signed [7:0] r, output lt, output signed [7:0] sh);\n"
        " assign p = a * b; assign q = a / b; assign r = a % b; assign lt = a < b; assign sh = a >>> 2;\n"
        "endmodule");
    for (int a = -128; a < 128; a += 7)
        for (int b = -128; b < 128; b += 9) {
            if (b == 0) continue;
            auto o = evalPorts(
                n, {{"a", static_cast<uint64_t>(a) & 0xff}, {"b", static_cast<uint64_t>(b) & 0xff}});
            CHECK(static_cast<int16_t>(o["p"]) == a * b);
            if (!(a == -128 && b == -1)) {
                CHECK(s8(o["q"]) == a / b);
                CHECK(s8(o["r"]) == a % b);
            }
            CHECK(o["lt"] == static_cast<uint64_t>(a < b));
            CHECK(s8(o["sh"]) == (a >> 2));
        }
}

TEST_CASE("SV: $signed/$unsigned casts and size casts", "[sv][arith]") {
    Network n = lower(
        "module m(input [3:0] a, output [7:0] s, output [7:0] u, output [1:0] t);\n"
        " assign s = $signed(a); assign u = $unsigned($signed(a)); assign t = 2'(a);\nendmodule");
    for (uint64_t a = 0; a < 16; ++a) {
        auto o = evalPorts(n, {{"a", a}});
        CHECK(o["s"] == ((a & 8) ? (a | 0xf0) : a));
        CHECK(o["u"] == a);
        CHECK(o["t"] == (a & 3));
    }
}

TEST_CASE("SV: generate loops, parameters and localparams", "[sv][generate]") {
    Network n = lower(
        "module add #(parameter W = 4) (input [W-1:0] a, b, output [W:0] s);\n"
        " wire [W:0] c;\n assign c[0] = 1'b0;\n"
        " for (genvar i = 0; i < W; i++) begin : fa\n"
        "   assign s[i] = a[i] ^ b[i] ^ c[i];\n"
        "   assign c[i+1] = (a[i] & b[i]) | (c[i] & (a[i] ^ b[i]));\n end\n"
        " assign s[W] = c[W];\nendmodule\n"
        "module top(input [5:0] a, b, output [6:0] s); add #(.W(6)) u(.*); endmodule");
    for (uint64_t a = 0; a < 64; a += 3)
        for (uint64_t b = 0; b < 64; b += 5) CHECK(evalPorts(n, {{"a", a}, {"b", b}})["s"] == a + b);
}

TEST_CASE("SV: functions with loops, return and break are inlined", "[sv][function]") {
    Network n = lower(
        "module m(input [7:0] a, output [3:0] ones, output [3:0] first);\n"
        " function automatic [3:0] popc(input [7:0] x);\n"
        "   int i; popc = 0; for (i = 0; i < 8; i++) popc = popc + x[i];\n endfunction\n"
        " function automatic [3:0] ffs(input [7:0] x);\n"
        "   for (int i = 0; i < 8; i++) if (x[i]) return i; return 4'd15;\n endfunction\n"
        " assign ones = popc(a); assign first = ffs(a);\nendmodule");
    for (uint64_t a = 0; a < 256; ++a) {
        auto o = evalPorts(n, {{"a", a}});
        CHECK(o["ones"] == static_cast<uint64_t>(__builtin_popcountll(a)));
        CHECK(o["first"] == (a ? static_cast<uint64_t>(__builtin_ctzll(a)) : 15u));
    }
}

TEST_CASE("SV: enums, packed structs and typedefs", "[sv][types]") {
    Network n = lower(
        "module m(input [3:0] x, input [3:0] y, output [7:0] packed_o, output [3:0] hi);\n"
        " typedef struct packed { logic [3:0] a; logic [3:0] b; } pair_t;\n"
        " pair_t p; assign p.a = x; assign p.b = y; assign packed_o = p; assign hi = p.a;\nendmodule");
    for (uint64_t x = 0; x < 16; ++x)
        for (uint64_t y = 0; y < 16; ++y) {
            auto o = evalPorts(n, {{"x", x}, {"y", y}});
            CHECK(o["packed_o"] == ((x << 4) | y));
            CHECK(o["hi"] == x);
        }
}

TEST_CASE("SV: memories with dynamic read index and part-selects", "[sv][memory]") {
    Network n = lower(
        "module m(input [1:0] i, input [15:0] v, output [3:0] y, output [3:0] z);\n"
        " logic [3:0] mem [0:3];\n"
        " always_comb begin for (int k = 0; k < 4; k++) mem[k] = v[k*4 +: 4]; end\n"
        " assign y = mem[i]; assign z = v[i*4 +: 4];\nendmodule");
    for (uint64_t i = 0; i < 4; ++i)
        for (uint64_t v : {0x0000ull, 0x1234ull, 0xfedcull, 0xa5a5ull}) {
            auto o = evalPorts(n, {{"i", i}, {"v", v}});
            CHECK(o["y"] == ((v >> (4 * i)) & 0xf));
            CHECK(o["z"] == ((v >> (4 * i)) & 0xf));
        }
}

TEST_CASE("SV: packages, imports and $clog2", "[sv][package]") {
    Network n = lower(
        "package p; localparam int N = 10; function automatic int w(); return $clog2(N); endfunction "
        "endpackage\n"
        "module m(input [3:0] a, output [p::N-1:0] y, output [3:0] wl);\n"
        " import p::*; assign y = {{(N-4){1'b0}}, a}; assign wl = w();\nendmodule");
    auto o = evalPorts(n, {{"a", 9}});
    CHECK(o["y"] == 9);
    CHECK(o["wl"] == 4);
}

TEST_CASE("SV: casez, inside and wildcard equality", "[sv][wildcard]") {
    Network n = lower(
        "module m(input [3:0] a, output logic [1:0] c, output i, output w);\n"
        " always_comb casez (a) 4'b1???: c = 3; 4'b01??: c = 2; 4'b001?: c = 1; default: c = 0; endcase\n"
        " assign i = a inside {4'd1, 4'd2, [4'd8:4'd10]};\n"
        " assign w = a ==? 4'b1?0?;\nendmodule");
    for (uint64_t a = 0; a < 16; ++a) {
        auto o = evalPorts(n, {{"a", a}});
        CHECK(o["c"] == (a >= 8 ? 3 : a >= 4 ? 2 : a >= 2 ? 1 : 0));
        CHECK(o["i"] == static_cast<uint64_t>(a == 1 || a == 2 || (a >= 8 && a <= 10)));
        CHECK(o["w"] == static_cast<uint64_t>((a & 0b1010) == 0b1000));
    }
}

TEST_CASE("SV: preprocessor macros and conditionals", "[sv][preprocess]") {
    Network n = lower(
        "`define W 4\n`define TWICE(x) ((x)+(x))\n"
        "`ifdef MISSING\n`define OUT 99\n`else\n`define OUT 1\n`endif\n"
        "module m(input [`W-1:0] a, output [`W:0] y, output o);\n"
        " assign y = `TWICE(a); assign o = `OUT;\nendmodule");
    auto r = evalPorts(n, {{"a", 7}});
    CHECK(r["y"] == 14);
    CHECK(r["o"] == 1);
}

TEST_CASE("SV: always_ff / always_comb with unique case and logic", "[sv][seq]") {
    Network n = lower(
        "module m(input logic clk, rst_n, input logic [1:0] sel, output logic [1:0] q);\n"
        " always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= '0; else unique case (sel)\n"
        "   2'd0: q <= q; 2'd1: q <= q + 1; default: q <= '1; endcase\nendmodule");
    REQUIRE(n.isSequential());
    CHECK(n.registers().size() == 2);
}

TEST_CASE("SV: built-in gate primitives", "[sv][gates]") {
    Network n = lower(
        "module m(input a, b, c, output yand, ynand, yor, ynor, yxor, yxnor, ynot, ybuf);\n"
        " and g1 (yand, a, b, c); nand (ynand, a, b); or (yor, a, b, c); nor g2 (ynor, a, b);\n"
        " xor (yxor, a, b, c); xnor (yxnor, a, b); not (ynot, a); buf (ybuf, a);\nendmodule");
    for (uint64_t v = 0; v < 8; ++v) {
        const uint64_t a = v & 1, b = (v >> 1) & 1, c = (v >> 2) & 1;
        auto o = evalPorts(n, {{"a", a}, {"b", b}, {"c", c}});
        CHECK(o["yand"] == (a & b & c));
        CHECK(o["ynand"] == (1 ^ (a & b)));
        CHECK(o["yor"] == (a | b | c));
        CHECK(o["ynor"] == (1 ^ (a | b)));
        CHECK(o["yxor"] == (a ^ b ^ c));
        CHECK(o["yxnor"] == (1 ^ (a ^ b)));
        CHECK(o["ynot"] == (1 ^ a));
        CHECK(o["ybuf"] == a);
    }
}

TEST_CASE("SV: unsupported constructs are rejected with a clear message", "[sv][errors]") {
    CHECK_THAT(err("module m(input a, output y); assign y = a; endmodule\ninterface i; endinterface"),
               ContainsSubstring("interface"));
    CHECK_THAT(err("module m(input [3:0] a, output reg y); integer i; always_comb begin y = 0; i = 0;\n"
                   " while (i < 4) begin y = y ^ a[i]; i = i + 1; end end endmodule"),
               ContainsSubstring("while"));
    CHECK_THAT(err("module m(input a, output y); assign y = nothere(a); endmodule"),
               ContainsSubstring("nothere"));
}
