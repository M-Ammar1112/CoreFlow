#include "coreflow/verification/seq_model.hpp"

#include <algorithm>
#include <random>

#include "coreflow/utils/logger.hpp"
#include "coreflow/verification/simulator.hpp"

namespace coreflow {

SeqNetModel::SeqNetModel(const Network& net) : net_(net) {
    const auto pi = net.pseudoInputMask(), po = net.pseudoOutputMask();
    for (size_t i = 0; i < pi.size(); ++i)
        if (!pi[i]) realInputs_.push_back(i);
    for (size_t i = 0; i < po.size(); ++i)
        if (!po[i]) realOutputs_.push_back(i);
}

SeqNetModel::Step SeqNetModel::step(const std::vector<uint64_t>& realIn,
                                    const std::vector<uint64_t>& state) const {
    const auto& regs = net_.registers();
    std::vector<uint64_t> in(net_.inputs().size(), 0);
    for (size_t k = 0; k < realInputs_.size(); ++k) in[realInputs_[k]] = realIn[k];
    std::vector<uint64_t> q = state;
    std::vector<uint64_t> out;
    bool hasLatch = false;
    for (const Register& r : regs) hasLatch |= r.kind == RegKind::Latch;
    for (size_t iter = 0, limit = regs.size() + 2; iter < limit; ++iter) {
        for (size_t r = 0; r < regs.size(); ++r) in[static_cast<size_t>(regs[r].qIn)] = q[r];
        out = simulate(net_, in);
        if (!hasLatch) break;
        bool changed = false;
        for (size_t r = 0; r < regs.size(); ++r) {
            if (regs[r].kind != RegKind::Latch) continue;
            const uint64_t en = out[static_cast<size_t>(regs[r].clk.idx)],
                           d = out[static_cast<size_t>(regs[r].dOut)];
            const uint64_t nq =
                (en & d) | (~en & state[r]);  // transparent while enabled, else the held value
            if (nq != q[r]) {
                q[r] = nq;
                changed = true;
            }
        }
        if (!changed) break;
    }
    Step s;
    for (size_t o : realOutputs_) s.realOut.push_back(out[o]);
    s.nextState.resize(regs.size());
    for (size_t r = 0; r < regs.size(); ++r) {
        const Register& reg = regs[r];
        if (reg.kind == RegKind::Latch) {
            s.nextState[r] = q[r];
            continue;
        }
        uint64_t d = out[static_cast<size_t>(reg.dOut)];
        if (reg.rst.valid()) {
            const uint64_t rn = reg.rst.viaOutput ? out[static_cast<size_t>(reg.rst.idx)]
                                                  : in[static_cast<size_t>(reg.rst.idx)];
            const uint64_t asserted = ~rn;  // the effective reset net is active low
            d = (asserted & (reg.rstValue ? ~0ull : 0ull)) | (~asserted & d);
        }
        s.nextState[r] = d;
    }
    return s;
}

namespace {
bool useExhaustive(const SimOptions& o, size_t vars) {
    if (o.mode == "exhaustive") return vars <= 30;
    if (o.mode == "random") return false;
    return vars <= o.exhaustiveLimit;
}
}  // namespace

EquivResult simulateSeqAgainstRtl(const RtlEvaluator& rtl, const Network& impl, const SimOptions& opts) {
    Stopwatch sw;
    EquivResult r;
    SeqNetModel model(impl);
    const auto& regs = impl.registers();
    // real input bits <-> RTL ports (by name and width)
    struct InBit {
        size_t port;
        int bit;
        std::string name;
    };
    std::vector<InBit> inBits;
    std::vector<std::string> outBitNames;
    {
        std::map<std::string, size_t> portIdx;
        for (size_t i = 0; i < rtl.inputs().size(); ++i) portIdx[rtl.inputs()[i].name] = i;
        for (const PortInfo& p : impl.ports()) {
            if (!p.isInput) continue;
            auto it = portIdx.find(p.name);
            if (it == portIdx.end() || rtl.inputs()[it->second].width != p.width) {
                r.status = EquivStatus::NotEquivalent;
                r.method = "seq-simulation";
                r.detail = "input port '" + p.name + "' does not match the RTL interface";
                return r;
            }
            for (int b = 0; b < p.width; ++b) {
                int idx = p.isVector ? (p.msb >= p.lsb ? p.lsb + b : p.lsb - b) : 0;
                inBits.push_back(
                    {it->second, b, p.isVector ? p.name + "[" + std::to_string(idx) + "]" : p.name});
            }
        }
        std::map<std::string, size_t> outIdx;
        for (size_t i = 0; i < rtl.outputs().size(); ++i) outIdx[rtl.outputs()[i].name] = i;
        for (const PortInfo& p : impl.ports()) {
            if (p.isInput) continue;
            auto it = outIdx.find(p.name);
            if (it == outIdx.end() || rtl.outputs()[it->second].width != p.width) {
                r.status = EquivStatus::NotEquivalent;
                r.method = "seq-simulation";
                r.detail = "output port '" + p.name + "' does not match the RTL interface";
                return r;
            }
            for (int b = 0; b < p.width; ++b) {
                int idx = p.isVector ? (p.msb >= p.lsb ? p.lsb + b : p.lsb - b) : 0;
                outBitNames.push_back(p.isVector ? p.name + "[" + std::to_string(idx) + "]" : p.name);
            }
        }
    }
    if (inBits.size() != model.realInputCount() || outBitNames.size() != model.realOutputCount()) {
        r.status = EquivStatus::NotEquivalent;
        r.method = "seq-simulation";
        r.detail = "port bit counts of the RTL and the network differ";
        return r;
    }
    const size_t n = inBits.size(), k = regs.size(), vars = n + k;
    r.exhaustive = useExhaustive(opts, vars);
    r.method = r.exhaustive ? "exhaustive-one-step" : "random-one-step";
    const uint64_t total = r.exhaustive ? (uint64_t{1} << vars) : opts.randomVectors;
    std::mt19937_64 rng(opts.seed);
    // output ports of the RTL: map each real output bit to (port index, bit)
    std::vector<std::pair<size_t, int>> outBits;
    {
        std::map<std::string, size_t> outIdx;
        for (size_t i = 0; i < rtl.outputs().size(); ++i) outIdx[rtl.outputs()[i].name] = i;
        for (const PortInfo& p : impl.ports())
            if (!p.isInput)
                for (int b = 0; b < p.width; ++b) outBits.emplace_back(outIdx[p.name], b);
    }
    std::vector<uint64_t> in(n), st(k);
    bool truncated = false;
    uint64_t done = 0;
    for (uint64_t base = 0; base < total; base += 64) {
        const uint64_t lanes = std::min<uint64_t>(64, total - base);
        for (size_t i = 0; i < vars; ++i) {
            uint64_t w = 0;
            if (r.exhaustive) {
                for (uint64_t l = 0; l < lanes; ++l) w |= (((base + l) >> i) & 1ull) << l;
            } else {
                w = rng();
                if (base == 0) w = (w & ~3ull) | 2ull;  // lane 0: all zeros, lane 1: all ones
            }
            (i < n ? in[i] : st[i - n]) = w;
        }
        const auto step = model.step(in, st);
        for (uint64_t l = 0; l < lanes; ++l) {
            std::vector<uint64_t> words(rtl.inputs().size(), 0);
            for (size_t i = 0; i < n; ++i) words[inBits[i].port] |= ((in[i] >> l) & 1ull) << inBits[i].bit;
            std::map<std::string, uint64_t> state;
            for (size_t q = 0; q < k; ++q) state[regs[q].signal] |= ((st[q] >> l) & 1ull) << regs[q].bit;
            const auto ref = rtl.evalSeq(words, state);
            auto fail = [&](const std::string& what, bool expected, bool actual) {
                r.status = EquivStatus::NotEquivalent;
                r.vectors = base + l + 1;
                r.cex.valid = true;
                for (size_t i = 0; i < n; ++i)
                    r.cex.inputs.emplace_back(inBits[i].name, ((in[i] >> l) & 1ull) != 0);
                for (size_t q = 0; q < k; ++q)
                    r.cex.inputs.emplace_back(regs[q].name + " (state)", ((st[q] >> l) & 1ull) != 0);
                r.cex.output = what;
                r.cex.expected = expected;
                r.cex.actual = actual;
                r.detail = "RTL interpreter and netlist disagree on " + what;
                r.seconds = sw.seconds();
            };
            for (size_t o = 0; o < outBits.size(); ++o) {
                const bool e = ((ref.outputs[outBits[o].first] >> outBits[o].second) & 1ull) != 0;
                const bool a = ((step.realOut[o] >> l) & 1ull) != 0;
                if (e != a) {
                    fail("output " + outBitNames[o], e, a);
                    return r;
                }
            }
            for (size_t q = 0; q < k; ++q) {
                auto it = ref.next.find(regs[q].signal);
                const bool e = it != ref.next.end() && ((it->second >> regs[q].bit) & 1ull) != 0;
                const bool a = ((step.nextState[q] >> l) & 1ull) != 0;
                if (e != a) {
                    fail("next state of " + regs[q].name, e, a);
                    return r;
                }
            }
            if (opts.rtlTimeBudgetSeconds > 0 && sw.seconds() > opts.rtlTimeBudgetSeconds) {
                truncated = true;
                done = base + l + 1;
                break;
            }
        }
        if (truncated) break;
    }
    if (truncated) {
        r.exhaustive = false;
        r.vectors = done;
        r.status = EquivStatus::SimulationPassed;
        r.detail = "only " + std::to_string(done) + " of " + std::to_string(total) +
                   " vectors compared against the RTL interpreter: it is slow on this design and hit the " +
                   std::to_string(static_cast<int>(opts.rtlTimeBudgetSeconds)) +
                   " s budget (not a proof; raise verification.rtl_time_budget_seconds for more)";
        r.seconds = sw.seconds();
        return r;
    }
    r.vectors = total;
    r.status = r.exhaustive ? EquivStatus::ProvenEquivalent : EquivStatus::SimulationPassed;
    r.detail = r.exhaustive
                   ? "all " + std::to_string(total) +
                         " (input, register-state) combinations: outputs and next-state agree"
                   : std::to_string(total) + " seeded random (input, state) vectors compared (not a proof)";
    r.seconds = sw.seconds();
    return r;
}

EquivResult cosimulateRtl(const RtlEvaluator& a, const RtlEvaluator& b, const SimOptions& opts,
                          unsigned cycles) {
    Stopwatch sw;
    EquivResult r;
    r.method = "cycle-simulation";
    if (a.inputs().size() != b.inputs().size() || a.outputs().size() != b.outputs().size()) {
        r.status = EquivStatus::NotEquivalent;
        r.detail = "interfaces differ";
        return r;
    }
    std::mt19937_64 rng(opts.seed);
    const unsigned runs =
        std::max<unsigned>(1, static_cast<unsigned>(opts.randomVectors / std::max(1u, cycles)));
    uint64_t steps = 0;
    for (unsigned run = 0; run < runs; ++run) {
        std::map<std::string, uint64_t> sa, sb;
        for (unsigned c = 0; c < cycles; ++c, ++steps) {
            std::vector<uint64_t> in(a.inputs().size());
            for (size_t i = 0; i < in.size(); ++i) {
                in[i] = rng();
                if (a.inputs()[i].width < 64) in[i] &= (1ull << a.inputs()[i].width) - 1;
                if (a.inputs()[i].width == 1 && c < 2)
                    in[i] = 0;  // single-bit controls start low (resets assert)
            }
            auto ra = a.evalSeq(in, sa), rb = b.evalSeq(in, sb);
            for (size_t o = 0; o < ra.outputs.size(); ++o)
                if (ra.outputs[o] != rb.outputs[o]) {
                    r.status = EquivStatus::NotEquivalent;
                    r.vectors = steps + 1;
                    r.detail = "output '" + a.outputs()[o].name + "' differs in cycle " + std::to_string(c) +
                               " of run " + std::to_string(run);
                    r.seconds = sw.seconds();
                    return r;
                }
            sa = std::move(ra.next);
            sb = std::move(rb.next);
        }
    }
    r.vectors = steps;
    r.status = EquivStatus::SimulationPassed;
    r.detail =
        std::to_string(steps) + " random clock cycles co-simulated from the all-zero state (not a proof)";
    r.seconds = sw.seconds();
    return r;
}

}  // namespace coreflow
