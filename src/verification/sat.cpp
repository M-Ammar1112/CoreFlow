#include "coreflow/verification/sat.hpp"

#include <algorithm>

namespace coreflow {
namespace {

class Dpll {
  public:
    Dpll(int n, const std::vector<std::vector<int>>& cls)
        : n_(n), val_(static_cast<size_t>(n) + 1, 0), watches_(2 * (static_cast<size_t>(n) + 1)) {
        for (const auto& c : cls) {
            if (c.empty()) {
                unsat_ = true;
                continue;
            }
            if (c.size() == 1) {
                units_.push_back(c[0]);
                continue;
            }
            clauses_.push_back(c);
            auto idx = static_cast<uint32_t>(clauses_.size() - 1);
            watches_[lit(c[0])].push_back(idx);
            watches_[lit(c[1])].push_back(idx);
        }
    }

    SatResult run(uint64_t limit, int decideFirst) {
        SatResult r;
        if (unsat_) {
            r.status = SatResult::Status::Unsat;
            return r;
        }
        for (int u : units_)
            if (!enqueue(u)) {
                r.status = SatResult::Status::Unsat;
                return r;
            }
        if (!propagate()) {
            r.status = SatResult::Status::Unsat;
            return r;
        }
        std::vector<size_t> levelStart;  // trail index where each decision level starts
        std::vector<int> decisionLit;
        std::vector<uint8_t> flipped;
        int next = 1;
        for (;;) {
            // pick the next decision variable: inputs first, then the rest
            int v = 0;
            for (int i = 1; i <= std::min(decideFirst, n_); ++i)
                if (val_[static_cast<size_t>(i)] == 0) {
                    v = i;
                    break;
                }
            if (!v)
                for (int i = std::max(1, decideFirst + 1); i <= n_; ++i)
                    if (val_[static_cast<size_t>(i)] == 0) {
                        v = i;
                        break;
                    }
            (void)next;
            if (!v) {
                r.status = SatResult::Status::Sat;
                r.model.assign(static_cast<size_t>(n_) + 1, false);
                for (int i = 1; i <= n_; ++i)
                    r.model[static_cast<size_t>(i)] = val_[static_cast<size_t>(i)] > 0;
                r.decisions = decisions_;
                return r;
            }
            if (++decisions_ > limit) {
                r.status = SatResult::Status::Unknown;
                r.decisions = decisions_;
                return r;
            }
            levelStart.push_back(trail_.size());
            decisionLit.push_back(-v);  // try false first
            flipped.push_back(0);
            enqueue(-v);
            while (!propagate()) {
                // conflict: flip the most recent unflipped decision
                for (;;) {
                    if (levelStart.empty()) {
                        r.status = SatResult::Status::Unsat;
                        r.decisions = decisions_;
                        return r;
                    }
                    undoTo(levelStart.back());
                    int d = decisionLit.back();
                    bool wasFlipped = flipped.back();
                    if (wasFlipped) {
                        levelStart.pop_back();
                        decisionLit.pop_back();
                        flipped.pop_back();
                        continue;
                    }
                    flipped.back() = 1;
                    decisionLit.back() = -d;
                    enqueue(-d);
                    break;
                }
            }
        }
    }

  private:
    static size_t lit(int l) { return l > 0 ? static_cast<size_t>(l) * 2 : static_cast<size_t>(-l) * 2 + 1; }
    [[nodiscard]] int valueOf(int l) const {
        int v = val_[static_cast<size_t>(std::abs(l))];
        return l > 0 ? v : -v;
    }
    bool enqueue(int l) {
        int v = valueOf(l);
        if (v > 0) return true;
        if (v < 0) return false;
        val_[static_cast<size_t>(std::abs(l))] = l > 0 ? 1 : -1;
        trail_.push_back(l);
        return true;
    }
    void undoTo(size_t pos) {
        while (trail_.size() > pos) {
            val_[static_cast<size_t>(std::abs(trail_.back()))] = 0;
            trail_.pop_back();
        }
        qhead_ = std::min(qhead_, trail_.size());
    }
    bool propagate() {
        while (qhead_ < trail_.size()) {
            int l = trail_[qhead_++];
            auto& ws = watches_[lit(-l)];  // clauses watching the literal that just became false
            size_t j = 0;
            for (size_t i = 0; i < ws.size(); ++i) {
                uint32_t ci = ws[i];
                auto& c = clauses_[ci];
                if (c[0] == -l) std::swap(c[0], c[1]);
                if (valueOf(c[0]) > 0) {
                    ws[j++] = ci;
                    continue;
                }
                bool moved = false;
                for (size_t k = 2; k < c.size(); ++k)
                    if (valueOf(c[k]) >= 0) {
                        std::swap(c[1], c[k]);
                        watches_[lit(c[1])].push_back(ci);
                        moved = true;
                        break;
                    }
                if (moved) continue;
                ws[j++] = ci;
                if (valueOf(c[0]) < 0) {  // conflict: keep remaining watches
                    for (size_t k = i + 1; k < ws.size(); ++k) ws[j++] = ws[k];
                    ws.resize(j);
                    qhead_ = trail_.size();
                    return false;
                }
                enqueue(c[0]);
            }
            ws.resize(j);
        }
        return true;
    }

    int n_;
    std::vector<int8_t> val_;
    std::vector<std::vector<uint32_t>> watches_;
    std::vector<std::vector<int>> clauses_;
    std::vector<int> units_;
    std::vector<int> trail_;
    size_t qhead_ = 0;
    uint64_t decisions_ = 0;
    bool unsat_ = false;
};

}  // namespace

SatResult solveSat(int numVars, const std::vector<std::vector<int>>& clauses, uint64_t decisionLimit,
                   int firstDecisionVars) {
    return Dpll(numVars, clauses).run(decisionLimit, firstDecisionVars);
}

}  // namespace coreflow
