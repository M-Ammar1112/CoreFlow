#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "coreflow/frontend/lexer.hpp"
#include "coreflow/frontend/parser.hpp"

using namespace coreflow;
using Catch::Matchers::ContainsSubstring;

static ast::Design parse(const std::string& src) {
    Diagnostics d;
    ast::Design des;
    frontend::parseSource(src, "t.v", d, des);
    return des;
}

TEST_CASE("Lexer: sized, based and decimal literals", "[frontend][lexer]") {
    Diagnostics d;
    auto toks = frontend::lex("4'b1010 8'hFF 'd5 12 3'o7 16'hdead_beef", 0, d);
    REQUIRE(toks[0].kind == frontend::TokKind::Number);
    REQUIRE(toks[0].value == 10);
    REQUIRE(toks[0].width == 4);
    REQUIRE(toks[1].value == 255);
    REQUIRE(toks[2].value == 5);
    REQUIRE(toks[2].width == 0);
    REQUIRE(toks[3].value == 12);
    REQUIRE(toks[4].value == 7);
    REQUIRE(toks[5].width == 16);
    REQUIRE(toks[5].value == 0xbeef);  // truncated to 16 bits
    REQUIRE(d.warningCount() == 1);
}

TEST_CASE("Lexer: comments, locations and X/Z flags", "[frontend][lexer]") {
    Diagnostics d;
    auto toks = frontend::lex("// c\n/* b\nc */ a\n  4'b10x1", 0, d);
    REQUIRE(toks[0].text == "a");
    REQUIRE(toks[0].loc.line == 3);
    REQUIRE(toks[1].hasXz);
    REQUIRE(toks[1].loc.line == 4);
    REQUIRE(toks[1].loc.col == 3);
}

TEST_CASE("Lexer: unterminated comment is an error", "[frontend][lexer]") {
    Diagnostics d;
    REQUIRE_THROWS_AS(frontend::lex("/* never closed", 0, d), FrontendError);
    REQUIRE(d.hasErrors());
}

TEST_CASE("Parser: operator precedence follows Verilog", "[frontend][parser]") {
    auto des =
        parse("module m(input a, input b, input c, output y); assign y = a | b & c ^ a == b + c; endmodule");
    // precedence (tight to loose): + , == , & , ^ , |
    REQUIRE(ast::exprToString(*des.modules[0].assigns[0].rhs) == "(a | ((b & c) ^ (a == (b + c))))");
}

TEST_CASE("Parser: ternary is right-associative, unary binds tightest", "[frontend][parser]") {
    auto des =
        parse("module m(input a, input b, input c, output y); assign y = a ? b : c ? ~a : -b; endmodule");
    REQUIRE(ast::exprToString(*des.modules[0].assigns[0].rhs) == "(a ? b : (c ? (~a) : (-b)))");
}

TEST_CASE("Parser: concat, replication, selects, reductions", "[frontend][parser]") {
    auto des = parse("module m(input [7:0] a, output y); assign y = &{a[7:4], {2{a[0]}}, ~|a}; endmodule");
    REQUIRE(ast::exprToString(*des.modules[0].assigns[0].rhs) == "(&{a[7:4], {2{a[0]}}, (~|a)})");
}

TEST_CASE("Parser: ANSI and non-ANSI headers, always/case/if", "[frontend][parser]") {
    auto des = parse(
        "module a(x, y); input [1:0] x; output reg y; always @* case (x) 2'd0: y = 1; default: y = 0; "
        "endcase endmodule\n"
        "module b(input p, output reg q); always @(p) if (p) q = 1; else q = 0; endmodule");
    REQUIRE(des.modules.size() == 2);
    REQUIRE(des.modules[0].portOrder == std::vector<std::string>{"x", "y"});
    REQUIRE(des.modules[1].always.size() == 1);
}

TEST_CASE("Parser: unsupported constructs are rejected explicitly", "[frontend][parser]") {
    REQUIRE_THROWS_WITH(parse("module m(input a, output y); initial y = a; endmodule"),
                        ContainsSubstring("unsupported construct"));
    REQUIRE_THROWS_WITH(parse("module m(input a, output y); assign y = a[1+:2]; endmodule"),
                        ContainsSubstring("indexed part-selects"));
    REQUIRE_THROWS_WITH(parse("module m(input a, output y); assign y = $signed(a); endmodule"),
                        ContainsSubstring("system function"));
    REQUIRE_THROWS_WITH(parse("module m(input a, output y); assign y = 1'bz; endmodule"),
                        ContainsSubstring("X/Z"));
    REQUIRE_THROWS_WITH(parse("module m(input a, output y); generate endgenerate endmodule"),
                        ContainsSubstring("generate"));
}

TEST_CASE("Parser: syntax errors carry file:line:col", "[frontend][parser]") {
    Diagnostics d;
    ast::Design des;
    try {
        frontend::parseSource("module m(input a, output y);\n  assign y = a +;\nendmodule", "bad.v", d, des);
        FAIL("expected a syntax error");
    } catch (const FrontendError& e) {
        REQUIRE_THAT(e.what(), ContainsSubstring("bad.v:2:"));
        REQUIRE_THAT(e.what(), ContainsSubstring("expected an expression"));
    }
}
