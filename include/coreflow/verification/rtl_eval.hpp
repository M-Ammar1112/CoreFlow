#pragma once
// Independent word-level interpreter of the RTL AST. It shares no code with the elaborator /
// bit-level lowering, so comparing it against the synthesised netlist checks the whole flow.
#include <map>
#include <string>
#include <vector>

#include "coreflow/frontend/ast.hpp"
#include "coreflow/ir/network.hpp"

namespace coreflow {

class RtlEvaluator {
  public:
    /// Throws CoreFlowError when the design uses ports or signals wider than 64 bits.
    RtlEvaluator(const ast::Design& design, const std::string& top);

    struct Port {
        std::string name;
        int width = 1;
        bool isInput = true;
    };
    [[nodiscard]] const std::vector<Port>& inputs() const { return inputs_; }
    [[nodiscard]] const std::vector<Port>& outputs() const { return outputs_; }

    /// One value per input port (LSB = bit 0 of the declared vector); returns one value per output port.
    [[nodiscard]] std::vector<uint64_t> eval(const std::vector<uint64_t>& inputValues) const;

  private:
    struct Impl;
    const ast::Design& design_;
    const ast::Module* top_ = nullptr;
    std::vector<Port> inputs_, outputs_;
};

}  // namespace coreflow
