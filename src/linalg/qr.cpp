// Householder's reflections, QR with and without pivoting, and least squares.

#include "linalg/reflect.h"
#include "util/parallel.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace bro::linalg {

namespace {
constexpr Index kBlock = 32;
}

double reflection(Index n, double* x) {
    if (n < 2) return 0;
    const double rest = norm2(n - 1, x + 1);
    if (rest == 0) return 0;
    const double beta = -std::copysign(std::hypot(x[0], rest), x[0]), tau = (beta - x[0]) / beta, d = x[0] - beta;
    for (Index i = 1; i < n; ++i) x[i] /= d;
    x[0] = beta;
    return tau;
}

void reflectOne(Index m, Index k, const double* v, double tau, double* c, Index ldc) {
    if (tau == 0) return;
    const auto one = [&](size_t j) {
        double* x = c + static_cast<Index>(j) * ldc;
        const double w = tau * (x[0] + dot(m - 1, v + 1, x + 1));
        x[0] -= w;
        axpy(m - 1, -w, v + 1, x + 1);
    };
    if (static_cast<double>(m) * static_cast<double>(k) > 100'000) util::parallelFor(static_cast<size_t>(k), 8, one);
    else for (Index j = 0; j < k; ++j) one(static_cast<size_t>(j));
}

void reflectAll(Index m, Index count, const double* v, Index ldv, const double* tau, bool transposed, double* b, Index ldb, Index k) {
    if (k < 4 || count < 4) {
        for (Index q = 0; q < count; ++q) {
            const Index i = transposed ? q : count - 1 - q;
            reflectOne(m - i, k, v + i + i * ldv, tau[i], b + i, ldb);
        }
        return;
    }
    const Index blocks = (count + kBlock - 1) / kBlock;
    for (Index q = 0; q < blocks; ++q) {
        // I - V T V', T upper triangular.
        const Index from = (transposed ? q : blocks - 1 - q) * kBlock, w = std::min(kBlock, count - from), rows = m - from;
        Dense V(rows, w), T(w, w), S(w, k), TS(w, k);
        for (Index j = 0; j < w; ++j) {
            const double* c = v + from + (from + j) * ldv;
            V(j, j) = 1;
            std::copy(c + j + 1, c + rows, V.col(j) + j + 1);
        }
        for (Index j = 0; j < w; ++j) {
            const double t = tau[from + j];
            T(j, j) = t;
            double z[kBlock];
            for (Index i = 0; i < j; ++i) z[i] = dot(rows - j, V.col(i) + j, V.col(j) + j);
            for (Index i = 0; i < j; ++i) {
                double s = 0;
                for (Index p = i; p < j; ++p) s += T(i, p) * z[p];
                T(i, j) = -t * s;
            }
        }
        double* const to = b + from;
        gemm(w, k, rows, 1, {V.a.data(), rows, 1}, {to, 1, ldb}, {S.a.data(), 1, w});
        const In t{T.a.data(), 1, w};
        gemm(w, k, w, 1, transposed ? t.t() : t, {S.a.data(), 1, w}, {TS.a.data(), 1, w});
        gemm(rows, k, w, -1, {V.a.data(), 1, rows}, {TS.a.data(), 1, w}, {to, 1, ldb});
    }
}

DenseQR::DenseQR(Dense matrix, bool pivoting) : m(matrix.m), n(matrix.n), rank(0), f(std::move(matrix)) {
    for (const double v : f.a)
        if (!std::isfinite(v)) throw Failure("input", "qr: the matrix has an entry that is not a finite number");
    const Index k = std::min(m, n);
    tau.assign(static_cast<size_t>(k), 0);
    order.resize(static_cast<size_t>(n));
    std::iota(order.begin(), order.end(), Index{0});
    if (!pivoting) {
        for (Index s = 0; s < k; s += kBlock) {
            const Index w = std::min(kBlock, k - s);
            for (Index j = s; j < s + w; ++j) {
                tau[static_cast<size_t>(j)] = reflection(m - j, f.col(j) + j);
                reflectOne(m - j, s + w - j - 1, f.col(j) + j, tau[static_cast<size_t>(j)], f.col(j + 1) + j, m);
            }
            if (s + w < n) reflectAll(m - s, w, f.col(s) + s, m, tau.data() + s, true, f.col(s + w) + s, m, n - s - w);
        }
    } else {
        std::vector<double> left(static_cast<size_t>(n)), whole;
        for (Index j = 0; j < n; ++j) left[static_cast<size_t>(j)] = norm2(m, f.col(j));
        whole = left;
        for (Index j = 0; j < k; ++j) {
            const Index p = std::max_element(left.begin() + j, left.end()) - left.begin();
            if (p != j) {
                std::swap_ranges(f.col(j), f.col(j) + m, f.col(p));
                std::swap(order[static_cast<size_t>(j)], order[static_cast<size_t>(p)]);
                left[static_cast<size_t>(p)] = left[static_cast<size_t>(j)], whole[static_cast<size_t>(p)] = whole[static_cast<size_t>(j)];
            }
            const double t = tau[static_cast<size_t>(j)] = reflection(m - j, f.col(j) + j);
            reflectOne(m - j, n - j - 1, f.col(j) + j, t, f.col(j + 1) + j, m);
            // What is left of each column, by taking away; measured anew when little is.
            for (Index q = j + 1; q < n; ++q) {
                double &l = left[static_cast<size_t>(q)], &w = whole[static_cast<size_t>(q)];
                if (l == 0) continue;
                const double r = f(j, q) / l, keep = std::max(0.0, 1 - r * r);
                if (keep * (l / w) * (l / w) > 1e-8) l *= std::sqrt(keep);
                else l = w = norm2(m - j - 1, f.col(q) + j + 1);
            }
        }
    }
    double most = 0;
    for (Index j = 0; j < k; ++j) most = std::max(most, std::fabs(f(j, j)));
    const double limit = most * kEps * static_cast<double>(std::max(m, n));
    while (rank < k && std::fabs(f(rank, rank)) > limit) ++rank;
}

void DenseQR::applyQ(double* b, Index k) const { reflectAll(m, std::min(m, n), f.a.data(), m, tau.data(), false, b, m, k); }
void DenseQR::applyQt(double* b, Index k) const { reflectAll(m, std::min(m, n), f.a.data(), m, tau.data(), true, b, m, k); }

Dense DenseQR::q() const {
    const Index k = std::min(m, n);
    Dense out(m, k);
    for (Index i = 0; i < k; ++i) out(i, i) = 1;
    applyQ(out.a.data(), k);
    return out;
}
Dense DenseQR::r() const {
    const Index k = std::min(m, n);
    Dense out(k, n);
    for (Index j = 0; j < n; ++j) std::copy(f.col(j), f.col(j) + std::min(k, j + 1), out.col(j));
    return out;
}

LeastSquares leastSquares(const Dense& a, const Dense& b, double tolerance) {
    if (a.m != b.m) throw Failure("input", "leastSquares: the matrix has " + std::to_string(a.m) + " rows and the right side " + std::to_string(b.m));
    const DenseQR qr(a, true);
    LeastSquares out;
    Index r = qr.rank;
    if (tolerance >= 0) {
        r = 0;
        while (r < std::min(a.m, a.n) && std::fabs(qr.f(r, r)) > tolerance * std::fabs(qr.f(0, 0))) ++r;
    }
    out.rank = r;
    const Index n = a.n, m = a.m, k = b.n;
    out.x = Dense(n, k);
    out.residuals.assign(static_cast<size_t>(k), 0);
    Dense c = b;
    qr.applyQt(c.a.data(), k);
    Dense y(n, k);
    for (Index j = 0; j < k; ++j) std::copy(c.col(j), c.col(j) + r, y.col(j));
    if (r == n) {
        trsm(false, false, r, k, {qr.f.a.data(), 1, m}, {y.a.data(), 1, n});
    } else if (r > 0) {  // the shortest: [R11 R12]' = Z S, then y = Z S'^-1 c
        Dense wide(n, r);
        for (Index i = 0; i < r; ++i)
            for (Index j = i; j < n; ++j) wide(j, i) = qr.f(i, j);
        const DenseQR z(std::move(wide), false);
        trsm(true, false, r, k, {z.f.a.data(), n, 1}, {y.a.data(), 1, n});
        z.applyQ(y.a.data(), k);
    }
    for (Index j = 0; j < k; ++j)
        for (Index i = 0; i < n; ++i) out.x(qr.order[static_cast<size_t>(i)], j) = y(i, j);

    Dense left = b;
    gemm(m, k, n, -1, {a.a.data(), 1, m}, {out.x.a.data(), 1, n}, {left.a.data(), 1, m});
    const double size = norm2(m * n, a.a.data());
    std::vector<double> g(static_cast<size_t>(n));
    for (Index j = 0; j < k; ++j) {
        const double e = out.residuals[static_cast<size_t>(j)] = norm2(m, left.col(j)), whole = size * norm2(n, out.x.col(j)) + norm2(m, b.col(j));
        gemvT(m, n, a.a.data(), m, left.col(j), g.data());
        const double slope = size > 0 && e > 0 ? norm2(n, g.data()) / (size * e) : 0;
        // Either it is a least, or the equations are as good as met.
        const double wrong = whole > 0 ? std::min(slope, e / whole) : 0;
        if (!(slope <= out.trust.residual)) out.trust.residual = slope;
        if (!(wrong <= out.trust.backwardError)) out.trust.backwardError = wrong;
    }
    if (r > 0) {
        Dense R(r, r);
        for (Index j = 0; j < r; ++j) std::copy(qr.f.col(j), qr.f.col(j) + j + 1, R.col(j));
        out.trust.condition = norm1(R) * inverseNorm1(r, [&](double* v) { trsm(false, false, r, 1, {R.a.data(), 1, r}, {v, 1, r}); }, [&](double* v) { trsm(true, false, r, 1, {R.a.data(), r, 1}, {v, 1, r}); });
    }
    judge(out.trust);
    return out;
}

}  // namespace bro::linalg
