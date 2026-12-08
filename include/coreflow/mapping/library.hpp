#pragma once
// JSON-described gate library. Area and delay values are illustrative estimates, not silicon data.
#include <string>
#include <string_view>
#include <vector>

#include "coreflow/ir/builder.hpp"
#include "coreflow/utils/json.hpp"

namespace coreflow {

/// Boolean function of a cell, parsed from an expression such as "~(A & B)" or "S ? B : A".
class CellFunction {
  public:
    static CellFunction parse(const std::string& text, const std::vector<std::string>& pins);
    /// Output for the assignment whose bit i is the value of pin i.
    [[nodiscard]] bool eval(uint64_t minterm) const;
    [[nodiscard]] NodeId emit(NetBuilder& b, const std::vector<NodeId>& pinNodes) const;

  private:
    enum class Kind : uint8_t { Pin, Const, Not, And, Or, Xor, Mux };
    struct FNode {
        Kind kind;
        int a = -1, b = -1, c = -1;
        int value = 0;
    };
    friend class FunctionParser;
    std::vector<FNode> nodes_;
    int root_ = -1;
};

struct Cell {
    std::string name;
    std::vector<std::string> inputs;
    std::string output = "Y";
    std::string function;     // as written in the library (verilog-compatible with '~')
    double area = 0;          // relative units (NAND2 = 1.0 in the built-in libraries)
    double delay = 0;         // nominal propagation delay, arbitrary units
    uint64_t truthTable = 0;  // bit m = output when pin i = bit i of m
    CellFunction func;
    [[nodiscard]] size_t numInputs() const { return inputs.size(); }
    [[nodiscard]] std::string verilogExpression() const;
};

class Library {
  public:
    std::string name;
    std::string description;
    std::string disclaimer;
    std::vector<Cell> cells;

    static Library fromJson(const Json& j);
    /// `nameOrPath`: a built-in name (generic, nand, nor) or a path to a JSON library file.
    static Library load(const std::string& nameOrPath);
    [[nodiscard]] Json toJson() const;
    [[nodiscard]] int indexOf(std::string_view cellName) const;  // -1 when absent
    [[nodiscard]] const Cell* find(std::string_view cellName) const;
    /// Verilog behavioural models of every cell, for simulating structural netlists.
    [[nodiscard]] std::string simulationModels() const;
};

/// Embedded copy of libraries/<name>.json (nullptr when unknown). Generated at build time.
const char* builtinLibraryJson(std::string_view name);

}  // namespace coreflow
