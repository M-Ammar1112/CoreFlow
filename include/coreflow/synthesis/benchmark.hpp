#pragma once
#include <string>
#include <vector>

#include "coreflow/synthesis/flow.hpp"

namespace coreflow {

struct BenchmarkRow {
    std::string design, strategy;
    bool ok = false;
    std::string error;
    size_t baselineCells = 0, cells = 0;
    double baselineArea = 0, area = 0, delay = 0, seconds = 0;
    unsigned depth = 0;
    EquivStatus verification = EquivStatus::NotRun;
};

/// Runs every strategy on every file. Each row is a real, verified synthesis run.
std::vector<BenchmarkRow> runBenchmark(const std::vector<std::string>& files, const Config& base,
                                       const std::vector<Strategy>& strategies, Logger& log);
std::string benchmarkTable(const std::vector<BenchmarkRow>& rows);
std::string benchmarkCsv(const std::vector<BenchmarkRow>& rows);
std::string benchmarkMarkdown(const std::vector<BenchmarkRow>& rows, const Config& base);

}  // namespace coreflow
