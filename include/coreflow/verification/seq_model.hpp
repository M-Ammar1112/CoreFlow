#pragma once
// Cycle-level model of a sequential Network (registers = pseudo ports) and sequential equivalence checks.
//
// Semantics shared with RtlEvaluator::evalSeq:
//  * flip-flops hold their state while the inputs settle; a "tick" loads every flip-flop at once from the
//    settled values, an asynchronous reset (level sensitive) overrides the data input;
//  * latches are transparent while their enable is 1 and are settled together with the combinational logic.
#include <vector>

#include "coreflow/verification/equivalence.hpp"

namespace coreflow {

class SeqNetModel {
  public:
    explicit SeqNetModel(const Network& net);

    struct Step {
        std::vector<uint64_t> realOut;    // one word (64 lanes) per real output bit, in outputs() order
        std::vector<uint64_t> nextState;  // one word per register
    };
    /// `realIn`: one word per real input bit (inputs() order without the register Q inputs);
    /// `state`: one word per register (Q before the tick).
    [[nodiscard]] Step step(const std::vector<uint64_t>& realIn, const std::vector<uint64_t>& state) const;

    [[nodiscard]] size_t realInputCount() const { return realInputs_.size(); }
    [[nodiscard]] size_t realOutputCount() const { return realOutputs_.size(); }

  private:
    const Network& net_;
    std::vector<size_t> realInputs_;   // indices into net.inputs()
    std::vector<size_t> realOutputs_;  // indices into net.outputs()
};

/// One-step comparison of the independent RTL interpreter against a sequential network over all (or random)
/// combinations of input values and register contents: real outputs and next-state of every register must
/// agree. With the registers matched by name this is an induction step, so an exhaustive pass proves the two
/// descriptions sequentially equivalent from any common initial state (clocks tick together; see the report
/// note).
EquivResult simulateSeqAgainstRtl(const RtlEvaluator& rtl, const Network& impl, const SimOptions& opts);

/// Random multi-cycle co-simulation of two RTL descriptions (e.g. the source and the re-parsed netlist), both
/// starting from the all-zero state. Never a proof: the result is SimulationPassed or NotEquivalent.
EquivResult cosimulateRtl(const RtlEvaluator& a, const RtlEvaluator& b, const SimOptions& opts,
                          unsigned cycles = 64);

}  // namespace coreflow
