// Products and triangular systems. The large product packs both sides into the
// order the tile reads them in, and hands out blocks of tiles to the cores.

#include "linalg/dense.h"
#include "util/parallel.h"

#include <algorithm>
#include <cmath>

namespace bro::linalg {

namespace {

constexpr Index kDeep = 256;                // of the inner dimension at a time
constexpr double kWorthThreads = 400'000;   // multiplications

double* scratch(std::vector<double>& v, Index n) {
    if (v.size() < static_cast<size_t>(n)) v.resize(static_cast<size_t>(n));
    return v.data();
}

void each(bool threads, Index n, const std::function<void(size_t)>& fn) {
    if (threads && n > 1) return util::parallelFor(static_cast<size_t>(n), 1, fn);
    for (Index i = 0; i < n; ++i) fn(static_cast<size_t>(i));
}

void small(Index m, Index n, Index k, double alpha, In a, In b, Out c) {
    for (Index j = 0; j < n; ++j) {
        double* to = c.a + j * c.cs;
        if (a.rs == 1) {
            for (Index p = 0; p < k; ++p)
                if (const double w = alpha * b.a[p * b.rs + j * b.cs]; w != 0) axpy(m, w, a.a + p * a.cs, to);
        } else {
            for (Index i = 0; i < m; ++i) {
                const double *x = a.a + i * a.rs, *y = b.a + j * b.cs;
                double s = 0;
                if (a.cs == 1 && b.rs == 1) s = dot(k, x, y);
                else for (Index p = 0; p < k; ++p) s += x[p * a.cs] * y[p * b.rs];
                to[i] += alpha * s;
            }
        }
    }
}

}  // namespace

void gemm(Index m, Index n, Index k, double alpha, In a, In b, Out c, bool lower) {
    if (m <= 0 || n <= 0 || k <= 0 || alpha == 0) return;
    if (c.rs != 1) return gemm(n, m, k, alpha, b.t(), a.t(), c.t(), false);
    const double work = static_cast<double>(m) * static_cast<double>(n) * static_cast<double>(k);
    if (work < 1500 || k < 3) return small(m, n, k, alpha, a, b, c);

    const Kernels& K = kernels();
    const Index mr = K.mr, nr = K.nr, tall = mr * 256, wide = nr * 512, rows = mr * 8, cols = nr * 16;
    const bool threads = work > kWorthThreads;
    static thread_local std::vector<double> keepA, keepB;
    for (Index j0 = 0; j0 < n; j0 += wide) {
        const Index jn = std::min(wide, n - j0), jt = (jn + nr - 1) / nr;
        for (Index p0 = 0; p0 < k; p0 += kDeep) {
            const Index pn = std::min(kDeep, k - p0);
            double* const B = scratch(keepB, jt * nr * pn);
            each(threads && jt > 8, (jt + 7) / 8, [&](size_t lot) {
                for (Index t = static_cast<Index>(lot) * 8; t < std::min(jt, static_cast<Index>(lot) * 8 + 8); ++t) {
                    double* to = B + t * nr * pn;
                    const Index have = std::min(nr, jn - t * nr);
                    const double* from = b.a + p0 * b.rs + (j0 + t * nr) * b.cs;
                    for (Index p = 0; p < pn; ++p, to += nr) {
                        for (Index j = 0; j < have; ++j) to[j] = alpha * from[p * b.rs + j * b.cs];
                        for (Index j = have; j < nr; ++j) to[j] = 0;
                    }
                }
            });
            for (Index i0 = 0; i0 < m; i0 += tall) {
                const Index in = std::min(tall, m - i0), it = (in + mr - 1) / mr, blocks = (in + rows - 1) / rows, strips = (jn + cols - 1) / cols;
                double* const A = scratch(keepA, it * mr * pn);
                each(threads && blocks > 1, blocks, [&](size_t lot) {
                    for (Index t = static_cast<Index>(lot) * 8; t < std::min(it, static_cast<Index>(lot) * 8 + 8); ++t) {
                        double* to = A + t * mr * pn;
                        const Index have = std::min(mr, in - t * mr);
                        const double* from = a.a + (i0 + t * mr) * a.rs + p0 * a.cs;
                        for (Index p = 0; p < pn; ++p, to += mr) {
                            for (Index i = 0; i < have; ++i) to[i] = from[i * a.rs + p * a.cs];
                            for (Index i = have; i < mr; ++i) to[i] = 0;
                        }
                    }
                });
                each(threads, blocks * strips, [&](size_t lot) {
                    const Index i1 = static_cast<Index>(lot) % blocks * 8, j1 = static_cast<Index>(lot) / blocks * 16;
                    double part[64];
                    for (Index tj = j1; tj < std::min(jt, j1 + 16); ++tj) {
                        const Index j = tj * nr, width = std::min(nr, jn - j);
                        for (Index ti = i1; ti < std::min(it, i1 + 8); ++ti) {
                            const Index i = ti * mr, height = std::min(mr, in - i);
                            if (lower && i0 + i + height <= j0 + j) continue;
                            double* to = c.a + (i0 + i) + (j0 + j) * c.cs;
                            const double *pa = A + ti * mr * pn, *pb = B + tj * nr * pn;
                            if (height == mr && width == nr) {
                                K.tile(pn, pa, pb, to, c.cs);
                                continue;
                            }
                            std::fill(part, part + mr * nr, 0.0);
                            K.tile(pn, pa, pb, part, mr);
                            for (Index v = 0; v < width; ++v)
                                for (Index u = 0; u < height; ++u) to[u + v * c.cs] += part[u + v * mr];
                        }
                    }
                });
            }
        }
    }
}

void trsm(bool lower, bool unit, Index n, Index k, In t, Out b) {
    if (n <= 0 || k <= 0) return;
    if (n > 32) {
        const Index h = n / 2, r = n - h;
        const In t22{t.a + h * (t.rs + t.cs), t.rs, t.cs};
        const Out b2{b.a + h * b.rs, b.rs, b.cs};
        if (lower) {
            trsm(true, unit, h, k, t, b);
            gemm(r, k, h, -1, {t.a + h * t.rs, t.rs, t.cs}, b, b2);
            trsm(true, unit, r, k, t22, b2);
        } else {
            trsm(false, unit, r, k, t22, b2);
            gemm(h, k, r, -1, {t.a + h * t.cs, t.rs, t.cs}, b2, b);
            trsm(false, unit, h, k, t, b);
        }
        return;
    }
    const auto at = [&](Index i, Index j) { return t.a[i * t.rs + j * t.cs]; };
    if (b.rs != 1) {  // b's rows are together: whole rows at a time, some columns to a core
        const Index lots = static_cast<double>(n) * static_cast<double>(n) * static_cast<double>(k) > kWorthThreads ? (k + 255) / 256 : 1;
        each(lots > 1, lots, [&](size_t lot) {
            const Index from = static_cast<Index>(lot) * (lots > 1 ? 256 : 0), width = lots > 1 ? std::min<Index>(256, k - from) : k;
            for (Index q = 0; q < n; ++q) {
                const Index i = lower ? q : n - 1 - q;
                double* row = b.a + i * b.rs + from;
                for (Index j = lower ? 0 : i + 1; j < (lower ? i : n); ++j)
                    if (const double w = at(i, j); w != 0) axpy(width, -w, b.a + j * b.rs + from, row);
                if (!unit)
                    for (Index c = 0; c < width; ++c) row[c] /= at(i, i);
            }
        });
        return;
    }
    const Index lots = static_cast<double>(n) * static_cast<double>(n) * static_cast<double>(k) > kWorthThreads ? (k + 31) / 32 : 1;
    each(lots > 1, lots, [&](size_t lot) {
        const Index from = lots > 1 ? static_cast<Index>(lot) * 32 : 0, to = lots > 1 ? std::min(k, from + 32) : k;
        for (Index c = from; c < to; ++c) {
            double* x = b.a + c * b.cs;
            for (Index q = 0; q < n; ++q) {
                const Index i = lower ? q : n - 1 - q, first = lower ? 0 : i + 1, count = lower ? i : n - 1 - i;
                if (t.rs == 1) {  // by columns: take x[i] out of the rest
                    if (!unit) x[i] /= at(i, i);
                    const Index next = lower ? i + 1 : 0, left = lower ? n - 1 - i : i;
                    if (x[i] != 0) axpy(left, -x[i], t.a + next + i * t.cs, x + next);
                    continue;
                }
                double s = x[i];
                if (t.cs == 1) s -= dot(count, t.a + i * t.rs + first, x + first);
                else for (Index j = first; j < first + count; ++j) s -= at(i, j) * x[j];
                x[i] = unit ? s : s / at(i, i);
            }
        }
    });
}

void gemv(Index m, Index n, const double* a, Index ld, const double* x, double* y) {
    const bool threads = static_cast<double>(m) * static_cast<double>(n) > 200'000 && m > 512;
    const Index lots = threads ? (m + 511) / 512 : 1;
    each(threads, lots, [&](size_t lot) {
        const Index from = static_cast<Index>(lot) * 512, rows = threads ? std::min<Index>(512, m - from) : m;
        std::fill(y + from, y + from + rows, 0.0);
        for (Index j = 0; j < n; ++j)
            if (x[j] != 0) axpy(rows, x[j], a + from + j * ld, y + from);
    });
}

void gemvT(Index m, Index n, const double* a, Index ld, const double* x, double* y) {
    const bool threads = static_cast<double>(m) * static_cast<double>(n) > 200'000 && n > 8;
    const Index lots = threads ? (n + 7) / 8 : 1;
    each(threads, lots, [&](size_t lot) {
        const Index from = static_cast<Index>(lot) * 8, to = threads ? std::min(n, from + 8) : n;
        for (Index j = from; j < to; ++j) y[j] = dot(m, a + j * ld, x);
    });
}

double norm2(Index n, const double* x) {
    const double s = dot(n, x, x);
    if (s > 1e-280 && s < 1e280) return std::sqrt(s);
    double most = 0;
    for (Index i = 0; i < n; ++i) {
        if (std::isnan(x[i])) return x[i];
        most = std::max(most, std::fabs(x[i]));
    }
    if (most == 0 || std::isinf(most)) return most;
    double t = 0;
    for (Index i = 0; i < n; ++i) t += (x[i] / most) * (x[i] / most);
    return most * std::sqrt(t);
}

double norm1(const Dense& a) {
    double most = 0;
    for (Index j = 0; j < a.n; ++j) {
        double s = 0;
        for (Index i = 0; i < a.m; ++i) s += std::fabs(a(i, j));
        if (!(s <= most)) most = s;  // a NaN stays
    }
    return most;
}

Dense Dense::identity(Index n) {
    Dense d(n, n);
    for (Index i = 0; i < n; ++i) d(i, i) = 1;
    return d;
}

double inverseNorm1(Index n, const Solve& solve, const Solve& solveT) {
    if (n <= 0) return 0;
    std::vector<double> x(static_cast<size_t>(n), 1.0 / static_cast<double>(n)), signs(x.size());
    double best = 0;
    for (int round = 0; round < 5; ++round) {
        const std::vector<double> from = x;
        solve(x.data());
        double sum = 0;
        for (const double v : x) sum += std::fabs(v);
        if (!std::isfinite(sum)) return INFINITY;
        if (round && sum <= best) break;
        best = std::max(best, sum);
        for (size_t i = 0; i < x.size(); ++i) signs[i] = x[i] < 0 ? -1 : 1;
        solveT(signs.data());
        size_t at = 0;
        for (size_t i = 0; i < x.size(); ++i)
            if (std::fabs(signs[i]) > std::fabs(signs[at])) at = i;
        if (std::fabs(signs[at]) <= dot(n, signs.data(), from.data())) break;
        std::fill(x.begin(), x.end(), 0.0);
        x[at] = 1;
    }
    // A vector that alternates finds what the search can miss.
    for (Index i = 0; i < n; ++i) x[static_cast<size_t>(i)] = (i & 1 ? -1 : 1) * (1 + (n > 1 ? static_cast<double>(i) / static_cast<double>(n - 1) : 0));
    solve(x.data());
    double sum = 0;
    for (const double v : x) sum += std::fabs(v);
    return std::isfinite(sum) ? std::max(best, 2 * sum / (3 * static_cast<double>(n))) : INFINITY;
}

}  // namespace bro::linalg
