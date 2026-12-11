// Sequential support: register inference, reset recognition, latches, polarity, diagnostics.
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
}  // namespace

TEST_CASE("Sequential: a clocked register becomes a state element", "[seq][elab]") {
    Network n = lower(
        "module m(input clk, input [3:0] d, output reg [3:0] q);\n"
        " always @(posedge clk) q <= d;\nendmodule");
    REQUIRE(n.isSequential());
    REQUIRE(n.registers().size() == 4);
    for (const Register& r : n.registers()) {
        CHECK(r.kind == RegKind::Dff);
        CHECK_FALSE(r.rst.valid());
        CHECK_FALSE(r.negEdge);
        CHECK(r.qIn >= 0);
        CHECK(r.dOut >= 0);
    }
}

TEST_CASE("Sequential: asynchronous reset and set are recognised", "[seq][elab]") {
    Network lo = lower(
        "module m(input clk, input rst_n, input d, output reg q);\n"
        " always @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;\nendmodule");
    REQUIRE(lo.registers().size() == 1);
    CHECK(lo.registers()[0].rst.valid());
    CHECK_FALSE(lo.registers()[0].rstValue);
    Network hi = lower(
        "module m(input clk, input rst, input d, output reg q);\n"
        " always @(posedge clk or posedge rst) if (rst) q <= 1'b1; else q <= d;\nendmodule");
    REQUIRE(hi.registers().size() == 1);
    CHECK(hi.registers()[0].rst.valid());
    CHECK(hi.registers()[0].rstValue);
}

TEST_CASE("Sequential: negative-edge clocks fold into the clock net", "[seq][elab]") {
    Network n =
        lower("module m(input clk, input d, output reg q);\n always @(negedge clk) q <= d;\nendmodule");
    REQUIRE(n.registers().size() == 1);
    CHECK(n.registers()[0].negEdge);
}

TEST_CASE("Sequential: a level-sensitive incomplete assignment infers a latch", "[seq][elab]") {
    Network n = lower("module m(input en, input d, output reg q);\n always @* if (en) q = d;\nendmodule");
    REQUIRE(n.registers().size() == 1);
    CHECK(n.registers()[0].kind == RegKind::Latch);
}

TEST_CASE("Sequential: a register holds its value when a branch does not assign it", "[seq][elab]") {
    // The enable folds into the D logic: D = en ? d : Q.
    Network n = lower(
        "module m(input clk, input en, input d, output reg q);\n"
        " always @(posedge clk) if (en) q <= d;\nendmodule");
    REQUIRE(n.registers().size() == 1);
    CHECK(n.isSequential());
}

TEST_CASE("Sequential: combinational designs are unaffected", "[seq][elab]") {
    Network n = lower("module m(input a, input b, output y); assign y = a & b; endmodule");
    CHECK_FALSE(n.isSequential());
    CHECK(n.registers().empty());
}

TEST_CASE("Sequential: hierarchical registers keep their path", "[seq][elab]") {
    Network n = lower(
        "module r(input clk, input d, output reg q); always @(posedge clk) q <= d; endmodule\n"
        "module top(input clk, input d, output q); r u0(.clk(clk), .d(d), .q(q)); endmodule");
    REQUIRE(n.registers().size() == 1);
    CHECK_THAT(n.registers()[0].name, ContainsSubstring("u0"));
}

TEST_CASE("Sequential: diagnostics", "[seq][errors]") {
    CHECK_THAT(
        err("module m(input clk, input d, output reg q); always @(posedge clk) begin q = d; q <= ~d; end "
            "endmodule"),
        ContainsSubstring("non-blocking"));
    CHECK_THAT(err("module m(input a, output reg y); always @(*) y <= a; endmodule"),
               ContainsSubstring("non-blocking"));
    CHECK_THAT(err("module m(input clk, input en, input d, output reg q); wire g = clk & en; "
                   "always @(posedge g) q <= d; endmodule"),
               ContainsSubstring("clock"));
    CHECK_THAT(err("module m(input en, input d, output reg q); always_comb if (en) q = d; endmodule"),
               ContainsSubstring("latch"));
    CHECK_THAT(err("module m(input clk, input r, input a, input d, output reg q); "
                   "always @(posedge clk or posedge r) if (r) q <= a; else q <= d; endmodule"),
               ContainsSubstring("constant"));
}
