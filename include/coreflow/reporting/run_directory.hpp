#pragma once
#include <string>
#include <vector>

#include "coreflow/synthesis/flow.hpp"

namespace coreflow {

struct WrittenFile {
    std::string path;  // relative to the run directory
    size_t bytes = 0;
};

struct RunOutputs {
    std::string directory;
    std::vector<WrittenFile> files;
    bool svgGenerated = false;
    bool svgSkippedLarge = false;       // netlist too large for a Graphviz layout in reasonable time
    std::vector<std::string> warnings;  // e.g. an exchange format that cannot express the design
};

/// Netlists with more cells than this are not rendered to SVG (the DOT file is still written).
constexpr size_t kMaxSvgCells = 400;

/// True when COREFLOW_ENABLE_GRAPHVIZ was on at build time and a `dot` executable runs.
bool graphvizAvailable();
bool renderSvg(const std::string& dotFile, const std::string& svgFile);

/// Writes the complete run directory (see docs/OUTPUT.md). Algorithm-specific files are only written
/// when the corresponding algorithm actually ran.
RunOutputs writeRunDirectory(const SynthesisResult& r, const Logger& log,
                             const std::string& resolvedConfigYaml);

/// Reads a netlist JSON (as written by coreflow) and writes DOT (+SVG when possible) next to `outPrefix`.
std::string netlistJsonToDot(const std::string& jsonPath);

}  // namespace coreflow
