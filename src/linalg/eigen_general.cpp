// Eigenvalues and vectors of matrices that are not symmetric: balanced, brought to
// Hessenberg's form by reflections, then to Schur's by Francis's double steps, and
// the vectors solved for backwards from there (as EISPACK's hqr2 does).

#include "linalg/reflect.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace bro::linalg {

namespace {

using Complex = std::complex<double>;

/// Rows and columns scaled by powers of two until they are of a size.
std::vector<double> balance(Dense& a) {
    const Index n = a.n;
    std::vector<double> scale(static_cast<size_t>(n), 1.0);
    for (bool again = true; again;) {
        again = false;
        for (Index i = 0; i < n; ++i) {
            double c = 0, r = 0;
            for (Index j = 0; j < n; ++j)
                if (j != i) c += std::fabs(a(j, i)), r += std::fabs(a(i, j));
            if (c == 0 || r == 0) continue;
            const double s = c + r;
            double f = 1;
            while (c < r / 2 && f < 1e100) f *= 2, c *= 4;
            while (c >= r * 2 && f > 1e-100) f /= 2, c /= 4;
            if ((c + r) / f >= 0.95 * s || f == 1) continue;
            again = true;
            scale[static_cast<size_t>(i)] *= f;
            for (Index j = 0; j < n; ++j) a(i, j) /= f;
            for (Index j = 0; j < n; ++j) a(j, i) *= f;
        }
    }
    return scale;
}

/// H in place of a, and what it was turned by in q when that is wanted.
void hessenberg(Dense& a, Dense* q) {
    const Index n = a.n;
    if (n < 3) return;
    std::vector<double> tau(static_cast<size_t>(n)), w(tau.size()), v(tau.size());
    for (Index k = 0; k + 2 < n; ++k) {
        const Index left = n - k - 1;
        double* const c = a.col(k) + k + 1;
        const double t = tau[static_cast<size_t>(k)] = reflection(left, c);
        if (t == 0) continue;
        reflectOne(left, left, c, t, a.col(k + 1) + k + 1, n);
        v[0] = 1;
        std::copy(c + 1, c + left, v.begin() + 1);
        gemv(n, left, a.col(k + 1), n, v.data(), w.data());
        for (Index j = 0; j < left; ++j) axpy(n, -t * v[static_cast<size_t>(j)], w.data(), a.col(k + 1 + j));
    }
    if (q) reflectAll(n - 1, n - 2, a.a.data() + 1, n, tau.data(), false, q->a.data() + 1, n, n);
    for (Index j = 0; j + 2 < n; ++j) std::fill(a.col(j) + j + 2, a.col(j) + n, 0.0);
}

/// Francis's steps on H, with z turned along. The eigenvalues; H becomes
/// triangular but for blocks of two of complex pairs.
void schur(Dense& h, Dense* z, std::vector<double>& re, std::vector<double>& im) {
    const Index n = h.n;
    double norm = 0;
    for (Index j = 0; j < n; ++j)
        for (Index i = 0; i <= std::min(n - 1, j + 1); ++i) norm += std::fabs(h(i, j));
    double shift = 0, p = 0, q = 0, r = 0, s = 0;
    Index hi = n - 1;
    for (int round = 0; hi >= 0;) {
        Index l = hi;
        for (; l > 0; --l) {
            s = std::fabs(h(l - 1, l - 1)) + std::fabs(h(l, l));
            if (s == 0) s = norm;
            if (std::fabs(h(l, l - 1)) <= kEps * s) break;
        }
        if (l > 0) h(l, l - 1) = 0;
        double x = h(hi, hi);
        if (l == hi) {
            h(hi, hi) = re[static_cast<size_t>(hi)] = x + shift;
            im[static_cast<size_t>(hi)] = 0;
            --hi, round = 0;
            continue;
        }
        double y = h(hi - 1, hi - 1), w = h(hi, hi - 1) * h(hi - 1, hi);
        if (l == hi - 1) {
            p = (y - x) / 2, q = p * p + w;
            double t = std::sqrt(std::fabs(q));
            h(hi, hi) = x = x + shift;
            h(hi - 1, hi - 1) = y + shift;
            const auto a = static_cast<size_t>(hi - 1), b = static_cast<size_t>(hi);
            if (q >= 0) {
                t = p >= 0 ? p + t : p - t;
                re[a] = x + t;
                re[b] = t != 0 ? x - w / t : re[a];
                im[a] = im[b] = 0;
                x = h(hi, hi - 1);
                s = std::fabs(x) + std::fabs(t);
                p = x / s, q = t / s, r = std::hypot(p, q);
                p /= r, q /= r;
                for (Index j = hi - 1; j < n; ++j) {
                    const double u = h(hi - 1, j);
                    h(hi - 1, j) = q * u + p * h(hi, j);
                    h(hi, j) = q * h(hi, j) - p * u;
                }
                kernels().rotate(hi + 1, q, p, h.col(hi - 1), h.col(hi));
                if (z) kernels().rotate(n, q, p, z->col(hi - 1), z->col(hi));
                h(hi, hi - 1) = 0;
            } else {
                re[a] = re[b] = x + p;
                im[a] = t, im[b] = -t;
            }
            hi -= 2, round = 0;
            continue;
        }
        if (round == 90) throw Failure("diverged", "eigenvalues: QR did not converge", hi);
        if (round && round % 10 == 0) {  // a step from elsewhere, out of a circle
            shift += x;
            for (Index i = 0; i <= hi; ++i) h(i, i) -= x;
            s = std::fabs(h(hi, hi - 1)) + std::fabs(h(hi - 1, hi - 2));
            x = y = 0.75 * s;
            w = -0.4375 * s * s;
        }
        ++round;
        Index m = hi - 2;
        for (;; --m) {
            const double d = h(m, m), u = x - d, v = y - d;
            p = (u * v - w) / h(m + 1, m) + h(m, m + 1);
            q = h(m + 1, m + 1) - d - u - v;
            r = h(m + 2, m + 1);
            s = std::fabs(p) + std::fabs(q) + std::fabs(r);
            p /= s, q /= s, r /= s;
            if (m == l) break;
            if (std::fabs(h(m, m - 1)) * (std::fabs(q) + std::fabs(r)) < kEps * std::fabs(p) * (std::fabs(h(m - 1, m - 1)) + std::fabs(d) + std::fabs(h(m + 1, m + 1)))) break;
        }
        for (Index i = m + 2; i <= hi; ++i) {
            h(i, i - 2) = 0;
            if (i > m + 2) h(i, i - 3) = 0;
        }
        for (Index k = m; k < hi; ++k) {
            const bool three = k != hi - 1;
            if (k != m) {
                p = h(k, k - 1), q = h(k + 1, k - 1), r = three ? h(k + 2, k - 1) : 0;
                x = std::fabs(p) + std::fabs(q) + std::fabs(r);
                if (x == 0) continue;
                p /= x, q /= x, r /= x;
            }
            s = std::copysign(std::sqrt(p * p + q * q + r * r), p);
            if (s == 0) continue;
            if (k != m) h(k, k - 1) = -s * x;
            else if (l != m) h(k, k - 1) = -h(k, k - 1);
            p += s;
            x = p / s, y = q / s;
            const double t = r / s;
            q /= p, r /= p;
            for (Index j = k; j < n; ++j) {
                double* c = h.col(j) + k;
                double u = c[0] + q * c[1];
                if (three) u += r * c[2], c[2] -= u * t;
                c[0] -= u * x, c[1] -= u * y;
            }
            const auto right = [&](Dense& a, Index rows) {
                double *const c0 = a.col(k), *const c1 = a.col(k + 1), *const c2 = three ? a.col(k + 2) : nullptr;
                for (Index i = 0; i < rows; ++i) {
                    double u = x * c0[i] + y * c1[i];
                    if (three) u += t * c2[i], c2[i] -= u * r;
                    c0[i] -= u, c1[i] -= u * q;
                }
            };
            right(h, std::min(hi, k + 3) + 1);
            if (z) right(*z, n);
        }
    }
}

/// The vectors of the triangular matrix, in place of it, by solving upwards.
void solveBack(Dense& h, const std::vector<double>& re, const std::vector<double>& im) {
    const Index n = h.n;
    double norm = 0;
    for (const double v : h.a) norm = std::max(norm, std::fabs(v));
    const double least = std::max(norm * kEps, 1e-300);
    const auto block = [&](Index i) { return i > 0 && im[static_cast<size_t>(i)] < 0; };  // the lower one of a pair
    const auto apart = [&](Complex d) { return std::abs(d) < least ? Complex(least, 0) : d; };
    std::vector<Complex> v(static_cast<size_t>(n));
    Dense out(n, n);
    for (Index k = n - 1; k >= 0; --k) {
        const bool pair = block(k);
        const Index first = pair ? k - 1 : k;
        const Complex w(re[static_cast<size_t>(first)], im[static_cast<size_t>(first)]);
        std::fill(v.begin(), v.end(), Complex());
        if (!pair) v[static_cast<size_t>(k)] = 1;
        else if (std::fabs(h(k - 1, k)) >= std::fabs(h(k, k - 1))) {  // (H - w) v = 0 of the block of two
            v[static_cast<size_t>(k - 1)] = 1;
            v[static_cast<size_t>(k)] = (w - h(k - 1, k - 1)) / h(k - 1, k);
        } else {
            v[static_cast<size_t>(k)] = 1;
            v[static_cast<size_t>(k - 1)] = (w - h(k, k)) / h(k, k - 1);
        }
        const auto sum = [&](Index i) {
            Complex s;
            for (Index j = first; j <= k; ++j) s += h(i, j) * v[static_cast<size_t>(j)];
            return s;
        };
        // What the parts found so far leave on the right of each row above.
        std::vector<Complex> right(static_cast<size_t>(first));
        for (Index i = 0; i < first; ++i) right[static_cast<size_t>(i)] = -sum(i);
        for (Index i = first - 1; i >= 0;) {
            const bool two = block(i);
            const Index top = two ? i - 1 : i;
            if (!two) v[static_cast<size_t>(i)] = right[static_cast<size_t>(i)] / apart(h(i, i) - w);
            else {
                const Complex a = h(top, top) - w, d = h(i, i) - w, det = a * d - Complex(h(top, i) * h(i, top)), e = right[static_cast<size_t>(top)], f = right[static_cast<size_t>(i)];
                const Complex safe = std::abs(det) < least * least ? Complex(least * least, 0) : det;
                v[static_cast<size_t>(top)] = (e * d - h(top, i) * f) / safe;
                v[static_cast<size_t>(i)] = (a * f - h(i, top) * e) / safe;
            }
            double most = 0;
            for (Index j = top; j <= i; ++j) most = std::max(most, std::abs(v[static_cast<size_t>(j)]));
            if (most > 1e100) {
                for (Complex& c : v) c /= most;
                for (Complex& c : right) c /= most;
            }
            for (Index j = top; j <= i; ++j)
                for (Index q = 0; q < top; ++q) right[static_cast<size_t>(q)] -= h(q, j) * v[static_cast<size_t>(j)];
            i = top - 1;
        }
        for (Index i = 0; i <= k; ++i) {
            out(i, first) = v[static_cast<size_t>(i)].real();
            if (pair) out(i, k) = v[static_cast<size_t>(i)].imag();
        }
        k = first;
    }
    h = std::move(out);
}

}  // namespace

GeneralEigen eigenGeneral(const Dense& in, bool vectors) {
    if (in.m != in.n) throw Failure("input", "eigen: the matrix is not square");
    for (const double v : in.a)
        if (!std::isfinite(v)) throw Failure("input", "eigen: the matrix has an entry that is not a finite number");
    const Index n = in.n;
    GeneralEigen out;
    out.re.assign(static_cast<size_t>(n), 0), out.im = out.re;
    if (!n) return out;
    Dense h = in, z = vectors ? Dense::identity(n) : Dense();
    const std::vector<double> scale = balance(h);
    hessenberg(h, vectors ? &z : nullptr);
    schur(h, vectors ? &z : nullptr, out.re, out.im);
    if (!vectors) return out;
    solveBack(h, out.re, out.im);
    out.vectors = Dense(n, n);
    gemm(n, n, n, 1, {z.a.data(), 1, n}, {h.a.data(), 1, n}, {out.vectors.a.data(), 1, n});
    Dense& V = out.vectors;
    for (Index j = 0; j < n; ++j) {
        const bool pair = out.im[static_cast<size_t>(j)] > 0;
        double size = 0;
        for (Index c = j; c <= j + pair; ++c) {
            for (Index i = 0; i < n; ++i) V(i, c) *= scale[static_cast<size_t>(i)];
            size = std::hypot(size, norm2(n, V.col(c)));
        }
        if (size > 0)
            for (Index c = j; c <= j + pair; ++c)
                for (Index i = 0; i < n; ++i) V(i, c) /= size;
        j += pair;
    }
    Dense r(n, n);
    gemm(n, n, n, 1, {in.a.data(), 1, n}, {V.a.data(), 1, n}, {r.a.data(), 1, n});
    const double whole = norm2(n * n, in.a.data());
    for (Index j = 0; j < n; ++j) {
        const double a = out.re[static_cast<size_t>(j)], b = out.im[static_cast<size_t>(j)];
        axpy(n, -a, V.col(j), r.col(j));
        if (b > 0) {  // A (x + iy) = (a + ib)(x + iy)
            axpy(n, b, V.col(j + 1), r.col(j));
            axpy(n, -a, V.col(j + 1), r.col(j + 1));
            axpy(n, -b, V.col(j), r.col(j + 1));
        }
        const double e = b > 0 ? std::hypot(norm2(n, r.col(j)), norm2(n, r.col(j + 1))) : norm2(n, r.col(j));
        out.residual = std::max(out.residual, whole > 0 ? e / whole : 0);
        j += b > 0;
    }
    return out;
}

}  // namespace bro::linalg
