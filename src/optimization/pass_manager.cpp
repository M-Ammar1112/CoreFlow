#include "coreflow/optimization/pass_manager.hpp"

#include <cmath>

#include "coreflow/utils/diagnostics.hpp"

namespace coreflow {

const char* toString(Objective o) {
    switch (o) {
        case Objective::Area:
            return "area";
        case Objective::Delay:
            return "delay";
        case Objective::Balanced:
            return "balanced";
    }
    return "?";
}

Objective objectiveFromString(const std::string& s) {
    if (s == "area") return Objective::Area;
    if (s == "delay") return Objective::Delay;
    if (s == "balanced") return Objective::Balanced;
    throw CoreFlowError("unknown objective '" + s + "' (expected area, delay or balanced)");
}

bool isBetter(const Cost& a, const Cost& b, Objective obj) {
    constexpr double eps = 1e-9;
    auto cmp = [&](double x, double y) { return x < y - eps ? -1 : (x > y + eps ? 1 : 0); };
    int c = 0;
    switch (obj) {
        case Objective::Area:
            if ((c = cmp(a.area, b.area)) != 0) return c < 0;
            if ((c = cmp(static_cast<double>(a.gates), static_cast<double>(b.gates))) != 0) return c < 0;
            return a.depth < b.depth;
        case Objective::Delay:
            if ((c = cmp(a.delay, b.delay)) != 0) return c < 0;
            if ((c = cmp(a.area, b.area)) != 0) return c < 0;
            return a.gates < b.gates;
        case Objective::Balanced:
            if ((c = cmp(a.area * a.delay, b.area * b.delay)) != 0) return c < 0;
            if ((c = cmp(static_cast<double>(a.gates), static_cast<double>(b.gates))) != 0) return c < 0;
            return a.depth < b.depth;
    }
    return false;
}

Json toJson(const Cost& c) {
    Json j = Json::object();
    j["area"] = c.area;
    j["delay"] = c.delay;
    j["cells"] = c.gates;
    j["depth"] = c.depth;
    return j;
}

PassManagerResult PassManager::run(Network& net, const CostFn& cost, Objective obj, int maxIterations) const {
    PassManagerResult res;
    Cost current = cost(net);
    for (int it = 1; it <= maxIterations; ++it) {
        bool improved = false;
        for (const PassSpec& p : passes_) {
            Network cand = p.run(net);
            PassRecord rec;
            rec.pass = p.name;
            rec.iteration = it;
            rec.before = current;
            rec.nodesBefore = net.gateCount();
            Cost cc = cost(cand);
            rec.after = cc;
            rec.nodesAfter = cand.gateCount();
            if (isBetter(cc, current, obj)) {
                rec.accepted = true;
                net = std::move(cand);
                current = cc;
                improved = true;
            }
            res.records.push_back(rec);
        }
        res.iterations = it;
        if (!improved) {
            res.converged = true;
            break;
        }
    }
    return res;
}

}  // namespace coreflow
