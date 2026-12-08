#include "coreflow/synthesis/qm.hpp"

#include <algorithm>
#include <bit>
#include <set>
#include <unordered_set>

namespace coreflow {

unsigned Implicant::literals(unsigned nvars) const {
    uint32_t all = nvars >= 32 ? ~0u : ((1u << nvars) - 1u);
    return static_cast<unsigned>(std::popcount(~mask & all));
}

namespace {
uint64_t packKey(const Implicant& i) {
    return (static_cast<uint64_t>(i.mask) << 32) | i.value;
}

struct CoverSearch {
    const std::vector<std::vector<size_t>>& coverers;  // per minterm: prime indices covering it
    const std::vector<Implicant>& primes;
    unsigned nvars;
    size_t nodeBudget = 200000;
    size_t nodes = 0;
    bool aborted = false;
    std::vector<size_t> best;
    size_t bestTerms = ~size_t{0}, bestLits = ~size_t{0};
    std::vector<size_t> chosen;
    std::vector<uint8_t> covered;
    std::vector<uint32_t> coverCount;
    const std::vector<std::vector<size_t>>& primeCovers;  // per prime: minterm indices it covers

    void search(size_t terms, size_t lits) {
        if (aborted) return;
        if (++nodes > nodeBudget) {
            aborted = true;
            return;
        }
        if (terms > bestTerms || (terms == bestTerms && lits >= bestLits)) return;
        // pick the uncovered minterm with the fewest candidate primes
        size_t pick = covered.size();
        size_t fewest = ~size_t{0};
        for (size_t m = 0; m < covered.size(); ++m)
            if (!covered[m] && coverers[m].size() < fewest) {
                fewest = coverers[m].size();
                pick = m;
            }
        if (pick == covered.size()) {
            bestTerms = terms;
            bestLits = lits;
            best = chosen;
            return;
        }
        for (size_t p : coverers[pick]) {
            std::vector<size_t> newly;
            for (size_t m : primeCovers[p])
                if (!covered[m]) {
                    covered[m] = 1;
                    newly.push_back(m);
                }
            chosen.push_back(p);
            search(terms + 1, lits + primes[p].literals(nvars));
            chosen.pop_back();
            for (size_t m : newly) covered[m] = 0;
            if (aborted) return;
        }
    }
};
}  // namespace

QmResult quineMcCluskey(unsigned nvars, const std::vector<uint32_t>& minterms,
                        const std::vector<uint32_t>& dontCares) {
    QmResult res;
    if (minterms.empty()) return res;
    // ---- 1. prime implicant generation by repeated merging of terms that differ in one bit
    std::set<Implicant> current;
    for (uint32_t m : minterms) current.insert({m, 0});
    for (uint32_t d : dontCares) current.insert({d, 0});
    std::set<Implicant> primes;
    while (!current.empty()) {
        std::unordered_set<uint64_t> lookup;
        for (const auto& i : current) lookup.insert(packKey(i));
        std::set<Implicant> next;
        std::unordered_set<uint64_t> merged;
        for (const auto& i : current)
            for (unsigned bit = 0; bit < nvars; ++bit) {
                uint32_t bm = 1u << bit;
                if ((i.mask & bm) || (i.value & bm)) continue;  // pair (i with bit=0, partner with bit=1)
                Implicant partner{i.value | bm, i.mask};
                if (lookup.count(packKey(partner))) {
                    next.insert({i.value, i.mask | bm});
                    merged.insert(packKey(i));
                    merged.insert(packKey(partner));
                }
            }
        for (const auto& i : current)
            if (!merged.count(packKey(i))) primes.insert(i);
        current = std::move(next);
    }
    res.primes.assign(primes.begin(), primes.end());
    // drop primes that cover only don't-cares
    std::vector<Implicant> useful;
    for (const auto& p : res.primes)
        if (std::any_of(minterms.begin(), minterms.end(), [&](uint32_t m) { return p.covers(m); }))
            useful.push_back(p);
    res.primes = useful;

    // ---- 2. essential primes
    std::vector<uint32_t> mts = minterms;
    std::sort(mts.begin(), mts.end());
    mts.erase(std::unique(mts.begin(), mts.end()), mts.end());
    std::vector<std::vector<size_t>> coverers(mts.size()), primeCovers(res.primes.size());
    for (size_t m = 0; m < mts.size(); ++m)
        for (size_t p = 0; p < res.primes.size(); ++p)
            if (res.primes[p].covers(mts[m])) {
                coverers[m].push_back(p);
                primeCovers[p].push_back(m);
            }
    std::vector<uint8_t> isEssential(res.primes.size(), 0), covered(mts.size(), 0);
    for (size_t m = 0; m < mts.size(); ++m)
        if (coverers[m].size() == 1) isEssential[coverers[m][0]] = 1;
    for (size_t p = 0; p < res.primes.size(); ++p)
        if (isEssential[p]) {
            res.essentials.push_back(res.primes[p]);
            res.cover.push_back(res.primes[p]);
            for (size_t m : primeCovers[p]) covered[m] = 1;
        }

    // ---- 3. cover the rest: exact branch-and-bound with a node budget, greedy fallback
    bool remaining = std::any_of(covered.begin(), covered.end(), [](uint8_t c) { return !c; });
    if (remaining) {
        CoverSearch cs{coverers,   res.primes, nvars, 200000,  0,  false,      {},
                       ~size_t{0}, ~size_t{0}, {},    covered, {}, primeCovers};
        // prime candidates that are not already essential
        cs.search(0, 0);
        if (!cs.aborted && !cs.best.empty()) {
            for (size_t p : cs.best) res.cover.push_back(res.primes[p]);
        } else {
            res.exactCover = false;
            std::vector<uint8_t> cov = covered;
            for (;;) {
                size_t bestP = res.primes.size(), bestGain = 0;
                for (size_t p = 0; p < res.primes.size(); ++p) {
                    size_t gain = 0;
                    for (size_t m : primeCovers[p]) gain += !cov[m];
                    if (gain > bestGain ||
                        (gain == bestGain && gain > 0 &&
                         res.primes[p].literals(nvars) < res.primes[bestP].literals(nvars))) {
                        bestGain = gain;
                        bestP = p;
                    }
                }
                if (bestGain == 0) break;
                res.cover.push_back(res.primes[bestP]);
                for (size_t m : primeCovers[bestP]) cov[m] = 1;
            }
        }
    }
    for (const auto& c : res.cover) res.literals += c.literals(nvars);
    return res;
}

std::vector<uint64_t> coneTruthTable(const Network& net, NodeId root, const std::vector<NodeId>& support) {
    const unsigned k = static_cast<unsigned>(support.size());
    const size_t bits = size_t{1} << k;
    const size_t words = std::max<size_t>(1, bits / 64);
    std::vector<std::vector<uint64_t>> val(net.size());
    static const uint64_t pat[6] = {0xAAAAAAAAAAAAAAAAull, 0xCCCCCCCCCCCCCCCCull, 0xF0F0F0F0F0F0F0F0ull,
                                    0xFF00FF00FF00FF00ull, 0xFFFF0000FFFF0000ull, 0xFFFFFFFF00000000ull};
    for (unsigned i = 0; i < k; ++i) {
        std::vector<uint64_t> w(words);
        for (size_t j = 0; j < words; ++j) w[j] = i < 6 ? pat[i] : (((j >> (i - 6)) & 1) ? ~0ull : 0ull);
        val[support[i]] = std::move(w);
    }
    for (NodeId id : net.faninCone(root)) {
        const Node& n = net.node(id);
        if (!val[id].empty()) continue;
        if (n.type == NodeType::Constant) {
            val[id].assign(words, n.constValue ? ~0ull : 0ull);
            continue;
        }
        if (n.type == NodeType::Input) {
            val[id].assign(words, 0);
            continue;
        }  // outside the support
        std::vector<uint64_t> w(words);
        for (size_t j = 0; j < words; ++j)
            w[j] = evalGateWord(n.type, val[n.fanin[0]][j], n.nfanin > 1 ? val[n.fanin[1]][j] : 0,
                                n.nfanin > 2 ? val[n.fanin[2]][j] : 0);
        val[id] = std::move(w);
    }
    std::vector<uint64_t> t = val[root];
    if (bits < 64) t[0] &= (1ull << bits) - 1;
    return t;
}

std::vector<uint32_t> mintermsOf(const std::vector<uint64_t>& table, unsigned nvars, bool value) {
    std::vector<uint32_t> m;
    for (size_t i = 0; i < (size_t{1} << nvars); ++i)
        if (((table[i / 64] >> (i % 64)) & 1) == (value ? 1u : 0u)) m.push_back(static_cast<uint32_t>(i));
    return m;
}

NodeId sopToNodes(NetBuilder& b, const std::vector<Implicant>& cover, const std::vector<NodeId>& vars) {
    auto tree = [&](NodeType op, std::vector<NodeId> v) {
        while (v.size() > 1) {
            std::vector<NodeId> next;
            for (size_t i = 0; i + 1 < v.size(); i += 2) next.push_back(b.mk(op, v[i], v[i + 1]));
            if (v.size() % 2) next.push_back(v.back());
            v = std::move(next);
        }
        return v[0];
    };
    if (cover.empty()) return b.constant(false);
    std::vector<NodeId> terms;
    for (const auto& imp : cover) {
        std::vector<NodeId> lits;
        for (size_t i = 0; i < vars.size(); ++i) {
            if ((imp.mask >> i) & 1) continue;
            lits.push_back(((imp.value >> i) & 1) ? vars[i] : b.mkNot(vars[i]));
        }
        terms.push_back(lits.empty() ? b.constant(true) : tree(NodeType::And, lits));
    }
    return tree(NodeType::Or, terms);
}

NodeId buildMinimized(NetBuilder& b, const std::vector<uint64_t>& table, const std::vector<NodeId>& vars,
                      QmResult* info) {
    const unsigned k = static_cast<unsigned>(vars.size());
    auto on = mintermsOf(table, k, true);
    if (on.empty()) return b.constant(false);
    if (on.size() == (size_t{1} << k)) return b.constant(true);
    auto off = mintermsOf(table, k, false);
    QmResult pos = quineMcCluskey(k, on);
    QmResult neg = quineMcCluskey(k, off);
    // cost: literals + terms; the complement needs one extra inverter
    size_t cp = pos.literals + pos.cover.size(), cn = neg.literals + neg.cover.size() + 1;
    if (cn < cp) {
        if (info) *info = neg;
        return b.mkNot(sopToNodes(b, neg.cover, vars));
    }
    if (info) *info = pos;
    return sopToNodes(b, pos.cover, vars);
}

}  // namespace coreflow
