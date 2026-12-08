#pragma once
// Bit-level Boolean network: a directed acyclic graph of primitive gates.
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

using NodeId = uint32_t;
inline constexpr NodeId kInvalidNode = 0xFFFFFFFFu;

enum class NodeType : uint8_t { Input, Output, Constant, Buffer, Not, And, Or, Xor, Nand, Nor, Xnor, Mux };

const char* toString(NodeType t);
std::optional<NodeType> nodeTypeFromString(std::string_view s);
/// Number of fan-ins of a node type (Mux: 3 = {select, data0, data1}).
unsigned arity(NodeType t);
bool isCommutative(NodeType t);
/// True for the logic gate types (everything except Input/Output/Constant).
bool isGate(NodeType t);

struct Node {
    NodeType type = NodeType::Constant;
    bool constValue = false;
    bool dead = false;
    uint8_t nfanin = 0;
    std::array<NodeId, 3> fanin{kInvalidNode, kInvalidNode, kInvalidNode};
    uint32_t nameIdx = 0;  // index into the network's name pool, 0 = unnamed
    SourceLoc loc;
};

/// A module port as declared in the RTL. Bit i (LSB = 0) of a vector port is named "name[i]".
struct PortInfo {
    std::string name;
    bool isInput = true;
    bool isVector = false;
    int width = 1;
    int msb = 0, lsb = 0;  // declared range
};

class Network {
  public:
    Network();

    // ---- construction (no simplification; see ir/builder.hpp for simplifying construction)
    NodeId addInput(std::string name, SourceLoc loc = {});
    NodeId addConst(bool value);
    NodeId addGate(NodeType type, std::span<const NodeId> fanin, SourceLoc loc = {});
    NodeId addGate(NodeType type, NodeId a) {
        NodeId f[] = {a};
        return addGate(type, f);
    }
    NodeId addGate(NodeType type, NodeId a, NodeId b) {
        NodeId f[] = {a, b};
        return addGate(type, f);
    }
    NodeId addGate(NodeType type, NodeId a, NodeId b, NodeId c) {
        NodeId f[] = {a, b, c};
        return addGate(type, f);
    }
    NodeId addOutput(std::string name, NodeId driver, SourceLoc loc = {});

    // ---- accessors
    [[nodiscard]] size_t size() const { return nodes_.size(); }  // including dead nodes
    [[nodiscard]] const Node& node(NodeId id) const { return nodes_[id]; }
    [[nodiscard]] NodeType type(NodeId id) const { return nodes_[id].type; }
    [[nodiscard]] std::span<const NodeId> fanin(NodeId id) const {
        return {nodes_[id].fanin.data(), nodes_[id].nfanin};
    }
    [[nodiscard]] std::string_view name(NodeId id) const;
    void setName(NodeId id, std::string name);
    [[nodiscard]] const std::vector<NodeId>& inputs() const { return inputs_; }
    [[nodiscard]] const std::vector<NodeId>& outputs() const { return outputs_; }
    [[nodiscard]] NodeId driverOf(NodeId output) const { return nodes_[output].fanin[0]; }

    [[nodiscard]] std::string moduleName() const { return moduleName_; }
    void setModuleName(std::string n) { moduleName_ = std::move(n); }
    [[nodiscard]] const std::vector<PortInfo>& ports() const { return ports_; }
    std::vector<PortInfo>& ports() { return ports_; }

    // ---- mutation
    void setFanin(NodeId node, unsigned idx, NodeId fanin);
    void setOutputDriver(NodeId output, NodeId driver) { setFanin(output, 0, driver); }
    /// Redirects every use of `from` (gate fan-ins and output drivers) to `to`.
    void replaceNode(NodeId from, NodeId to);
    /// Marks every gate/constant node that cannot reach an output as dead. Returns #nodes removed.
    size_t eliminateDead();
    /// New network without dead nodes, ids renumbered (inputs first, then topological order).
    [[nodiscard]] Network compacted() const;

    // ---- graph queries
    /// Topological order of all live nodes (fan-ins before users). Returns false when a cycle exists.
    bool topologicalOrder(std::vector<NodeId>& order) const;
    [[nodiscard]] std::vector<NodeId> topologicalOrder() const;  // throws CoreFlowError on cycles
    [[nodiscard]] bool hasCycle() const;
    /// One cycle as a node list (empty when acyclic).
    [[nodiscard]] std::vector<NodeId> findCycle() const;
    /// Live users of each node. Cached until the next mutation.
    [[nodiscard]] const std::vector<std::vector<NodeId>>& fanouts() const;
    [[nodiscard]] size_t fanoutCount(NodeId id) const { return fanouts()[id].size(); }
    /// Transitive fan-in cone of `root` (including root), topologically ordered.
    [[nodiscard]] std::vector<NodeId> faninCone(NodeId root) const;
    [[nodiscard]] std::vector<NodeId> faninCone(std::span<const NodeId> roots) const;
    /// Transitive fan-out cone of `root` (including root), topologically ordered.
    [[nodiscard]] std::vector<NodeId> fanoutCone(NodeId root) const;
    /// Primary inputs in the support of `root`, in network input order.
    [[nodiscard]] std::vector<NodeId> supportOf(NodeId root) const;

    // ---- statistics
    [[nodiscard]] size_t gateCount() const;  // live logic gates (no Input/Output/Constant/Buffer)
    [[nodiscard]] size_t liveCount() const;
    /// Logic depth (gates on the longest path; Buffers excluded) of every node.
    [[nodiscard]] std::vector<unsigned> levels() const;
    [[nodiscard]] unsigned depth() const;

    /// Evaluates the network for one input assignment (index = position in inputs()).
    [[nodiscard]] std::vector<bool> evaluate(const std::vector<bool>& inputValues) const;

  private:
    void invalidate() { fanoutValid_ = false; }
    NodeId push(Node n);
    std::vector<Node> nodes_;
    std::vector<NodeId> inputs_, outputs_;
    std::vector<std::string> names_;  // names_[0] is the empty name
    std::vector<PortInfo> ports_;
    std::string moduleName_ = "top";
    NodeId const_[2] = {kInvalidNode, kInvalidNode};
    mutable std::vector<std::vector<NodeId>> fanouts_;
    mutable bool fanoutValid_ = false;
};

/// Evaluates one gate function on boolean operands.
bool evalGate(NodeType t, bool a, bool b = false, bool c = false);
/// Bit-parallel gate evaluation (64 patterns at once).
uint64_t evalGateWord(NodeType t, uint64_t a, uint64_t b = 0, uint64_t c = 0);

}  // namespace coreflow
