// Sparse LU with partial pivoting, a column at a time from the left (Gilbert and
// Peierls), with the search for each column's pattern cut short by symmetric
// pruning (Eisenstat and Liu); and least squares through it.

#include "linalg/sparse.h"

#include <algorithm>
#include <cmath>

namespace bro::linalg {

namespace {
size_t u(int64_t v) { return static_cast<size_t>(v); }
}

SparseLU::SparseLU(Sparse matrix, double threshold) : a(std::move(matrix)), threshold_(std::clamp(threshold, 1e-8, 1.0)) {
    if (a.m != a.n) throw Failure("input", "lu: the matrix is " + std::to_string(a.m) + " by " + std::to_string(a.n) + ", not square");
    n = a.n;
    // Of a pattern that is symmetric, more or less, the order is chosen for A + A'
    // and the diagonal kept to; of others for A' A, whatever the pivots turn out.
    const Sparse t = transpose(a);
    Index twins = 0, off = 0;
    for (Index j = 0; j < n; ++j) {
        Index q = a.p[u(j)], r = t.p[u(j)];
        while (q < a.p[u(j) + 1] && r < t.p[u(j) + 1]) {
            const int32_t i = a.i[u(q)], k = t.i[u(r)];
            twins += i == k && i != j;
            q += i <= k, r += k <= i;
        }
        for (Index e = a.p[u(j)]; e < a.p[u(j) + 1]; ++e) off += a.i[u(e)] != j;
    }
    const Sparse pattern = symmetricPattern(a, 10 * twins < 3 * off);
    order_ = minimumDegree(n, pattern.p.data(), pattern.i.data());
    rowScale();
    factor();
}

void SparseLU::rowScale() {
    scale_.assign(u(n), 0.0);
    for (size_t q = 0; q < a.x.size(); ++q) {
        if (!std::isfinite(a.x[q])) throw Failure("input", "lu: the matrix has an entry that is not a finite number, in row " + std::to_string(a.i[q]), a.i[q]);
        scale_[u(a.i[q])] = std::max(scale_[u(a.i[q])], std::fabs(a.x[q]));
    }
    for (Index r = 0; r < n; ++r) {
        if (scale_[u(r)] == 0) throw Failure("singular", "the matrix is singular: row " + std::to_string(r) + " is zero", r);
        scale_[u(r)] = 1 / scale_[u(r)];
    }
}

void SparseLU::factor() {
    kept = false;
    place_.assign(u(n), -1);
    lp_.assign(u(n) + 1, 0), up_.assign(u(n) + 1, 0);
    li_.clear(), lx_.clear(), ui_.clear(), ux_.clear();
    const size_t guess = a.i.size() * 4 + u(n);
    li_.reserve(guess), lx_.reserve(guess), ui_.reserve(guess), ux_.reserve(guess);
    std::vector<double> x(u(n), 0.0);
    std::vector<int32_t> found(u(n)), stack(u(n)), mark(u(n), -1);
    std::vector<int64_t> next(u(n)), end(u(n));  // of L's column k: where its search ends
    std::vector<uint8_t> pruned(u(n), 0);
    for (int32_t k = 0; k < n; ++k) {
        lp_[u(k)] = static_cast<int64_t>(li_.size()), up_[u(k)] = static_cast<int64_t>(ui_.size());
        const int32_t col = order_[u(k)];
        // The rows this column fills, each after those it depends on.
        auto top = static_cast<int32_t>(n);
        double size = 0;
        for (int32_t q = a.p[u(col)]; q < a.p[u(col) + 1]; ++q) {
            if (mark[u(a.i[u(q)])] == k) continue;
            int32_t depth = 0;
            stack[0] = a.i[u(q)];
            while (depth >= 0) {
                const int32_t row = stack[u(depth)], j = place_[u(row)];
                if (mark[u(row)] != k) mark[u(row)] = k, next[u(depth)] = j < 0 ? 0 : lp_[u(j)] + 1;
                const int64_t last = j < 0 ? 0 : end[u(j)];
                bool deeper = false;
                for (int64_t e = next[u(depth)]; e < last; ++e)
                    if (mark[u(li_[u(e)])] != k) {
                        next[u(depth)] = e + 1;
                        stack[u(++depth)] = li_[u(e)];
                        deeper = true;
                        break;
                    }
                if (!deeper) found[u(--top)] = row, --depth;
            }
        }
        for (int32_t q = a.p[u(col)]; q < a.p[u(col) + 1]; ++q) {
            const auto r = u(a.i[u(q)]);
            x[r] = a.x[u(q)] * scale_[r];
            size = std::max(size, std::fabs(x[r]));
        }
        double best = -1;
        int32_t row = -1;
        for (int32_t q = top; q < n; ++q) {
            const int32_t r = found[u(q)], j = place_[u(r)];
            const double v = x[u(r)];
            if (j < 0) {
                // (All that changes it has come before it.)
                if (std::fabs(v) > best) best = std::fabs(v), row = r;
                continue;
            }
            ui_.push_back(j), ux_.push_back(v);
            if (v != 0)
                for (int64_t e = lp_[u(j)] + 1; e < lp_[u(j) + 1]; ++e) x[u(li_[u(e)])] -= lx_[u(e)] * v;
        }
        if (row < 0 || !(best > 1e-16 * size) || !std::isfinite(best)) throw Failure("singular", "the matrix is singular: nothing determines unknown " + std::to_string(col), col);
        if (place_[u(col)] < 0 && mark[u(col)] == k && std::fabs(x[u(col)]) >= threshold_ * best) row = col;
        const double d = x[u(row)];
        ui_.push_back(k), ux_.push_back(d);
        place_[u(row)] = k;
        li_.push_back(row), lx_.push_back(1);
        for (int32_t q = top; q < n; ++q) {
            const int32_t r = found[u(q)];
            if (place_[u(r)] < 0) li_.push_back(r), lx_.push_back(x[u(r)] / d);
            x[u(r)] = 0;
        }
        lp_[u(k) + 1] = end[u(k)] = static_cast<int64_t>(li_.size());
        // Where L has the new pivot's row in a column that U has here, later
        // searches reach the rows after it through this column too.
        for (int64_t q = up_[u(k)]; q + 1 < static_cast<int64_t>(ui_.size()); ++q) {
            const auto j = u(ui_[u(q)]);
            if (pruned[j]) continue;
            const auto from = li_.begin() + lp_[j] + 1, to = li_.begin() + lp_[j + 1];
            if (std::find(from, to, row) == to) continue;
            int64_t keep = lp_[j] + 1;
            for (int64_t e = keep; e < lp_[j + 1]; ++e)
                if (place_[u(li_[u(e)])] >= 0) std::swap(li_[u(e)], li_[u(keep)]), std::swap(lx_[u(e)], lx_[u(keep)]), ++keep;
            end[j] = keep, pruned[j] = 1;
        }
    }
    up_[u(n)] = static_cast<int64_t>(ui_.size());
    for (int32_t& r : li_) r = place_[u(r)];
}

/// The old steps with new numbers; false where a pivot has become a poor one.
bool SparseLU::sameSteps() {
    std::vector<double> x(u(n), 0.0);
    for (Index k = 0; k < n; ++k) {
        const int32_t col = order_[u(k)];
        for (int32_t q = a.p[u(col)]; q < a.p[u(col) + 1]; ++q) x[u(place_[u(a.i[u(q)])])] = a.x[u(q)] * scale_[u(a.i[u(q)])];
        const int64_t diagonal = up_[u(k) + 1] - 1;
        for (int64_t q = up_[u(k)]; q < diagonal; ++q) {
            const auto j = u(ui_[u(q)]);
            const double v = ux_[u(q)] = x[j];
            x[j] = 0;
            if (v != 0)
                for (int64_t e = lp_[j] + 1; e < lp_[j + 1]; ++e) x[u(li_[u(e)])] -= lx_[u(e)] * v;
        }
        const double d = x[u(k)];
        double most = std::fabs(d);
        for (int64_t e = lp_[u(k)] + 1; e < lp_[u(k) + 1]; ++e) most = std::max(most, std::fabs(x[u(li_[u(e)])]));
        if (!(std::fabs(d) > 1e-3 * most) || !std::isfinite(most)) return false;
        ux_[u(diagonal)] = d, x[u(k)] = 0;
        for (int64_t e = lp_[u(k)] + 1; e < lp_[u(k) + 1]; ++e) lx_[u(e)] = x[u(li_[u(e)])] / d, x[u(li_[u(e)])] = 0;
    }
    return true;
}

bool SparseLU::refactor(Sparse matrix) {
    if (matrix.n != n || matrix.p != a.p || matrix.i != a.i) return false;
    a = std::move(matrix);
    valuesChanged();
    rowScale();
    if (sameSteps()) kept = true;
    else factor();
    return true;
}

void SparseLU::apply(double* b) const {
    std::vector<double> x(u(n));
    for (Index r = 0; r < n; ++r) x[u(place_[u(r)])] = b[r] * scale_[u(r)];
    for (Index j = 0; j < n; ++j)
        if (const double v = x[u(j)]; v != 0)
            for (int64_t e = lp_[u(j)] + 1; e < lp_[u(j) + 1]; ++e) x[u(li_[u(e)])] -= lx_[u(e)] * v;
    for (Index j = n - 1; j >= 0; --j) {
        const int64_t diagonal = up_[u(j) + 1] - 1;
        const double v = x[u(j)] /= ux_[u(diagonal)];
        if (v != 0)
            for (int64_t e = up_[u(j)]; e < diagonal; ++e) x[u(ui_[u(e)])] -= ux_[u(e)] * v;
    }
    for (Index k = 0; k < n; ++k) b[order_[u(k)]] = x[u(k)];
}
void SparseLU::applyT(double* b) const {
    std::vector<double> x(u(n));
    for (Index k = 0; k < n; ++k) x[u(k)] = b[order_[u(k)]];
    for (Index j = 0; j < n; ++j) {
        const int64_t diagonal = up_[u(j) + 1] - 1;
        double v = x[u(j)];
        for (int64_t e = up_[u(j)]; e < diagonal; ++e) v -= ux_[u(e)] * x[u(ui_[u(e)])];
        x[u(j)] = v / ux_[u(diagonal)];
    }
    for (Index j = n - 1; j >= 0; --j) {
        double v = x[u(j)];
        for (int64_t e = lp_[u(j)] + 1; e < lp_[u(j) + 1]; ++e) v -= lx_[u(e)] * x[u(li_[u(e)])];
        x[u(j)] = v;
    }
    for (Index r = 0; r < n; ++r) b[r] = x[u(place_[u(r)])] * scale_[u(r)];
}
void SparseLU::product(const double* x, double* out, double* size) const {
    std::fill(out, out + n, 0.0), std::fill(size, size + n, 0.0);
    for (Index j = 0; j < n; ++j)
        for (Index q = a.p[u(j)]; q < a.p[u(j) + 1]; ++q) {
            const double v = a.x[u(q)] * x[j];
            out[a.i[u(q)]] += v, size[a.i[u(q)]] += std::fabs(v);
        }
}
void SparseLU::productT(const double* x, double* out, double* size) const {
    for (Index j = 0; j < n; ++j) {
        double s = 0, t = 0;
        for (Index q = a.p[u(j)]; q < a.p[u(j) + 1]; ++q) {
            const double v = a.x[u(q)] * x[a.i[u(q)]];
            s += v, t += std::fabs(v);
        }
        out[j] = s, size[j] = t;
    }
}

// The residual r and x together:  [w I  A; A' 0] [r / w; x] = [b; 0].
LeastSquares sparseLeastSquares(const Csc& a, const Dense& b) {
    if (a.m < a.n) throw Failure("input", "leastSquares: a sparse matrix needs at least as many rows as columns");
    if (a.m != b.m) throw Failure("input", "leastSquares: the matrix has " + std::to_string(a.m) + " rows and the right side " + std::to_string(b.m));
    double most = 0, squares = 0;
    for (Index q = 0; q < a.count(); ++q) most = std::max(most, std::fabs(a.x[q])), squares += a.x[q] * a.x[q];
    const double weight = most > 0 ? most / 1000 : 1;
    std::vector<int32_t> row, col;
    std::vector<double> value;
    const auto put = [&](Index i, Index j, double v) { row.push_back(static_cast<int32_t>(i)), col.push_back(static_cast<int32_t>(j)), value.push_back(v); };
    for (Index i = 0; i < a.m; ++i) put(i, i, weight);
    for (Index j = 0; j < a.n; ++j)
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q) put(a.i[q], a.m + j, a.x[q]), put(a.m + j, a.i[q], a.x[q]);
    const Index all = a.m + a.n;
    std::unique_ptr<SparseLU> f;
    try {
        f = std::make_unique<SparseLU>(fromTriplets(all, all, row.data(), col.data(), value.data(), static_cast<Index>(value.size())));
    } catch (const Failure& e) {
        if (e.at < a.m || std::string(e.kind) != "singular") throw;
        throw Failure("singular", "leastSquares: nothing determines unknown " + std::to_string(e.at - a.m) + "; a dense matrix gives the shortest answer", e.at - a.m);
    }
    LeastSquares out;
    out.rank = a.n;
    out.x = Dense(a.n, b.n);
    std::vector<double> rhs(u(all)), y(u(all)), left(u(a.m)), g(u(a.n));
    const double size = std::sqrt(squares);
    for (Index c = 0; c < b.n; ++c) {
        std::fill(rhs.begin(), rhs.end(), 0.0);
        std::copy(b.col(c), b.col(c) + a.m, rhs.begin());
        f->solve(rhs.data(), y.data(), 1);
        std::copy(y.begin() + a.m, y.end(), out.x.col(c));
        multiply(a, out.x.col(c), left.data());
        for (Index i = 0; i < a.m; ++i) left[u(i)] = b(i, c) - left[u(i)];
        multiplyT(a, left.data(), g.data());
        const double e = norm2(a.m, left.data()), whole = size * norm2(a.n, out.x.col(c)) + norm2(a.m, b.col(c));
        const double slope = size > 0 && e > 0 ? norm2(a.n, g.data()) / (size * e) : 0, wrong = whole > 0 ? std::min(slope, e / whole) : 0;
        out.residuals.push_back(e);
        if (!(slope <= out.trust.residual)) out.trust.residual = slope;
        if (!(wrong <= out.trust.backwardError)) out.trust.backwardError = wrong;
    }
    out.trust.condition = f->condition();
    judge(out.trust);
    return out;
}

}  // namespace bro::linalg
