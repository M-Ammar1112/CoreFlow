#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "helpers.hpp"

using namespace cftest;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("Elaboration: vector ordering, concatenation and part-selects", "[elab][widths]") {
    Network n = lower(
        "module m(input [3:0] a, output [3:0] y, output [1:0] hi, output [3:0] rev);\n"
        "assign y = {a[1:0], a[3:2]};\n assign hi = a[3:2];\n assign rev = {a[0], a[1], a[2], a[3]};\n "
        "endmodule");
    auto r = evalPorts(n, {{"a", 0b1101}});
    CHECK(r["y"] == 0b0111);  // {a[1:0]=01, a[3:2]=11}
    CHECK(r["hi"] == 0b11);
    CHECK(r["rev"] == 0b1011);
}

TEST_CASE("Elaboration: descending and ascending ranges", "[elab][widths]") {
    Network n = lower(
        "module m(input [7:4] a, input [0:3] b, output [3:0] y, output z);\n"
        "assign y = a ^ b;  assign z = a[7] & b[0];\n endmodule");
    // a[7:4] -> offset 3..0; b[0:3] has msb index 0 at the *most significant* position
    auto r = evalPorts(n, {{"a", 0b1000}, {"b", 0b1000}});
    CHECK(r["y"] == 0);
    CHECK(r["z"] == 1);  // a[7] is bit 3 of a; b[0] is bit 3 of b
}

TEST_CASE("Elaboration: expression sizing - context width, extension, truncation", "[elab][widths]") {
    // the carry out of a 4-bit add is kept when the destination is 5 bits wide (context-determined width)
    Network n = lower(
        "module m(input [3:0] a, input [3:0] b, output [4:0] s5, output [3:0] s4, output c);\n"
        "wire [4:0] t = a + b;\n assign s5 = t;\n assign s4 = a + b;\n assign c = t[4];\n endmodule");
    auto r = evalPorts(n, {{"a", 15}, {"b", 15}});
    CHECK(r["s5"] == 30);
    CHECK(r["s4"] == 14);  // truncated
    CHECK(r["c"] == 1);
}

TEST_CASE("Elaboration: comparison operands use max width", "[elab][widths]") {
    Network n = lower(
        "module m(input [3:0] a, input [1:0] b, output lt, output eq);\n assign lt = a < b;\n assign eq = (a "
        "== b);\n endmodule");
    CHECK(evalPorts(n, {{"a", 2}, {"b", 3}})["lt"] == 1);
    CHECK(evalPorts(n, {{"a", 4}, {"b", 0}})["lt"] == 0);
    CHECK(evalPorts(n, {{"a", 3}, {"b", 3}})["eq"] == 1);
    CHECK(evalPorts(n, {{"a", 7}, {"b", 3}})["eq"] == 0);
}

TEST_CASE("Elaboration: subtraction, negation, shifts, reductions, ternary", "[elab][ops]") {
    Network n = lower(
        "module m(input [3:0] a, input [3:0] b, input [1:0] sh, input s, output [3:0] d, output [3:0] neg,\n"
        "output [3:0] l, output [3:0] r, output ra, output ro, output rx, output [3:0] t);\n"
        "assign d = a - b;\n assign neg = -a;\n assign l = a << sh;\n assign r = a >> 1;\n"
        "assign ra = &a;\n assign ro = |a;\n assign rx = ^a;\n assign t = s ? a : b;\n endmodule");
    auto r = evalPorts(n, {{"a", 0b0110}, {"b", 0b1001}, {"sh", 2}, {"s", 1}});
    CHECK(r["d"] == ((6 - 9) & 15));
    CHECK(r["neg"] == ((-6) & 15));
    CHECK(r["l"] == ((6 << 2) & 15));
    CHECK(r["r"] == 3);
    CHECK(r["ra"] == 0);
    CHECK(r["ro"] == 1);
    CHECK(r["rx"] == 0);
    CHECK(r["t"] == 6);
    CHECK(evalPorts(n, {{"a", 15}, {"b", 1}, {"sh", 0}, {"s", 0}})["ra"] == 1);
    CHECK(evalPorts(n, {{"a", 7}, {"b", 1}, {"sh", 0}, {"s", 0}})["rx"] == 1);
}

TEST_CASE("Elaboration: constants in all bases, replication", "[elab][consts]") {
    Network n = lower(
        "module m(input a, output [7:0] y, output [7:0] z, output [5:0] w);\n"
        "assign y = 8'hA5;\n assign z = {4{a, 1'b0}};\n assign w = 6'o17 + 6'd3;\n endmodule");
    auto r = evalPorts(n, {{"a", 1}});
    CHECK(r["y"] == 0xA5);
    CHECK(r["z"] == 0b10101010);
    CHECK(r["w"] == 18);
}

TEST_CASE("Elaboration: parameters and module hierarchy", "[elab][hierarchy]") {
    Network n = lower(
        "module inc #(parameter W = 4) (input [W-1:0] x, output [W-1:0] y); assign y = x + 1; endmodule\n"
        "module top(input [3:0] a, output [3:0] y, output [2:0] z);\n"
        "wire [3:0] t;\n inc u0(.x(a), .y(t));\n inc #(.W(4)) u1(.x(t), .y(y));\n inc #(3) u2(.x(a[2:0]), "
        ".y(z));\n endmodule",
        "top");
    auto r = evalPorts(n, {{"a", 14}});
    CHECK(r["y"] == 0);  // 14 + 2 wraps to 0 in 4 bits
    CHECK(r["z"] == ((6 + 1) & 7));
}

TEST_CASE("Elaboration: always @* with if/else-if/case and defaults", "[elab][always]") {
    Network n = lower(
        "module m(input [1:0] sel, input [3:0] d, output reg y, output reg [1:0] z);\n"
        "always @(*) begin\n y = 1'b0; z = 2'd0;\n case (sel)\n 2'd0: y = d[0];\n 2'd1: y = d[1];\n 2'd2: "
        "begin y = d[2]; z = 2'd2; end\n default: z = 2'd3;\n endcase\n end\n endmodule");
    CHECK(evalPorts(n, {{"sel", 1}, {"d", 0b0010}})["y"] == 1);
    CHECK(evalPorts(n, {{"sel", 0}, {"d", 0b0010}})["y"] == 0);
    CHECK(evalPorts(n, {{"sel", 2}, {"d", 0b0100}})["z"] == 2);
    CHECK(evalPorts(n, {{"sel", 3}, {"d", 0b1111}})["z"] == 3);
    CHECK(evalPorts(n, {{"sel", 3}, {"d", 0b1111}})["y"] == 0);
}

TEST_CASE("Elaboration: a case covering every value needs no default", "[elab][always]") {
    REQUIRE_NOTHROW(
        lower("module m(input [1:0] s, output reg y); always @* case (s) 0: y=0; 1: y=1; 2: y=1; 3: y=0; "
              "endcase endmodule"));
}

TEST_CASE("Elaboration: blocking assignments see earlier writes in the same block", "[elab][always]") {
    Network n = lower(
        "module m(input a, input b, output reg y, output reg t);\n always @* begin t = a & b; y = t | a; t = "
        "~t; end\n endmodule");
    auto r = evalPorts(n, {{"a", 1}, {"b", 0}});
    CHECK(r["y"] == 1);
    CHECK(r["t"] == 1);  // ~(1&0)
}

TEST_CASE("Semantic errors: each is detected and located", "[elab][errors]") {
    auto err = [](const std::string& src) -> std::string {
        try {
            lower(src);
        } catch (const FrontendError& e) {
            return e.what();
        }
        return "";
    };
    CHECK_THAT(err("module m(input a, output y); assign y = a & q; endmodule"),
               ContainsSubstring("undeclared signal 'q'"));
    CHECK_THAT(err("module m(input a, output y, output z); assign y = a; endmodule"),
               ContainsSubstring("'z' is never driven"));
    CHECK_THAT(err("module m(input a, output y); assign y = a; assign y = ~a; endmodule"),
               ContainsSubstring("multiple drivers"));
    CHECK_THAT(err("module m(input a, output y); wire w1, w2; assign w1 = a & w2; assign w2 = ~w1; assign y "
                   "= w2; endmodule"),
               ContainsSubstring("combinational loop"));
    CHECK_THAT(err("module m(input e, input d, output reg q); always_comb if (e) q = d; endmodule"),
               ContainsSubstring("latch"));
    CHECK_THAT(err("module m(input a, output reg y); always @(*) y <= a; endmodule"),
               ContainsSubstring("non-blocking"));
    CHECK_THAT(err("module m(input [3:0] a, output [3:0] y); assign y = a ** a; endmodule"),
               ContainsSubstring("constant exponent"));
    CHECK_THAT(err("module m(output [3:0] y); genvar g; for (g = 0; g < 2; g = g + 1) begin : b "
                   "assign y[g] = 1; end endmodule"),
               ContainsSubstring("never driven"));
    CHECK_THAT(err("module m(input [3:0] a, output y); assign y = a[9]; endmodule"),
               ContainsSubstring("out of range"));
    CHECK_THAT(err("module m(input a, output y); foo u(.a(a), .y(y)); endmodule"),
               ContainsSubstring("'foo' is not defined"));
    CHECK_THAT(err("module m(input a, output y); assign a = 1'b0; assign y = a; endmodule"),
               ContainsSubstring("input port"));
}

TEST_CASE("Semantic: bit-level loop detection does not reject false loops", "[elab][loops]") {
    // c[1] depends on c[0] and c[2] on c[1]; the vector as a whole is never a loop.
    REQUIRE_NOTHROW(
        lower("module m(input a, output [2:0] c); assign c[0] = a; assign c[1] = ~c[0]; assign c[2] = ~c[1]; "
              "endmodule"));
    REQUIRE_NOTHROW(
        lower("module m(input a, output [2:0] y); wire [2:0] c; assign c = {~c[1], ~c[0], a}; assign y = c; "
              "endmodule"));
}

TEST_CASE("Warnings: incomplete sensitivity lists are reported, not ignored", "[elab][warnings]") {
    Diagnostics d;
    ast::Design des;
    frontend::parseSource("module m(input a, input b, output reg y); always @(a) y = a & b; endmodule", "w.v",
                          d, des);
    frontend::elaborate(des, "m", d);
    bool found = false;
    for (const auto& x : d.all()) found |= x.message.find("sensitivity list") != std::string::npos;
    CHECK(found);
}
