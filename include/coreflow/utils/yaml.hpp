#pragma once
// A deliberately small YAML subset: nested block mappings, block sequences ("- item"),
// scalars (null/bool/int/float/quoted/plain strings), '#' comments. No anchors, tags, flow
// collections or multi-line scalars. Anything outside the subset is a diagnosed error.
#include <string>
#include <string_view>

#include "coreflow/utils/json.hpp"

namespace coreflow {

Json parseYaml(std::string_view text);  // throws CoreFlowError("line N: ...")
std::string toYaml(const Json& value);

}  // namespace coreflow
