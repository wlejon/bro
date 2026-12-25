// What makes iterative methods quick: the diagonal, incomplete factors without
// fill, and algebraic multigrid by smoothed aggregation (Vanek, Mandel, Brezina).

#include "linalg/sparse.h"
#include "util/parallel.h"

#include <algorithm>
#include <cmath>

namespace bro::linalg {

namespace {

size_t u(int64_t v) { return static_cast<size_t>(v); }

std::vector<double> diagonal(const Csc& a, const char* what) {
    std::vector<double> d(u(a.n), 0.0);
    for (Index j = 0; j < a.n; ++j) {
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q)
            if (a.i[q] == j) d[u(j)] = a.x[q];
        if (d[u(j)] == 0 || !std::isfinite(d[u(j)])) throw Failure("singular", std::string(what) + ": entry " + std::to_string(j) + " of the diagonal is zero", j);
    }
    return d;
}

class Jacobi : public Preconditioner {
public:
    explicit Jacobi(const Csc& a) : d_(diagonal(a, "jacobi")) {
        n = a.n;
        for (double& v : d_) v = 1 / v;
    }
    const char* name() const override { return "jacobi"; }
    void apply(const double* r, double* z) const override {
        for (Index i = 0; i < n; ++i) z[i] = r[i] * d_[u(i)];
    }

private:
    std::vector<double> d_;
};

/// A = L U on A's own pattern. Held by rows.
class Ilu : public Preconditioner {
public:
    explicit Ilu(const Csc& a) : rows_(transpose(a)), at_(u(a.n), -1) {
        n = a.n;
        std::vector<int32_t> where(u(n), -1);
        for (Index i = 0; i < n; ++i) {
            const int32_t from = rows_.p[u(i)], to = rows_.p[u(i) + 1];
            for (int32_t q = from; q < to; ++q) where[u(rows_.i[u(q)])] = q;
            for (int32_t q = from; q < to && rows_.i[u(q)] < i; ++q) {
                const auto k = u(rows_.i[u(q)]);
                const double l = rows_.x[u(q)] /= rows_.x[u(at_[k])];
                for (int32_t r = at_[k] + 1; r < rows_.p[k + 1]; ++r)
                    if (const int32_t w = where[u(rows_.i[u(r)])]; w >= 0) rows_.x[u(w)] -= l * rows_.x[u(r)];
            }
            at_[u(i)] = where[u(i)];
            for (int32_t q = from; q < to; ++q) where[u(rows_.i[u(q)])] = -1;
            if (at_[u(i)] < 0 || rows_.x[u(at_[u(i)])] == 0 || !std::isfinite(rows_.x[u(at_[u(i)])]))
                throw Failure("singular", "ilu: there is no pivot in row " + std::to_string(i) + "; a complete 'lu' exchanges rows", i);
        }
    }
    const char* name() const override { return "ilu"; }
    void apply(const double* r, double* z) const override {
        for (Index i = 0; i < n; ++i) {
            double s = r[i];
            for (int32_t q = rows_.p[u(i)]; q < at_[u(i)]; ++q) s -= rows_.x[u(q)] * z[rows_.i[u(q)]];
            z[i] = s;
        }
        for (Index i = n - 1; i >= 0; --i) {
            double s = z[i];
            for (int32_t q = at_[u(i)] + 1; q < rows_.p[u(i) + 1]; ++q) s -= rows_.x[u(q)] * z[rows_.i[u(q)]];
            z[i] = s / rows_.x[u(at_[u(i)])];
        }
    }

private:
    Sparse rows_;
    std::vector<int32_t> at_;  // each row's diagonal
};

/// A = L L' on the pattern of A's lower half. Where that breaks down the diagonal is
/// made a little larger, and more so until it does not.
class Ic : public Preconditioner {
public:
    explicit Ic(const Csc& a) {
        const Sparse whole = wholeSymmetric(a, "ic");
        n = a.n;
        const std::vector<double> d = diagonal(whole, "ic");
        p_.push_back(0);
        for (Index i = 0; i < n; ++i) {  // whole's column i is its row i
            for (int32_t q = whole.p[u(i)]; q < whole.p[u(i) + 1]; ++q)
                if (whole.i[u(q)] <= i) i_.push_back(whole.i[u(q)]), x0_.push_back(whole.x[u(q)]);
            p_.push_back(static_cast<int64_t>(i_.size()));
        }
        for (double shift = 0; !factor(d, shift); shift = shift == 0 ? 1e-3 : shift * 4)
            if (shift > 10) throw Failure("indefinite", "ic: the matrix has no incomplete Cholesky factor; it is not positive definite");
        x0_ = {};
    }
    const char* name() const override { return "ic"; }
    void apply(const double* r, double* z) const override {
        for (Index i = 0; i < n; ++i) {
            const int64_t e = p_[u(i) + 1] - 1;
            double s = r[i];
            for (int64_t q = p_[u(i)]; q < e; ++q) s -= x_[u(q)] * z[i_[u(q)]];
            z[i] = s / x_[u(e)];
        }
        for (Index i = n - 1; i >= 0; --i) {
            const int64_t e = p_[u(i) + 1] - 1;
            const double v = z[i] /= x_[u(e)];
            for (int64_t q = p_[u(i)]; q < e; ++q) z[i_[u(q)]] -= x_[u(q)] * v;
        }
    }

private:
    bool factor(const std::vector<double>& d, double shift) {
        x_ = x0_;
        for (Index i = 0; i < n; ++i) {
            const int64_t from = p_[u(i)], e = p_[u(i) + 1] - 1;
            double left = x_[u(e)] + shift * d[u(i)];
            for (int64_t q = from; q < e; ++q) {
                const auto k = u(i_[u(q)]);
                double s = x_[u(q)];
                for (int64_t a = from, b = p_[k]; a < q && b < p_[k + 1] - 1;) {
                    const int32_t ca = i_[u(a)], cb = i_[u(b)];
                    if (ca == cb) s -= x_[u(a)] * x_[u(b)];
                    a += ca <= cb, b += cb <= ca;
                }
                const double v = x_[u(q)] = s / x_[u(p_[k + 1] - 1)];
                left -= v * v;
            }
            if (!(left > 1e-12 * std::fabs(d[u(i)]))) return false;
            x_[u(e)] = std::sqrt(left);
        }
        return true;
    }
    std::vector<int64_t> p_;
    std::vector<int32_t> i_;   // by rows, the diagonal last
    std::vector<double> x0_, x_;
};

class Amg : public Preconditioner {
public:
    explicit Amg(const Csc& a) {
        n = a.n;
        Sparse next = wholeSymmetric(a, "amg");
        double strong = 0.08;
        for (int depth = 0; depth < 25; ++depth, strong /= 2) {
            Level l;
            l.a = std::move(next);
            l.d = diagonal(l.a, "amg");
            for (Index j = 0; j < l.a.n; ++j) {
                if (l.d[u(j)] < 0) throw Failure("indefinite", "amg: the diagonal has negative entries; the matrix is not positive definite", j);
                l.d[u(j)] = 1 / l.d[u(j)];
            }
            const bool small = l.a.n <= 400;
            if (!small && coarsen(l, strong)) {
                next = product(l.r, product(l.a, l.p));
                levels_.push_back(std::move(l));
                continue;
            }
            if (small) solveAtBottom(l.a);
            levels_.push_back(std::move(l));
            break;
        }
    }
    const char* name() const override { return "amg"; }
    void apply(const double* r, double* z) const override { cycle(0, r, z); }

private:
    struct Level {
        Sparse a, p, r;         // p' is r
        std::vector<double> d;  // the diagonal's inverse
        double omega = 2.0 / 3;
    };

    void solveAtBottom(const Sparse& a) {
        try {
            bottom_ = std::make_unique<SparseCholesky>(a);
        } catch (const Failure&) {  // singular (nothing holds the solution's level): held a little
            Sparse b = a;
            double most = 0;
            for (const double v : b.x) most = std::max(most, std::fabs(v));
            for (Index j = 0; j < b.n; ++j)
                for (int32_t q = b.p[u(j)]; q < b.p[u(j) + 1]; ++q)
                    if (b.i[u(q)] == j) b.x[u(q)] += 1e-8 * most;
            bottom_ = std::make_unique<SparseCholesky>(std::move(b));  // or it is indefinite, and says so
        }
    }

    static bool coarsen(Level& l, double strong) {
        const Sparse& a = l.a;
        const auto n = static_cast<int32_t>(a.n);
        const auto tied = [&](int32_t i, int32_t q) {
            const int32_t j = a.i[u(q)];
            return j != i && a.x[u(q)] * a.x[u(q)] * l.d[u(i)] * l.d[u(j)] > strong * strong;
        };
        std::vector<int32_t> group(u(n), -1);
        std::vector<uint8_t> alone(u(n), 1);
        int32_t count = 0;
        for (int32_t i = 0; i < n; ++i) {  // a point none of whose neighbours is taken, with them all
            bool free = group[u(i)] < 0;
            for (int32_t q = a.p[u(i)]; q < a.p[u(i) + 1]; ++q)
                if (tied(i, q)) alone[u(i)] = 0, free = free && group[u(a.i[u(q)])] < 0;
            if (!free || alone[u(i)]) continue;
            group[u(i)] = count;
            for (int32_t q = a.p[u(i)]; q < a.p[u(i) + 1]; ++q)
                if (tied(i, q)) group[u(a.i[u(q)])] = count;
            ++count;
        }
        const std::vector<int32_t> first = group;
        for (int32_t i = 0; i < n; ++i) {  // the rest to the group they are tied to most
            if (group[u(i)] >= 0) continue;
            double most = 0;
            for (int32_t q = a.p[u(i)]; q < a.p[u(i) + 1]; ++q)
                if (const auto j = u(a.i[u(q)]); tied(i, q) && first[j] >= 0 && std::fabs(a.x[u(q)]) > most) most = std::fabs(a.x[u(q)]), group[u(i)] = first[j];
        }
        for (int32_t i = 0; i < n; ++i) {
            if (group[u(i)] >= 0 || alone[u(i)]) continue;
            group[u(i)] = count;
            for (int32_t q = a.p[u(i)]; q < a.p[u(i) + 1]; ++q)
                if (tied(i, q) && group[u(a.i[u(q)])] < 0) group[u(a.i[u(q)])] = count;
            ++count;
        }
        if (count == 0 || count > 0.8 * n) return false;

        // Each group's constant, smoothed by one step of Jacobi.
        std::vector<int32_t> row, size(u(count), 0);
        for (const int32_t g : group)
            if (g >= 0) ++size[u(g)];
        std::vector<int32_t> col;
        std::vector<double> value;
        for (int32_t i = 0; i < n; ++i)
            if (group[u(i)] >= 0) row.push_back(i), col.push_back(group[u(i)]), value.push_back(1 / std::sqrt(size[u(group[u(i)])]));
        const Sparse plain = fromTriplets(n, count, row.data(), col.data(), value.data(), static_cast<Index>(row.size()));
        l.omega = 4 / (3 * radius(l));
        Sparse change = product(a, plain);
        for (size_t q = 0; q < change.x.size(); ++q) change.x[q] *= l.d[u(change.i[q])];
        l.p = add(plain, change, -l.omega);
        l.r = transpose(l.p);
        return true;
    }

    /// The largest eigenvalue of D^-1 A, about, from above.
    static double radius(const Level& l) {
        const Index n = l.a.n;
        std::vector<double> x(u(n)), y(u(n));
        uint64_t seed = 88172645463325252ull;
        for (double& v : x) seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17, v = static_cast<double>(seed >> 11) * 0x1p-53 - 0.5;
        double found = 1;
        for (int k = 0; k < 15; ++k) {
            multiplyT(l.a, x.data(), y.data());
            for (size_t i = 0; i < y.size(); ++i) y[i] *= l.d[i];
            const double a = norm2(n, x.data()), b = norm2(n, y.data());
            if (!(a > 0) || !(b > 0)) break;
            found = b / a;
            for (size_t i = 0; i < y.size(); ++i) x[i] = y[i] / b;
        }
        return 1.1 * found;
    }

    /// x += omega D^-1 (b - A x)
    static void smooth(const Level& l, const double* b, double* x, std::vector<double>& t) {
        multiplyT(l.a, x, t.data());
        for (size_t i = 0; i < t.size(); ++i) x[i] += l.omega * l.d[i] * (b[i] - t[i]);
    }

    void cycle(size_t at, const double* b, double* x) const {
        const Level& l = levels_[at];
        const Index size = l.a.n;
        if (at + 1 == levels_.size() && bottom_) {
            std::copy(b, b + size, x);
            bottom_->apply(x);
            return;
        }
        std::vector<double> t(u(size));
        for (Index i = 0; i < size; ++i) x[i] = l.omega * l.d[u(i)] * b[i];
        smooth(l, b, x, t);
        if (at + 1 < levels_.size()) {
            multiplyT(l.a, x, t.data());
            for (Index i = 0; i < size; ++i) t[u(i)] = b[i] - t[u(i)];
            std::vector<double> down(u(l.p.n)), up(u(l.p.n));
            multiplyT(l.p, t.data(), down.data());
            cycle(at + 1, down.data(), up.data());
            multiplyT(l.r, up.data(), t.data());
            for (Index i = 0; i < size; ++i) x[i] += t[u(i)];
        }
        smooth(l, b, x, t);
        smooth(l, b, x, t);
    }

    std::vector<Level> levels_;
    std::unique_ptr<SparseCholesky> bottom_;
};

}  // namespace

std::shared_ptr<Preconditioner> makePreconditioner(const std::string& kind, const Csc& a) {
    if (a.m != a.n) throw Failure("input", kind + ": the matrix is not square");
    if (kind == "jacobi") return std::make_shared<Jacobi>(a);
    if (kind == "ilu") return std::make_shared<Ilu>(a);
    if (kind == "ic") return std::make_shared<Ic>(a);
    if (kind == "amg") return std::make_shared<Amg>(a);
    throw Failure("input", "there is no preconditioner '" + kind + "': 'jacobi', 'ilu', 'ic', 'amg'");
}

}  // namespace bro::linalg
