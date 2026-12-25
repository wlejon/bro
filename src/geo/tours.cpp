// Rounds past many stops: strings of neighbouring stops are taken out of a plan
// and put back where they cost least, some thousand times, with worse plans
// accepted less and less often.

#include "geo/roads.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>

namespace bro::geo {

namespace {

class Planner {
public:
    explicit Planner(const TourProblem& p) : p_(p), random_(p.seed), n_(p.stops.size()) {
        near_.resize(n_);
        for (uint32_t i = 0; i < n_; ++i) {
            auto& list = near_[i];
            list.resize(n_);
            std::iota(list.begin(), list.end(), 0u);
            const auto apart = [&](uint32_t j) { return std::min(cost(p_.row[i], p_.row[j]), cost(p_.row[j], p_.row[i])); };
            const size_t keep = std::min<size_t>(n_, 200);
            std::partial_sort(list.begin(), list.begin() + static_cast<ptrdiff_t>(keep), list.end(), [&](uint32_t a, uint32_t b) {
                const double x = a == i ? -1 : apart(a), y = b == i ? -1 : apart(b);
                return x != y ? x < y : a < b;
            });
            list.resize(keep);
        }
    }

    TourPlan solve() {
        Plan now;
        now.rounds.resize(p_.vehicles.size());
        now.left.resize(n_);
        std::iota(now.left.begin(), now.left.end(), 0u);
        now.length.assign(p_.vehicles.size(), 0);
        now.of.assign(n_, kNever);
        recreate(now, false);
        Plan best = now;
        const uint64_t steps = p_.steps ? p_.steps : std::clamp<uint64_t>(n_ * 300, 2000, 120000);
        double most = 0;
        size_t legs = 0;
        for (size_t i = 0; i < n_; ++i)
            for (size_t k = 1; k < std::min<size_t>(near_[i].size(), 6); ++k)
                if (const double c = cost(p_.row[i], p_.row[near_[i][k]]); std::isfinite(c)) most += c, ++legs;
        const double hot = legs ? most / static_cast<double>(legs) : 1, cold = hot * 0.002;
        for (uint64_t s = 0; s < steps && n_ > 1; ++s) {
            Plan next = now;
            ruin(next);
            recreate(next, true);
            const double heat = hot * std::pow(cold / std::max(hot, 1e-9), static_cast<double>(s) / static_cast<double>(steps));
            const double a = score(next), b = score(now);
            if (a < b - heat * std::log(std::max(uniform(), 1e-12))) {
                now = std::move(next);
                if (a < score(best) - 1e-9) best = now;
            }
        }
        TourPlan out;
        out.rounds = std::move(best.rounds);
        out.left = std::move(best.left);
        std::sort(out.left.begin(), out.left.end());
        for (size_t v = 0; v < out.rounds.size(); ++v)
            if (!out.rounds[v].empty()) out.cost += best.length[v];
        return out;
    }

private:
    struct Plan {
        std::vector<std::vector<uint32_t>> rounds;
        std::vector<double> length;  // seconds on the road of each
        std::vector<uint32_t> of;    // which round a stop is in
        std::vector<uint32_t> left;
    };

    double cost(size_t a, size_t b) const { return p_.cost[a * p_.n + b]; }
    double uniform() { return static_cast<double>(random_() >> 11) * 0x1p-53; }
    size_t below(size_t n) { return static_cast<size_t>(uniform() * static_cast<double>(n)); }

    double score(const Plan& p) const {
        double s = 0;
        for (size_t v = 0; v < p.rounds.size(); ++v)
            if (!p.rounds[v].empty()) s += p.length[v] + p_.vehicleCost;
        // Leaving a stop out is worse than any way to it.
        return s + static_cast<double>(p.left.size()) * 1e7;
    }
    double lengthOf(size_t v, const std::vector<uint32_t>& r) const {
        if (r.empty()) return 0;
        const Vehicle& w = p_.vehicles[v];
        double s = cost(w.depot, p_.row[r[0]]);
        for (size_t i = 1; i < r.size(); ++i) s += cost(p_.row[r[i - 1]], p_.row[r[i]]);
        return p_.open ? s : s + cost(p_.row[r.back()], w.home);
    }

    void ruin(Plan& p) {
        const size_t seed = below(n_);
        size_t filled = 0, placed = 0;
        for (const auto& r : p.rounds) filled += !r.empty(), placed += r.size();
        if (!filled) return;
        const double average = static_cast<double>(placed) / static_cast<double>(filled);
        const double longest = std::min(10.0, average);
        const double strings = std::max(1.0, 4 * 10.0 / (1 + longest) - 1);
        const auto count = static_cast<size_t>(uniform() * strings + 1);
        std::vector<uint8_t> hit(p.rounds.size());
        // One round alone is cut in several places, or it would never be.
        const bool alone = filled == 1;
        size_t done = 0;
        for (const uint32_t c : near_[seed]) {
            if (done >= count) break;
            const uint32_t v = p.of[c];
            if (v == kNever || (hit[v] && !alone)) continue;
            hit[v] = 1;
            ++done;
            auto& r = p.rounds[v];
            const auto at = static_cast<size_t>(std::find(r.begin(), r.end(), c) - r.begin());
            const size_t size = std::min(r.size(), static_cast<size_t>(uniform() * std::min(longest, static_cast<double>(r.size())) + 1));
            const size_t low = at + 1 > size ? at + 1 - size : 0, high = std::min(at, r.size() - size);
            const size_t from = low + below(high - low + 1);
            // Half the time some within the string stay.
            size_t keep = 0;
            if (uniform() < 0.5 && size > 1)
                while (size + keep < r.size() && uniform() > 0.5) ++keep;
            const size_t span = std::min(size + keep, r.size() - from), skip = keep ? below(size) : span;
            std::vector<uint32_t> rest;
            for (size_t i = 0; i < r.size(); ++i) {
                const bool out = i >= from && i < from + span && !(i >= from + skip && i < from + skip + keep);
                if (out) p.left.push_back(r[i]), p.of[r[i]] = kNever;
                else rest.push_back(r[i]);
            }
            r = std::move(rest);
            p.length[v] = lengthOf(v, r);
        }
    }

    void recreate(Plan& p, bool blink) {
        std::vector<uint32_t> list = std::move(p.left);
        p.left.clear();
        const size_t kind = below(4);
        std::vector<double> key(n_);
        for (const uint32_t i : list) {
            const double depot = p_.vehicles.empty() ? 0 : cost(p_.vehicles[0].depot, p_.row[i]);
            key[i] = kind == 0 ? uniform() : kind == 1 ? -p_.stops[i].load : kind == 2 ? -depot : std::isfinite(p_.stops[i].closes) ? p_.stops[i].closes - p_.stops[i].opens : 1e12 + uniform();
        }
        std::sort(list.begin(), list.end(), [&](uint32_t a, uint32_t b) { return key[a] != key[b] ? key[a] < key[b] : a < b; });
        // What each round carries and when it is where, kept while it does not change.
        std::vector<Times> times(p.rounds.size());
        for (size_t v = 0; v < p.rounds.size(); ++v) times[v] = timesOf(v, p.rounds[v]);
        for (const uint32_t c : list) {
            double best = kInf;
            size_t bv = 0, bi = 0;
            const Stop& s = p_.stops[c];
            for (size_t v = 0; v < p.rounds.size(); ++v) {
                const Vehicle& w = p_.vehicles[v];
                const auto& r = p.rounds[v];
                if (times[v].load + s.load > w.capacity) continue;
                // Of empty rounds that are alike one is enough.
                if (r.empty() && v && p.rounds[v - 1].empty() && same(w, p_.vehicles[v - 1])) continue;
                for (size_t i = 0; i <= r.size(); ++i) {
                    if (blink && uniform() < 0.01) continue;
                    const size_t before = i ? p_.row[r[i - 1]] : w.depot, me = p_.row[c];
                    const bool last = i == r.size();
                    const double to = cost(before, me), on = last ? p_.open ? 0 : cost(me, w.home) : cost(me, p_.row[r[i]]);
                    const double was = r.empty() || (last && p_.open) ? 0 : cost(before, last ? w.home : p_.row[r[i]]);
                    const double more = to + on - was + (r.empty() ? p_.vehicleCost : 0);
                    if (!(more < best) || !(p.length[v] + to + on - was <= w.most)) continue;
                    // There in time, and all that follow still in time.
                    const double arrive = std::max(times[v].leave[i] + to, s.opens);
                    if (arrive > s.closes || arrive + s.service + on > times[v].latest[i]) continue;
                    best = more, bv = v, bi = i;
                }
            }
            if (best == kInf) {
                p.left.push_back(c);
                continue;
            }
            auto& r = p.rounds[bv];
            r.insert(r.begin() + static_cast<ptrdiff_t>(bi), c);
            p.of[c] = static_cast<uint32_t>(bv);
            p.length[bv] = lengthOf(bv, r);
            times[bv] = timesOf(bv, r);
        }
    }

    struct Times {
        double load = 0;
        std::vector<double> leave;   // from the place before position i, the depot first
        std::vector<double> latest;  // that one may be at what is at position i, the end last
    };
    Times timesOf(size_t v, const std::vector<uint32_t>& r) const {
        const Vehicle& w = p_.vehicles[v];
        Times t;
        t.leave.push_back(w.starts);
        size_t at = w.depot;
        for (const uint32_t c : r) {
            t.load += p_.stops[c].load;
            t.leave.push_back(std::max(t.leave.back() + cost(at, p_.row[c]), p_.stops[c].opens) + p_.stops[c].service);
            at = p_.row[c];
        }
        t.latest.assign(r.size() + 1, w.ends);
        for (size_t i = r.size(); i-- > 0;) {
            const Stop& s = p_.stops[r[i]];
            const double on = i + 1 < r.size() ? cost(p_.row[r[i]], p_.row[r[i + 1]]) : p_.open ? 0 : cost(p_.row[r[i]], w.home);
            t.latest[i] = std::min(s.closes, t.latest[i + 1] - on - s.service);
        }
        return t;
    }
    static bool same(const Vehicle& a, const Vehicle& b) {
        return a.capacity == b.capacity && a.starts == b.starts && a.ends == b.ends && a.most == b.most && a.depot == b.depot && a.home == b.home;
    }

    const TourProblem& p_;
    std::mt19937_64 random_;
    size_t n_;
    std::vector<std::vector<uint32_t>> near_;
};

}  // namespace

TourPlan planTours(const TourProblem& p) {
    if (p.cost.size() != p.n * p.n) fail("the costs of a tour are a square matrix");
    if (p.vehicles.empty()) fail("a tour needs a vehicle");
    if (p.stops.size() != p.row.size() || p.stops.size() > 20000) fail("a tour is of up to 20,000 stops");
    for (const size_t r : p.row)
        if (r >= p.n) fail("a stop is outside the matrix");
    for (const Vehicle& v : p.vehicles)
        if (v.depot >= p.n || v.home >= p.n) fail("a vehicle's depot is outside the matrix");
    for (const double c : p.cost)
        if (std::isnan(c) || c < 0) fail("the costs of a tour are numbers from 0 up");
    return Planner(p).solve();
}

}  // namespace bro::geo
