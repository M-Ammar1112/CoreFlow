#pragma once
// Mapped (gate-level) netlist: instances of library cells connected by nets.
#include <memory>
#include <string>
#include <vector>

#include "coreflow/mapping/library.hpp"
#include "coreflow/optimization/pass_manager.hpp"  // Cost

namespace coreflow {

using NetId = uint32_t;

struct MappedNet {
    enum class Kind : uint8_t { Input, Const0, Const1, Cell, State };  // State: output Q of a register
    std::string name;
    Kind kind = Kind::Cell;
    int driver = -1;  // Kind::Cell: index of the driving cell; Kind::State: index of the register
};

struct MappedCell {
    uint32_t cellIdx = 0;
    std::string name;  // instance name
    std::vector<NetId> inputs;
    NetId output = 0;
};

struct MappedOutput {
    std::string name;
    NetId net = 0;
    bool pseudo = false;  // register D / derived clock / reset / enable: not a port of the module
};

class MappedNetlist {
  public:
    std::string moduleName = "top";
    std::shared_ptr<const Library> library;
    std::vector<PortInfo> ports;
    std::vector<MappedNet> nets;
    std::vector<MappedCell> cells;  // topologically ordered (drivers before users)
    std::vector<NetId> inputs;      // primary input nets (bit level, same order as Network::inputs())
    std::vector<MappedOutput> outputs;
    // State elements. registers[i] uses the library cell seqCells[regCell[i]]; its Q net is a Kind::State net
    // that is also listed in `inputs` (as in Network, where Q is a pseudo input). SigRef indices point into
    // `inputs` / `outputs`.
    std::vector<Register> registers;
    std::vector<uint32_t> regCell;
    std::vector<std::string> regInst;  // instance names (assigned by assignNames)

    NetId addInput(std::string name);
    NetId constNet(bool v);
    /// Adds the Q net of register `regIdx` (also appended to `inputs`).
    NetId addState(std::string name, int regIdx);
    /// Net referenced by a register clock/reset reference.
    [[nodiscard]] NetId netOf(const SigRef& r) const {
        return r.viaOutput ? outputs[static_cast<size_t>(r.idx)].net : inputs[static_cast<size_t>(r.idx)];
    }
    /// Instantiates `cellIdx`; returns the new output net.
    NetId addCell(uint32_t cellIdx, std::vector<NetId> in);

    [[nodiscard]] const Cell& cellOf(const MappedCell& c) const { return library->cells[c.cellIdx]; }
    /// Gives nets and instances unique, Verilog-legal names; output-driving nets take the output bit name.
    void assignNames();
    /// Bit-level Boolean network equivalent to this netlist, built from the cell functions only.
    [[nodiscard]] Network toNetwork() const;
    [[nodiscard]] Json toJson() const;
    static MappedNetlist fromJson(const Json& j, std::shared_ptr<const Library> lib);

  private:
    NetId consts_[2] = {~0u, ~0u};
};

/// Area / critical-path delay / cell count / depth of a netlist, from the library's nominal values.
Cost computeCost(const MappedNetlist& nl);

}  // namespace coreflow
