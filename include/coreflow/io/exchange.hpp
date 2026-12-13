#pragma once
// Exchange formats: BLIF and AIGER (read and write, combinational and simple sequential networks) and a
// Yosys-compatible JSON writer for mapped netlists.
//
// Supported subset (anything else is rejected with an error that names the file and line):
//  * BLIF: .model/.inputs/.outputs/.names (on-set or off-set covers)/.latch (re, fe, ah, al; initial values
//  are
//    ignored)/.end; one model per file. Not supported: .subckt, .gate/.mlatch (mapped BLIF), .exdc,
//    asynchronous latch types, multiple models.
//  * AIGER: `aag` (ASCII) and `aig` (binary), version 1.0/1.9 headers without
//  bad-state/constraint/justice/fairness
//    sections; latch initial values are ignored. AIGER has no clock: latches share one implicit rising-edge
//    clock.
//  * Writers refuse registers with an asynchronous reset/set (neither format can express them).
#include <string>
#include <vector>

#include "coreflow/ir/network.hpp"
#include "coreflow/mapping/netlist.hpp"
#include "coreflow/utils/json.hpp"

namespace coreflow {

enum class NetFormat { Verilog, Blif, Aiger };
/// By file extension: .blif -> Blif, .aag/.aig -> Aiger, anything else -> Verilog.
NetFormat netFormatOfPath(const std::string& path);

[[nodiscard]] std::string writeBlif(const Network& net);
/// `warnings` receives notes such as ignored initial values.
[[nodiscard]] Network readBlif(const std::string& text, const std::string& fileName,
                               std::vector<std::string>* warnings = nullptr);

/// `binary`: the compact `aig` encoding instead of the ASCII `aag` one.
[[nodiscard]] std::string writeAiger(const Network& net, bool binary);
[[nodiscard]] Network readAiger(const std::string& bytes, const std::string& fileName,
                                std::vector<std::string>* warnings = nullptr);

/// Reads a network from a .blif / .aag / .aig file.
[[nodiscard]] Network readNetworkFile(const std::string& path, std::vector<std::string>* warnings = nullptr);

/// Mapped netlist in the JSON dialect of Yosys' `write_json` (readable by `read_json`, netlistsvg, ...).
[[nodiscard]] Json writeYosysJson(const MappedNetlist& nl);

}  // namespace coreflow
