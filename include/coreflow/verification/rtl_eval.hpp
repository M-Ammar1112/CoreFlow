#pragma once
// Independent word-level interpreter of the RTL AST. It shares no code with the elaborator /
// bit-level lowering, so comparing it against the synthesised netlist checks the whole flow.
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "coreflow/frontend/ast.hpp"
#include "coreflow/ir/network.hpp"

namespace coreflow {

namespace frontend {
class Specializer;
}

class RtlEvaluator {
  public:
    /// Throws CoreFlowError when the design uses ports or signals wider than 64 bits.
    RtlEvaluator(const ast::Design& design, const std::string& top);
    ~RtlEvaluator();

    struct Port {
        std::string name;
        int width = 1;
        bool isInput = true;
    };
    [[nodiscard]] const std::vector<Port>& inputs() const { return inputs_; }
    [[nodiscard]] const std::vector<Port>& outputs() const { return outputs_; }

    /// One value per input port (LSB = bit 0 of the declared vector); returns one value per output port.
    [[nodiscard]] std::vector<uint64_t> eval(const std::vector<uint64_t>& inputValues) const;

    /// One step of a sequential design from an explicit state (hierarchical signal name -> word; missing =
    /// 0). `outputs` are the settled combinational outputs (transparent latches included, flip-flops show
    /// their current state); `next` holds, for every `reg` variable, the value after one clock tick of all
    /// edge-triggered blocks (non-blocking semantics, asynchronous resets are level-sensitive).
    struct SeqResult {
        std::vector<uint64_t> outputs;
        std::map<std::string, uint64_t> next;
    };
    [[nodiscard]] SeqResult evalSeq(const std::vector<uint64_t>& inputValues,
                                    const std::map<std::string, uint64_t>& state) const;

  private:
    struct Impl;
    const ast::Design& design_;
    const ast::Module* top_ = nullptr;
    std::shared_ptr<Diagnostics> diag_;
    mutable std::shared_ptr<frontend::Specializer> spec_;
    std::vector<Port> inputs_, outputs_;
};

}  // namespace coreflow
