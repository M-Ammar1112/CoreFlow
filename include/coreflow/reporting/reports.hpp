#pragma once
// Reports (plain text, JSON, CSV, self-contained HTML). Every number comes from the actual run.
#include <string>

#include "coreflow/synthesis/flow.hpp"

namespace coreflow {

inline constexpr const char* kEstimateDisclaimer =
    "Area and delay values come from the selected cell library and are ILLUSTRATIVE ESTIMATES (nominal "
    "per-cell figures; no wire load, "
    "slew, placement or power model). They are not sign-off results.";

std::string summaryReport(const SynthesisResult& r);
std::string optimizationReport(const SynthesisResult& r);
std::string areaReport(const SynthesisResult& r);
std::string timingReport(const SynthesisResult& r);
std::string verificationReport(const SynthesisResult& r);
Json statisticsJson(const SynthesisResult& r);
std::string statisticsCsv(const SynthesisResult& r);
std::string htmlReport(const SynthesisResult& r, const std::string& inlineSvg);

}  // namespace coreflow
