// Least squares where each unknown has a range: Mehrotra's interior point method,
// by a sparse Cholesky factor whose structure stays while its numbers change; then
// the unknowns that ended at a bound are put on it, and the others solved for
// without squaring the matrix, which gives back the figures that A'A loses.

#include "linalg/sparse.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace bro::linalg {

namespace {

using Vec = std::vector<double>;
size_t u(Index i) { return static_cast<size_t>(i); }

/// The least of |A y - b|^2 with lo <= y <= hi; A's columns are of length 1, so that y
/// and the slopes are both in the units of b.
struct Problem {
    Sparse a;
    Vec b, lo, hi;
    double unit = 1;  // |b|

    /// A y - b in r, A' r in g.
    void slope(const Vec& y, Vec& r, Vec& g) const {
        r.resize(u(a.m)), g.resize(u(a.n));
        multiply(a, y.data(), r.data());
        for (size_t i = 0; i < r.size(); ++i) r[i] -= b[i];
        multiplyT(a, r.data(), g.data());
    }
    /// How far a step down the slope would move y within its bounds, 0 at the least.
    double off(const Vec& y, const Vec& g) const {
        double most = 0;
        for (size_t j = 0; j < y.size(); ++j) most = std::max(most, std::fabs(y[j] - std::clamp(y[j] - g[j], lo[j], hi[j])));
        return most / unit;
    }
};

struct Interior {
    Vec y, zl, zu;
    Index steps = 0;
};

Interior interior(const Problem& P, Index most) {
    const size_t n = u(P.a.n);
    Interior s;
    s.y.resize(n), s.zl.assign(n, 0), s.zu.assign(n, 0);
    size_t bounds = 0;
    for (size_t j = 0; j < n; ++j) {
        const bool below = std::isfinite(P.lo[j]), above = std::isfinite(P.hi[j]);
        bounds += below, bounds += above;
        if (below && above) s.y[j] = std::clamp(0.0, P.lo[j] + 0.1 * (P.hi[j] - P.lo[j]), P.hi[j] - 0.1 * (P.hi[j] - P.lo[j]));
        else if (below) s.y[j] = std::max(0.0, P.lo[j] + std::max(P.unit, 1e-3 * std::fabs(P.lo[j])));
        else if (above) s.y[j] = std::min(0.0, P.hi[j] - std::max(P.unit, 1e-3 * std::fabs(P.hi[j])));
        if (below) s.zl[j] = P.unit;
        if (above) s.zu[j] = P.unit;
    }
    Sparse H = product(transpose(P.a), P.a);
    // The diagonal must be in the pattern even where a column is empty.
    {
        Sparse one;
        one.m = one.n = P.a.n;
        for (int32_t j = 0; j < P.a.n; ++j) one.i.push_back(j), one.x.push_back(1), one.p.push_back(j + 1);
        H = add(H, one, 0);
    }
    std::vector<size_t> diagonal(n);
    for (size_t j = 0; j < n; ++j)
        for (int32_t q = H.p[j]; q < H.p[j + 1]; ++q)
            if (H.i[static_cast<size_t>(q)] == static_cast<int32_t>(j)) diagonal[j] = static_cast<size_t>(q);
    const std::shared_ptr<const CholeskyPlan> plan = planCholesky(H);

    Vec r, g, rhs(n), dy(n), dl(n), du(n), best = s.y;
    double least = INFINITY, more = 1e-14;
    int still = 0;
    for (; s.steps < most; ++s.steps) {
        P.slope(s.y, r, g);
        double mu = 0;
        for (size_t j = 0; j < n; ++j) {
            if (std::isfinite(P.lo[j])) mu += (s.y[j] - P.lo[j]) * s.zl[j];
            if (std::isfinite(P.hi[j])) mu += (P.hi[j] - s.y[j]) * s.zu[j];
        }
        mu = bounds ? mu / static_cast<double>(bounds) : 0;
        const double off = P.off(s.y, g);
        if (off < least * 0.9) still = 0;
        else if (++still > 12) break;
        if (off < least) least = off, best = s.y;
        if (off < 1e-12) break;

        Sparse K = H;
        for (size_t j = 0; j < n; ++j) {
            double d = 0;
            if (std::isfinite(P.lo[j])) d += s.zl[j] / (s.y[j] - P.lo[j]);
            if (std::isfinite(P.hi[j])) d += s.zu[j] / (P.hi[j] - s.y[j]);
            K.x[diagonal[j]] += d;
        }
        std::optional<SparseCholesky> f;
        for (; !f; more *= 100) {  // columns that depend on each other need a little on the diagonal
            Sparse with = K;
            for (size_t j = 0; j < n; ++j) with.x[diagonal[j]] += more;
            try {
                f.emplace(std::move(with), plan);
            } catch (const Failure& e) {
                if (std::string(e.kind) != "indefinite" || more > 1e-4) throw;
                continue;
            }
            break;
        }
        // Solves for a step whose products should come to `aim` less what the first guess gave.
        const auto step = [&](double aim, bool second) {
            for (size_t j = 0; j < n; ++j) {
                rhs[j] = -g[j];
                const double was = dy[j], tl = aim - (second ? was * dl[j] : 0), tu = aim + (second ? was * du[j] : 0);
                if (std::isfinite(P.lo[j])) rhs[j] += tl / (s.y[j] - P.lo[j]);
                if (std::isfinite(P.hi[j])) rhs[j] -= tu / (P.hi[j] - s.y[j]);
            }
            Vec d = rhs;
            f->apply(d.data());
            for (size_t j = 0; j < n; ++j) {
                const double was = dy[j], tl = aim - (second ? was * dl[j] : 0), tu = aim + (second ? was * du[j] : 0);
                dl[j] = std::isfinite(P.lo[j]) ? (tl - s.zl[j] * d[j]) / (s.y[j] - P.lo[j]) - s.zl[j] : 0;
                du[j] = std::isfinite(P.hi[j]) ? (tu + s.zu[j] * d[j]) / (P.hi[j] - s.y[j]) - s.zu[j] : 0;
                dy[j] = d[j];
            }
        };
        // How far along the step y stays within its bounds, and the slopes above zero.
        const auto reach = [&](double& along, double& slopes) {
            along = slopes = 1;
            for (size_t j = 0; j < n; ++j) {
                if (std::isfinite(P.lo[j]) && dy[j] < 0) along = std::min(along, (P.lo[j] - s.y[j]) / dy[j]);
                if (std::isfinite(P.hi[j]) && dy[j] > 0) along = std::min(along, (P.hi[j] - s.y[j]) / dy[j]);
                if (dl[j] < 0) slopes = std::min(slopes, -s.zl[j] / dl[j]);
                if (du[j] < 0) slopes = std::min(slopes, -s.zu[j] / du[j]);
            }
        };
        double along = 1, slopes = 1;
        step(0, false);
        if (bounds) {
            reach(along, slopes);
            double after = 0;
            for (size_t j = 0; j < n; ++j) {
                if (std::isfinite(P.lo[j])) after += (s.y[j] + along * dy[j] - P.lo[j]) * (s.zl[j] + slopes * dl[j]);
                if (std::isfinite(P.hi[j])) after += (P.hi[j] - s.y[j] - along * dy[j]) * (s.zu[j] + slopes * du[j]);
            }
            const double left = mu > 0 ? after / static_cast<double>(bounds) / mu : 0;
            step(left * left * left * mu, true);
            reach(along, slopes);
            // One length for both, as the slope of the squares ties them together.
            along = slopes = std::min({1.0, 0.9995 * along, 0.9995 * slopes});
        }
        for (size_t j = 0; j < n; ++j) {
            const double y = s.y[j] + along * dy[j];
            // (A bound that is reached by rounding alone is stepped back from.)
            if ((std::isfinite(P.lo[j]) && !(y > P.lo[j])) || (std::isfinite(P.hi[j]) && !(y < P.hi[j]))) continue;
            s.y[j] = y;
        }
        for (size_t j = 0; j < n; ++j) s.zl[j] += slopes * dl[j], s.zu[j] += slopes * du[j];
    }
    s.y = std::move(best);
    return s;
}

/// The columns that are not at a bound, solved for with the others held there; those
/// that leave their range are held, and those that pull inward let go, a few times.
bool settle(const Problem& P, Vec& y, std::vector<int8_t>& side, double& off) {
    const size_t n = u(P.a.n);
    Vec r, g;
    std::vector<int8_t> at = side;
    for (int round = 0; round < 12; ++round) {
        Vec z(n);
        Sparse part;
        part.m = P.a.m;
        std::vector<size_t> of;
        for (size_t j = 0; j < n; ++j) {
            if (at[j]) {
                z[j] = at[j] < 0 ? P.lo[j] : P.hi[j];
                continue;
            }
            of.push_back(j);
            part.i.insert(part.i.end(), P.a.i.begin() + P.a.p[j], P.a.i.begin() + P.a.p[j + 1]);
            part.x.insert(part.x.end(), P.a.x.begin() + P.a.p[j], P.a.x.begin() + P.a.p[j + 1]);
            part.p.push_back(static_cast<int32_t>(part.i.size()));
        }
        part.n = static_cast<Index>(of.size());
        if (part.n > part.m) return false;
        if (part.n) {
            P.slope(z, r, g);
            Dense b(P.a.m, 1);
            for (size_t i = 0; i < r.size(); ++i) b.a[i] = -r[i];
            try {
                const LeastSquares s = sparseLeastSquares(part, b);
                for (size_t k = 0; k < of.size(); ++k) z[of[k]] = s.x.a[k];
            } catch (const Failure&) {
                return false;  // columns that depend on each other
            }
        }
        std::vector<int8_t> next = at;
        for (const size_t j : of)
            if (z[j] < P.lo[j] || z[j] > P.hi[j]) next[j] = z[j] < P.lo[j] ? -1 : 1;
        Vec inside = z;
        for (size_t j = 0; j < n; ++j) inside[j] = std::clamp(z[j], P.lo[j], P.hi[j]);
        P.slope(inside, r, g);
        if (const double now = P.off(inside, g); now < off) off = now, y = inside, side = next;
        for (size_t j = 0; j < n; ++j)
            if (at[j] && P.lo[j] < P.hi[j] && (at[j] < 0 ? g[j] < 0 : g[j] > 0) && std::fabs(g[j]) > 1e-13 * P.unit) next[j] = 0;
        if (next == at) return true;
        at = std::move(next);
    }
    return false;
}

}  // namespace

BoundedLeastSquares boundedLeastSquares(const Csc& a, const double* b, const double* lo, const double* hi, const BoundedOptions& o) {
    BoundedLeastSquares out;
    const size_t n = u(a.n);
    for (size_t j = 0; j < n; ++j)
        if (std::isnan(lo[j]) || std::isnan(hi[j]) || lo[j] > hi[j] || lo[j] == INFINITY || hi[j] == -INFINITY)
            throw Failure("input", "leastSquares: unknown " + std::to_string(j) + " has no range from " + std::to_string(lo[j]) + " to " + std::to_string(hi[j]), static_cast<Index>(j));
    if (!(o.damp >= 0) || !std::isfinite(o.damp)) throw Failure("input", "leastSquares: damp is a number not below zero");
    for (Index i = 0; i < a.m; ++i)
        if (!std::isfinite(b[i])) throw Failure("input", "leastSquares: right side " + std::to_string(i) + " is not a finite number", i);

    // Damping is n more rows, with damp on their diagonal. What has a range of one
    // number is taken out, with columns of zeros.
    out.x.assign(n, 0);
    Vec rest(b, b + a.m), length(n, 1);
    Problem P;
    P.a.m = a.m + (o.damp > 0 ? a.n : 0);
    std::vector<size_t> of;
    for (size_t j = 0; j < n; ++j) {
        double sum = o.damp * o.damp;
        for (int32_t q = a.p[j]; q < a.p[j + 1]; ++q) sum += a.x[q] * a.x[q];
        if (!std::isfinite(sum)) throw Failure("input", "leastSquares: column " + std::to_string(j) + " has an entry that is not finite, or too large", static_cast<Index>(j));
        if (lo[j] == hi[j] || sum == 0 || (std::isfinite(hi[j] - lo[j]) && hi[j] - lo[j] <= 1e-12 * std::min(std::fabs(lo[j]), std::fabs(hi[j])))) {
            out.x[j] = std::clamp(0.0, lo[j], hi[j]);
            for (int32_t q = a.p[j]; q < a.p[j + 1]; ++q) rest[static_cast<size_t>(a.i[q])] -= a.x[q] * out.x[j];
            continue;
        }
        length[j] = std::sqrt(sum);
        of.push_back(j);
        for (int32_t q = a.p[j]; q < a.p[j + 1]; ++q) P.a.i.push_back(a.i[q]), P.a.x.push_back(a.x[q] / length[j]);
        if (o.damp > 0) P.a.i.push_back(static_cast<int32_t>(a.m + static_cast<Index>(j))), P.a.x.push_back(o.damp / length[j]);
        P.a.p.push_back(static_cast<int32_t>(P.a.i.size()));
        P.lo.push_back(lo[j] * length[j]), P.hi.push_back(hi[j] * length[j]);
    }
    P.a.n = static_cast<Index>(of.size());
    P.b = rest;
    P.b.resize(u(P.a.m), 0);
    P.unit = norm2(P.a.m, P.b.data());
    if (!(P.unit > 1e-290)) P.unit = 1;
    if (!of.empty()) {
        Interior s = interior(P, o.most > 0 ? o.most : 200);
        out.iterations = s.steps;
        Vec r, g;
        P.slope(s.y, r, g);
        out.optimality = P.off(s.y, g);
        std::vector<int8_t> side(of.size(), 0);
        for (size_t k = 0; k < of.size(); ++k) {
            const double below = s.y[k] - P.lo[k], above = P.hi[k] - s.y[k];
            if (below < g[k]) side[k] = -1;
            else if (above < -g[k]) side[k] = 1;
        }
        Vec on = s.y;
        for (size_t k = 0; k < of.size(); ++k)
            if (side[k]) on[k] = side[k] < 0 ? P.lo[k] : P.hi[k];
        P.slope(on, r, g);
        if (const double now = P.off(on, g); now <= std::max(out.optimality, 0.1 * o.tolerance)) out.optimality = now, s.y = std::move(on);
        out.polished = settle(P, s.y, side, out.optimality);
        for (size_t k = 0; k < of.size(); ++k) out.x[of[k]] = std::clamp(s.y[k] / length[of[k]], lo[of[k]], hi[of[k]]);
    }
    out.converged = out.optimality <= o.tolerance;
    out.active.assign(n, 0);
    for (size_t j = 0; j < n; ++j) {
        const double close = 1e-12 * (std::fabs(out.x[j]) + (std::isfinite(hi[j] - lo[j]) ? hi[j] - lo[j] : 0));
        if (out.x[j] - lo[j] <= close) out.active[j] = -1;
        else if (hi[j] - out.x[j] <= close) out.active[j] = 1;
    }
    Vec r(u(a.m));
    multiply(a, out.x.data(), r.data());
    for (Index i = 0; i < a.m; ++i) r[u(i)] -= b[i];
    out.residual = norm2(a.m, r.data());
    return out;
}

}  // namespace bro::linalg
