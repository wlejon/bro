// Systems solved by products alone: conjugate gradients, MINRES, GMRES with
// restarts, and BiCGSTAB. Each ends by its own reckoning of the residual, and the
// true one is measured afterwards, which is what the result says.

#include "linalg/sparse.h"

#include <algorithm>
#include <cmath>

namespace bro::linalg {

namespace {

using Vec = std::vector<double>;

struct Run {
    const Csc& a;
    const Preconditioner* m;
    const IterativeOptions& o;
    Sparse rows;     // A', whose columns are A's rows, so that products go to all cores
    Index n, most;
    double whole;    // |b|
    IterativeResult& out;

    void times(const Vec& x, Vec& y) const { multiplyT(rows, x.data(), y.data()); }
    void undo(const Vec& r, Vec& z) const {
        if (m) m->apply(r.data(), z.data());
        else z = r;
    }
    double in(const Vec& x, const Vec& y) const { return dot(n, x.data(), y.data()); }
    double size(const Vec& x) const { return norm2(n, x.data()); }
    /// Notes the residual; true when it is small enough.
    bool enough(double r) {
        out.history.push_back(r / whole);
        return r <= o.tolerance * whole;
    }
    bool more() const { return out.iterations < most; }
    Vec residual(const Vec& b) const {
        Vec r(b.size());
        times(out.x, r);
        for (size_t i = 0; i < r.size(); ++i) r[i] = b[i] - r[i];
        return r;
    }
};

void need(bool good, const char* method, const char* what) {
    if (!good) throw Failure("indefinite", std::string(method) + ": the " + what + " is not positive definite; 'minres' takes any symmetric matrix, 'gmres' any at all");
}

void cg(Run& R, const Vec& b) {
    Vec r = R.residual(b), z(r.size()), p, q(r.size()), diagonal, beside;
    R.undo(r, z);
    p = z;
    double rz = R.in(r, z), last = 0, ratio = 0;
    bool done = R.enough(R.size(r));
    while (!done && R.more()) {
        need(rz > 0, "cg", R.m ? "preconditioner" : "matrix");
        R.times(p, q);
        const double pq = R.in(p, q);
        need(pq > 0, "cg", "matrix");
        const double step = rz / pq;
        axpy(R.n, step, p.data(), R.out.x.data());
        axpy(R.n, -step, q.data(), r.data());
        ++R.out.iterations;
        // The steps are also those of Lanczos, and show the spread of eigenvalues.
        if (diagonal.size() < 400) {
            diagonal.push_back(1 / step + (diagonal.empty() ? 0 : ratio / last));
            beside.push_back(0);
            if (beside.size() > 1) beside[beside.size() - 2] = std::sqrt(ratio) / last;
        }
        last = step;
        done = R.enough(R.size(r));
        if (done) break;
        R.undo(r, z);
        const double next = R.in(r, z);
        ratio = next / rz;
        rz = next;
        for (size_t i = 0; i < p.size(); ++i) p[i] = z[i] + ratio * p[i];
    }
    if (diagonal.size() > 1) {
        tridiagonalEigen(diagonal, beside, nullptr);
        if (diagonal.front() > 0) R.out.trust.condition = diagonal.back() / diagonal.front();
    }
}

// Paige and Saunders, with a positive definite preconditioner.
void minres(Run& R, const Vec& b) {
    Vec r1 = R.residual(b), y(r1.size()), r2 = r1, v(r1.size()), w(r1.size(), 0), w1 = w, w2 = w;
    R.undo(r1, y);
    double beta = R.in(r1, y);
    need(beta >= 0, "minres", "preconditioner");
    beta = std::sqrt(beta);
    if (R.enough(R.size(r1)) || beta == 0) return;
    // It reckons |b - A x| in the preconditioner's measure: scaled to the true one at the start.
    const double scale = R.size(r1) / beta;
    double old = 0, dbar = 0, eps = 0, phi = beta, cs = -1, sn = 0;
    while (R.more()) {
        for (size_t i = 0; i < v.size(); ++i) v[i] = y[i] / beta;
        R.times(v, y);
        if (R.out.iterations) axpy(R.n, -beta / old, r1.data(), y.data());
        const double alpha = R.in(v, y);
        axpy(R.n, -alpha / beta, r2.data(), y.data());
        r1.swap(r2);
        r2 = y;
        R.undo(r2, y);
        old = beta;
        beta = R.in(r2, y);
        need(beta >= 0, "minres", "preconditioner");
        beta = std::sqrt(beta);
        const double before = eps, delta = cs * dbar + sn * alpha, gbar = sn * dbar - cs * alpha;
        eps = sn * beta;
        dbar = -cs * beta;
        const double gamma = std::max(std::hypot(gbar, beta), 1e-300);
        cs = gbar / gamma, sn = beta / gamma;
        const double step = cs * phi;
        phi = sn * phi;
        w1.swap(w2);
        w2.swap(w);
        for (size_t i = 0; i < w.size(); ++i) w[i] = (v[i] - before * w1[i] - delta * w2[i]) / gamma;
        axpy(R.n, step, w.data(), R.out.x.data());
        ++R.out.iterations;
        if (R.enough(phi * scale) || beta == 0) break;
    }
}

// Preconditioned on the right, so that the residual it lessens is the true one.
void gmres(Run& R, const Vec& b) {
    const Index k = std::clamp<Index>(R.o.restart, 1, std::max<Index>(1, std::min<Index>(R.n, 1000)));
    Dense V(R.n, k + 1), H(k + 1, k);
    Vec cs(static_cast<size_t>(k)), sn(cs.size()), g(cs.size() + 1), t(static_cast<size_t>(R.n)), z(t.size());
    double before = INFINITY;
    for (bool first = true;; first = false) {
        Vec r = R.residual(b);
        const double beta = R.size(r);
        if (first ? R.enough(beta) : beta <= R.o.tolerance * R.whole) return;
        if (!R.more() || !(beta < before * (1 - 1e-10))) return;  // or a whole round has brought nothing
        before = beta;
        for (Index i = 0; i < R.n; ++i) V(i, 0) = r[static_cast<size_t>(i)] / beta;
        std::fill(g.begin(), g.end(), 0.0);
        g[0] = beta;
        Index j = 0;
        for (bool done = false; j < k && !done && R.more(); ++j) {
            t.assign(V.col(j), V.col(j) + R.n);
            R.undo(t, z);
            R.times(z, t);
            for (Index i = 0; i <= j; ++i) H(i, j) = 0;
            for (int again = 0; again < 2; ++again)
                for (Index i = 0; i <= j; ++i) {
                    const double h = dot(R.n, V.col(i), t.data());
                    H(i, j) += h;
                    axpy(R.n, -h, V.col(i), t.data());
                }
            const double h = R.size(t);
            for (Index i = 0; i < j; ++i) {
                const auto q = static_cast<size_t>(i);
                const double a = H(i, j), c = H(i + 1, j);
                H(i, j) = cs[q] * a + sn[q] * c;
                H(i + 1, j) = cs[q] * c - sn[q] * a;
            }
            const auto q = static_cast<size_t>(j);
            const double d = std::hypot(H(j, j), h);
            ++R.out.iterations;
            if (d == 0) break;  // A is singular along this direction
            cs[q] = H(j, j) / d, sn[q] = h / d;
            H(j, j) = d;
            g[q + 1] = -sn[q] * g[q];
            g[q] *= cs[q];
            if (h > 0)
                for (Index i = 0; i < R.n; ++i) V(i, j + 1) = t[static_cast<size_t>(i)] / h;
            done = R.enough(std::fabs(g[q + 1])) || h == 0;
        }
        for (Index i = j - 1; i >= 0; --i) {
            double s = g[static_cast<size_t>(i)];
            for (Index c = i + 1; c < j; ++c) s -= H(i, c) * g[static_cast<size_t>(c)];
            g[static_cast<size_t>(i)] = s / H(i, i);
        }
        gemv(R.n, j, V.a.data(), R.n, g.data(), t.data());
        R.undo(t, z);
        axpy(R.n, 1, z.data(), R.out.x.data());
    }
}

void bicgstab(Run& R, const Vec& b) {
    Vec r = R.residual(b), s, shadow = r, p(r.size(), 0), v = p, t = p, ph = p, sh = p;
    double rho = 1, alpha = 1, omega = 1;
    bool done = R.enough(R.size(r)), fresh = true;
    while (!done && R.more()) {
        const double next = R.in(shadow, r);
        if (std::fabs(next) < 1e-30 * R.size(shadow) * R.size(r) || omega == 0) {  // broken down: from here anew
            if (fresh) break;
            shadow = r, fresh = true, omega = 1;
            continue;
        }
        if (fresh) p = r;
        else {
            const double beta = next / rho * (alpha / omega);
            for (size_t i = 0; i < p.size(); ++i) p[i] = r[i] + beta * (p[i] - omega * v[i]);
        }
        fresh = false;
        rho = next;
        R.undo(p, ph);
        R.times(ph, v);
        alpha = rho / R.in(shadow, v);
        if (!std::isfinite(alpha)) break;
        s = r;
        axpy(R.n, -alpha, v.data(), s.data());
        axpy(R.n, alpha, ph.data(), R.out.x.data());
        ++R.out.iterations;
        if (R.size(s) <= R.o.tolerance * R.whole) {
            done = R.enough(R.size(s));
            break;
        }
        R.undo(s, sh);
        R.times(sh, t);
        const double tt = R.in(t, t);
        omega = tt > 0 ? R.in(t, s) / tt : 0;
        axpy(R.n, omega, sh.data(), R.out.x.data());
        r = s;
        axpy(R.n, -omega, t.data(), r.data());
        done = R.enough(R.size(r));
        if (!std::isfinite(R.out.history.back())) break;
    }
}

}  // namespace

IterativeResult iterate(const Csc& a, const double* b, const double* x0, const Preconditioner* m, const IterativeOptions& o) {
    if (a.m != a.n) throw Failure("input", o.method + ": the matrix is not square");
    if (m && m->n != a.n) throw Failure("input", o.method + ": the preconditioner is of another matrix");
    IterativeResult out;
    const Index n = a.n;
    const Vec rhs(b, b + n);
    out.x.assign(static_cast<size_t>(n), 0);
    if (x0) out.x.assign(x0, x0 + n);
    double whole = norm2(n, b);
    if (!std::isfinite(whole)) throw Failure("input", o.method + ": the right side has an entry that is not a finite number");
    if (whole == 0) {
        std::fill(out.x.begin(), out.x.end(), 0.0);
        out.converged = out.trust.ok = true;
        out.trust.digits = -1;
        return out;
    }
    Run R{a, m, o, transpose(a), n, o.most > 0 ? o.most : std::min<Index>(100'000, 10 * n + 10), whole, out};
    void (*const method)(Run&, const Vec&) = o.method == "cg" ? cg : o.method == "minres" ? minres : o.method == "gmres" ? gmres : o.method == "bicgstab" ? bicgstab : nullptr;
    if (!method) throw Failure("input", "there is no method '" + o.method + "': 'cg', 'minres', 'gmres', 'bicgstab'");
    Vec left;
    for (int round = 0; round < 4; ++round) {
        method(R, rhs);
        left = R.residual(rhs);
        // Where it thinks it is there and is not, it goes on from the true residual.
        if (!(out.history.back() <= o.tolerance) || norm2(n, left.data()) <= o.tolerance * whole) break;
    }
    Trust& t = out.trust;
    t.residual = norm2(n, left.data()) / whole;
    double size = 0;
    for (Index j = 0; j < n; ++j)
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q) size += a.x[q] * a.x[q];
    t.backwardError = norm2(n, left.data()) / (std::sqrt(size) * norm2(n, out.x.data()) + whole);
    out.converged = t.residual <= 10 * o.tolerance;  // its own reckoning may be a little ahead of the truth
    // Of the condition only cg learns something, and that of the preconditioned
    // matrix: the error is about that many times the residual.
    t.digits = t.condition > 0 && std::isfinite(t.residual) ? std::clamp(-std::log10(std::max(kEps, t.condition * t.residual)), 0.0, 15.95) : -1;
    t.ok = out.converged;
    if (!t.ok) {
        t.why = std::isfinite(t.residual) ? o.method + " did not reach the tolerance in " + std::to_string(out.iterations) + " steps" : "the result is not finite";
        if (std::isfinite(t.residual) && !m) t.why += "; a preconditioner may help";
    }
    return out;
}

}  // namespace bro::linalg
