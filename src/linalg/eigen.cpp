// Eigenvalues of symmetric matrices, singular values, and the exponential.

#include "linalg/reflect.h"
#include "util/parallel.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <numeric>

namespace bro::linalg {

namespace {

void finite(const Dense& a, const char* what) {
    for (const double v : a.a)
        if (!std::isfinite(v)) throw Failure("input", std::string(what) + ": the matrix has an entry that is not a finite number");
}

/// Columns of z turned in pairs, kept until there are enough to be worth it.
class Turns {
public:
    explicit Turns(Dense* z) : z_(z) {}
    ~Turns() { flush(); }
    void add(Index i, double c, double s) {  // of columns i + 1 and i
        if (!z_) return;
        all_.push_back({i, c, s});
        if (all_.size() > 4096 && all_.size() > static_cast<size_t>(16 * z_->n)) flush();
    }
    void flush() {
        if (!z_ || all_.empty()) return;
        const Index lots = (z_->m + 127) / 128;
        const auto lot = [&](size_t k) {
            const Index from = static_cast<Index>(k) * 128, rows = std::min<Index>(128, z_->m - from);
            for (const Turn& t : all_) kernels().rotate(rows, t.c, t.s, z_->col(t.i + 1) + from, z_->col(t.i) + from);
        };
        if (static_cast<double>(all_.size()) * static_cast<double>(z_->m) > 200'000) util::parallelFor(static_cast<size_t>(lots), 1, lot);
        else for (Index k = 0; k < lots; ++k) lot(static_cast<size_t>(k));
        all_.clear();
    }

private:
    struct Turn {
        Index i;
        double c, s;
    };
    Dense* z_;
    std::vector<Turn> all_;
};

}  // namespace

void tridiagonalEigen(std::vector<double>& d, std::vector<double>& e, Dense* z) {
    const auto n = static_cast<Index>(d.size());
    e.resize(d.size(), 0);
    if (n) e[static_cast<size_t>(n - 1)] = 0;
    double *const D = d.data(), *const E = e.data();
    {
        Turns turns(z);
        for (Index l = 0; l < n; ++l) {
            for (int round = 0;; ++round) {
                Index m = l;
                while (m < n - 1 && std::fabs(E[m]) > kEps * (std::fabs(D[m]) + std::fabs(D[m + 1])) + DBL_MIN) ++m;
                if (m == l) break;
                if (round == 60) throw Failure("diverged", "eigenvalues: QL did not converge", l);
                double g = (D[l + 1] - D[l]) / (2 * E[l]), r = std::hypot(g, 1.0);
                g = D[m] - D[l] + E[l] / (g + std::copysign(r, g));
                double s = 1, c = 1, p = 0;
                Index i = m - 1;
                for (; i >= l; --i) {
                    const double f = s * E[i], b = c * E[i];
                    E[i + 1] = r = std::hypot(f, g);
                    if (r == 0) {
                        D[i + 1] -= p;
                        E[m] = 0;
                        break;
                    }
                    s = f / r, c = g / r;
                    g = D[i + 1] - p;
                    r = (D[i] - g) * s + 2 * c * b;
                    p = s * r;
                    D[i + 1] = g + p;
                    g = c * r - b;
                    turns.add(i, c, s);
                }
                if (r == 0 && i >= l) continue;
                D[l] -= p;
                E[l] = g;
                E[m] = 0;
            }
        }
    }
    std::vector<Index> order(d.size());
    std::iota(order.begin(), order.end(), Index{0});
    std::stable_sort(order.begin(), order.end(), [&](Index a, Index b) { return D[a] < D[b]; });
    const std::vector<double> from = d;
    for (size_t k = 0; k < order.size(); ++k) d[k] = from[static_cast<size_t>(order[k])];
    if (!z) return;
    Dense sorted(z->m, z->n);
    for (Index k = 0; k < n; ++k) std::copy(z->col(order[static_cast<size_t>(k)]), z->col(order[static_cast<size_t>(k)]) + z->m, sorted.col(k));
    *z = std::move(sorted);
}

// To tridiagonal form by reflections, in blocks: a block's changes to the rest of
// the matrix wait for its end, where they are one product. The matrix is kept
// whole, not as a half, so that products with it go by columns.
SymmetricEigen eigenSymmetric(const Dense& in, bool vectors) {
    if (in.m != in.n) throw Failure("input", "eigenSymmetric: the matrix is not square");
    finite(in, "eigenSymmetric");
    const Index n = in.n;
    SymmetricEigen out;
    if (!n) return out;
    Dense a = in;
    for (Index j = 0; j < n; ++j)
        for (Index i = j + 1; i < n; ++i) a(j, i) = a(i, j);
    const Dense whole = vectors ? a : Dense();
    std::vector<double> d(static_cast<size_t>(n)), e(d.size()), tau(d.size()), p(d.size()), q(d.size());
    constexpr Index kWide = 32;
    for (Index s = 0; s < n; s += kWide) {
        const Index w = std::min(kWide, n - s);
        Dense V(n, w), W(n, w);
        for (Index j = s; j < s + w; ++j) {
            const Index done = j - s, left = n - j - 1;
            double* const c = a.col(j);
            for (Index k = 0; k < done; ++k) {
                axpy(n - j, -W(j, k), V.col(k) + j, c + j);
                axpy(n - j, -V(j, k), W.col(k) + j, c + j);
            }
            d[static_cast<size_t>(j)] = c[j];
            if (!left) break;
            const double t = tau[static_cast<size_t>(j)] = reflection(left, c + j + 1);
            e[static_cast<size_t>(j)] = c[j + 1];
            double *const v = V.col(done) + j + 1, *const x = W.col(done) + j + 1;
            std::copy(c + j + 1, c + n, v);
            v[0] = 1;
            if (t == 0) continue;
            gemv(left, left, a.col(j + 1) + j + 1, n, v, x);
            gemvT(left, done, W.a.data() + j + 1, n, v, p.data());
            gemvT(left, done, V.a.data() + j + 1, n, v, q.data());
            for (Index k = 0; k < done; ++k) {
                axpy(left, -p[static_cast<size_t>(k)], V.col(k) + j + 1, x);
                axpy(left, -q[static_cast<size_t>(k)], W.col(k) + j + 1, x);
            }
            for (Index i = 0; i < left; ++i) x[i] *= t;
            axpy(left, -t / 2 * dot(left, x, v), v, x);
        }
        const Index at = s + w, rest = n - at;
        if (rest <= 0) break;
        gemm(rest, rest, w, -1, {V.a.data() + at, 1, n}, {W.a.data() + at, n, 1}, {a.col(at) + at, 1, n});
        gemm(rest, rest, w, -1, {W.a.data() + at, 1, n}, {V.a.data() + at, n, 1}, {a.col(at) + at, 1, n});
    }
    if (!vectors) {
        tridiagonalEigen(d, e, nullptr);
        out.values = std::move(d);
        return out;
    }
    out.vectors = Dense::identity(n);
    tridiagonalEigen(d, e, &out.vectors);
    if (n > 1) reflectAll(n - 1, n - 1, a.a.data() + 1, n, tau.data(), false, out.vectors.a.data() + 1, n, n);
    out.values = std::move(d);
    Dense r(n, n);
    gemm(n, n, n, 1, {whole.a.data(), 1, n}, {out.vectors.a.data(), 1, n}, {r.a.data(), 1, n});
    const double size = std::max(std::fabs(out.values.front()), std::fabs(out.values.back()));
    for (Index j = 0; j < n; ++j) {
        axpy(n, -out.values[static_cast<size_t>(j)], out.vectors.col(j), r.col(j));
        out.residual = std::max(out.residual, size > 0 ? norm2(n, r.col(j)) / size : 0);
    }
    return out;
}

// ---- singular values -------------------------------------------------------------------
//
// QR with pivoting, then the columns of R' turned in pairs until all are square to
// each other (Jacobi's method on one side). Small singular values come out as
// exactly as large ones; the pairs of a round share no column, so go to all cores.

SVD svd(const Dense& in, bool vectors) {
    finite(in, "svd");
    if (in.m < in.n) {
        Dense t(in.n, in.m);
        for (Index j = 0; j < in.n; ++j)
            for (Index i = 0; i < in.m; ++i) t(j, i) = in(i, j);
        SVD s = svd(t, vectors);
        std::swap(s.u, s.v);
        return s;
    }
    const Index m = in.m, n = in.n;
    SVD out;
    if (!n) {
        out.u = Dense(m, 0), out.v = Dense(0, 0);
        return out;
    }
    const DenseQR qr(in, true);
    Dense l(n, n), turn = vectors ? Dense::identity(n) : Dense();
    for (Index j = 0; j < n; ++j)
        for (Index i = 0; i <= j; ++i) l(j, i) = qr.f(i, j);
    const double close = kEps * (8 + std::sqrt(static_cast<double>(n)));
    const Index players = n + (n & 1), pairs = players / 2;
    std::vector<Index> seat(static_cast<size_t>(players));
    std::iota(seat.begin(), seat.end(), Index{0});
    for (int sweep = 0;; ++sweep) {
        if (sweep == 60) throw Failure("diverged", "svd: the singular values did not converge");
        std::atomic<bool> turned{false};
        for (Index round = 0; round < players - 1; ++round) {
            const auto pair = [&](size_t k) {
                Index p = seat[k], q = seat[static_cast<size_t>(players) - 1 - k];
                if (p > q) std::swap(p, q);
                if (q >= n) return;
                double *const x = l.col(p), *const y = l.col(q);
                const double xx = dot(n, x, x), yy = dot(n, y, y), xy = dot(n, x, y);
                if (!(std::fabs(xy) > close * std::sqrt(xx) * std::sqrt(yy)) || std::fabs(xy) < DBL_MIN) return;
                turned.store(true, std::memory_order_relaxed);
                const double z = (yy - xx) / (2 * xy), t = std::copysign(1.0, z) / (std::fabs(z) + std::hypot(1.0, z)), c = 1 / std::hypot(1.0, t), s = -c * t;
                kernels().rotate(n, c, s, x, y);
                if (vectors) kernels().rotate(n, c, s, turn.col(p), turn.col(q));
            };
            if (static_cast<double>(pairs) * static_cast<double>(n) > 10'000) util::parallelFor(static_cast<size_t>(pairs), 4, pair);
            else for (Index k = 0; k < pairs; ++k) pair(static_cast<size_t>(k));
            std::rotate(seat.begin() + 1, seat.begin() + 2, seat.end());  // the first stays, the rest move on
        }
        if (!turned.load()) break;
    }
    std::vector<double> size(static_cast<size_t>(n));
    for (Index j = 0; j < n; ++j) size[static_cast<size_t>(j)] = norm2(n, l.col(j));
    std::vector<Index> order(size.size());
    std::iota(order.begin(), order.end(), Index{0});
    std::stable_sort(order.begin(), order.end(), [&](Index a, Index b) { return size[static_cast<size_t>(a)] > size[static_cast<size_t>(b)]; });
    for (const Index j : order) out.s.push_back(size[static_cast<size_t>(j)]);
    if (!vectors) return out;

    // A P = Q R and R' = L turn', so A = (Q turn) S (P L / S)'.
    out.u = Dense(m, n), out.v = Dense(n, n);
    std::vector<double> x(static_cast<size_t>(n));
    Index axis = 0;
    for (Index k = 0; k < n; ++k) {
        const Index j = order[static_cast<size_t>(k)];
        std::copy(turn.col(j), turn.col(j) + n, out.u.col(k));
        const double s = out.s[static_cast<size_t>(k)];
        if (s > DBL_MIN) {
            for (Index i = 0; i < n; ++i) x[static_cast<size_t>(i)] = l(i, j) / s;
        } else {  // any direction that is square to those there are
            for (double left = 0; left < 0.5 / std::sqrt(static_cast<double>(n)) && axis < n; ++axis) {
                std::fill(x.begin(), x.end(), 0.0);
                x[static_cast<size_t>(axis)] = 1;
                for (int again = 0; again < 2; ++again)
                    for (Index b = 0; b < k; ++b) {
                        double t = 0;
                        for (Index i = 0; i < n; ++i) t += x[static_cast<size_t>(i)] * out.v(qr.order[static_cast<size_t>(i)], b);
                        for (Index i = 0; i < n; ++i) x[static_cast<size_t>(i)] -= t * out.v(qr.order[static_cast<size_t>(i)], b);
                    }
                left = norm2(n, x.data());
                if (left > 0) for (double& v : x) v /= left;
            }
        }
        for (Index i = 0; i < n; ++i) out.v(qr.order[static_cast<size_t>(i)], k) = x[static_cast<size_t>(i)];
    }
    qr.applyQ(out.u.a.data(), n);
    Dense us = out.u, r = in;
    for (Index j = 0; j < n; ++j)
        for (Index i = 0; i < m; ++i) us(i, j) *= out.s[static_cast<size_t>(j)];
    gemm(m, n, n, -1, {us.a.data(), 1, m}, {out.v.a.data(), n, 1}, {r.a.data(), 1, m});
    const double all = norm2(m * n, in.a.data());
    out.residual = all > 0 ? norm2(m * n, r.a.data()) / all : 0;
    return out;
}

// ---- the exponential --------------------------------------------------------------------

Dense expm(const Dense& in) {
    if (in.m != in.n) throw Failure("input", "expm: the matrix is not square");
    finite(in, "expm");
    const Index n = in.n;
    const double size = norm1(in);
    if (!std::isfinite(size)) throw Failure("input", "expm: the matrix is too large");
    const int halvings = size > 5.371920351148152 ? static_cast<int>(std::ceil(std::log2(size / 5.371920351148152))) : 0;
    if (halvings > 1000) throw Failure("input", "expm: the matrix is too large");
    Dense a = in;
    for (double& v : a.a) v = std::ldexp(v, -halvings);
    const auto times = [n](const Dense& x, const Dense& y) {
        Dense z(n, n);
        gemm(n, n, n, 1, {x.a.data(), 1, n}, {y.a.data(), 1, n}, {z.a.data(), 1, n});
        return z;
    };
    static constexpr double b[14] = {64764752532480000., 32382376266240000., 7771770303897600., 1187353796428800., 129060195264000., 10559470521600.,
                                     670442572800., 33522128640., 1323241920., 40840800., 960960., 16380., 182., 1.};
    const Dense a2 = times(a, a), a4 = times(a2, a2), a6 = times(a4, a2);
    const auto mix = [&](double w6, double w4, double w2, double w0) {
        Dense z(n, n);
        for (size_t i = 0; i < z.a.size(); ++i) z.a[i] = w6 * a6.a[i] + w4 * a4.a[i] + w2 * a2.a[i];
        for (Index i = 0; i < n; ++i) z(i, i) += w0;
        return z;
    };
    const auto plus = [](Dense x, const Dense& y) {
        for (size_t i = 0; i < x.a.size(); ++i) x.a[i] += y.a[i];
        return x;
    };
    const Dense u = times(a, plus(times(a6, mix(b[13], b[11], b[9], 0)), mix(b[7], b[5], b[3], b[1])));
    const Dense v = plus(times(a6, mix(b[12], b[10], b[8], 0)), mix(b[6], b[4], b[2], b[0]));
    Dense top = plus(v, u), under = v;
    for (size_t i = 0; i < under.a.size(); ++i) under.a[i] -= u.a[i];
    std::vector<Index> pivot(static_cast<size_t>(n));
    if (luInPlace(n, n, under.a.data(), n, pivot.data()) >= 0) throw Failure("singular", "expm: the fraction cannot be formed");
    for (Index j = 0; j < n; ++j)
        for (Index k = 0; k < n; ++k) std::swap(top(k, j), top(pivot[static_cast<size_t>(k)], j));
    trsm(true, true, n, n, {under.a.data(), 1, n}, {top.a.data(), 1, n});
    trsm(false, false, n, n, {under.a.data(), 1, n}, {top.a.data(), 1, n});
    for (int k = 0; k < halvings; ++k) top = times(top, top);
    for (const double w : top.a)
        if (!std::isfinite(w)) throw Failure("diverged", "expm: the result is larger than a number can be");
    return top;
}

}  // namespace bro::linalg
