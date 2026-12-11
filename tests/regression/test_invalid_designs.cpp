// Every file under tests/regression/invalid must be rejected with a located, specific message.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fstream>
#include <sstream>

#include "helpers.hpp"

using namespace cftest;
using Catch::Matchers::ContainsSubstring;

namespace {
std::string slurp(const std::string& path) {
    std::ifstream f(path);
    REQUIRE(f.good());
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
struct Case {
    const char* file;
    const char* expect;
};
}  // namespace

TEST_CASE("Invalid designs are rejected with the right diagnosis", "[regression][invalid]") {
    const Case cases[] = {
        {"assign_input.v", "input"},
        {"bad_select.v", "out of range"},
        {"comb_loop.v", "combinational loop"},
        {"initial_block.v", "initial"},
        {"always_comb_latch.v", "latch"},
        {"async_reset_nonconst.v", "constant"},
        {"derived_clock.v", "clock"},
        {"mixed_assign.v", "non-blocking"},
        {"multiple_drivers.v", "multiple drivers"},
        {"nonblocking.v", "non-blocking"},
        {"while_loop.v", "while"},
        {"interface_decl.sv", "interface"},
        {"real_decl.sv", "real"},
        {"syntax_error.v", "expected"},
        {"undeclared.v", "undeclared"},
        {"undriven_internal.v", "never driven"},
        {"undriven_output.v", "never driven"},
        {"unknown_module.v", "not defined"},
        {"wire_in_always.v", "reg"},
        {"xz_value.v", "X/Z"},
    };
    for (const Case& c : cases) {
        DYNAMIC_SECTION(c.file) {
            std::string src = slurp(std::string(COREFLOW_SOURCE_DIR) + "/tests/regression/invalid/" + c.file);
            try {
                lower(src);
                FAIL("design was accepted");
            } catch (const FrontendError& e) {
                std::string msg = e.what();
                CHECK_THAT(msg, ContainsSubstring(c.expect));
                CHECK_THAT(msg, ContainsSubstring("test.v:"));  // file:line:col present
                CHECK_THAT(msg, ContainsSubstring("error"));
            }
        }
    }
}
