// Square dense matrices factored, and the check every solve goes through.

#include "linalg/dense.h"
#include "util/parallel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bro::linalg {

namespace {

void swapRows(double* a, Index ld, Index columns, const Index* pivot, Index count) {
    for (Index j = 0; j < columns; ++j, a += ld)
        for (Index k = 0; k < count; ++k)
            if (pivot[k] != k) std::swap(a[k], a[pivot[k]]);
}

Dense square(Dense a, const char* what) {
    if (a.m != a.n) throw Failure("input", std::string(what) + ": the matrix is " + std::to_string(a.m) + " by " + std::to_string(a.n) + ", not square");
    for (Index j = 0; j < a.n; ++j)
        for (Index i = 0; i < a.m; ++i)
            if (!std::isfinite(a(i, j))) throw Failure("input", std::string(what) + ": entry (" + std::to_string(i) + ", " + std::to_string(j) + ") is not a finite number", i);
    return a;
}

Dense symmetric(Dense from, const char* what) {
    Dense a = square(std::move(from), what);
    double most = 0;
    for (const double v : a.a) most = std::max(most, std::fabs(v));
    for (Index j = 0; j < a.n; ++j)
        for (Index i = j + 1; i < a.n; ++i) {
            if (std::fabs(a(i, j) - a(j, i)) > 1e-9 * most)
                throw Failure("input", std::string(what) + ": the matrix is not symmetric: entries (" + std::to_string(i) + ", " + std::to_string(j) + ") and (" + std::to_string(j) + ", " + std::to_string(i) + ") differ", i);
            a(i, j) = a(j, i) = (a(i, j) + a(j, i)) / 2;
        }
    return a;
}

std::string figure(double v) {
    char s[32];
    std::snprintf(s, sizeof s, "%.2g", v);
    return s;
}

}  // namespace

void judge(Trust& t) {
    const double loss = std::max(t.condition, 1.0) * std::max(t.backwardError, kEps);
    t.digits = std::isfinite(loss) ? std::clamp(-std::log10(loss), 0.0, 15.95) : 0;
    t.ok = false;
    if (!std::isfinite(t.residual) || !std::isfinite(t.backwardError)) t.why = "the result is not finite";
    else if (t.backwardError > 1e-9) t.why = "the equations are not met: a relative error of " + figure(t.backwardError);
    else if (t.digits < 3) t.why = "the matrix is close to singular: with a condition of about " + figure(t.condition) + ", " + std::to_string(static_cast<int>(t.digits)) + " figures of the answer stand";
    else t.ok = true, t.why.clear();
}

double Factor::condition() const {
    std::lock_guard<std::mutex> lock(once_);
    if (condition_ < 0) {
        const double least = inverseNorm1(n, [this](double* b) { apply(b); }, [this](double* b) { applyT(b); });
        condition_ = n ? norm() * least : 0;
        if (std::isnan(condition_)) condition_ = INFINITY;
    }
    return condition_;
}

Trust Factor::solve(const double* b, double* x, Index k, bool transposed) const {
    std::vector<Trust> each(static_cast<size_t>(k));
    const auto one = [&](size_t c) {
        const double* const rhs = b + static_cast<Index>(c) * n;
        double* const y = x + static_cast<Index>(c) * n;
        std::vector<double> r(static_cast<size_t>(n)), size(r.size()), old;
        const auto undo = [&](double* v) { transposed ? applyT(v) : apply(v); };
        const auto error = [&] {
            transposed ? productT(y, r.data(), size.data()) : product(y, r.data(), size.data());
            double worst = 0;
            for (size_t i = 0; i < r.size(); ++i) {
                r[i] = rhs[i] - r[i];
                const double s = size[i] + std::fabs(rhs[i]);
                if (std::isnan(r[i]) || std::isinf(r[i])) return static_cast<double>(INFINITY);
                if (s > 0) worst = std::max(worst, std::fabs(r[i]) / s);
            }
            return worst;
        };
        std::copy(rhs, rhs + n, y);
        undo(y);
        double now = error();
        for (int round = 0; round < 4 && now > 2 * kEps && std::isfinite(now); ++round) {
            old.assign(y, y + n);
            const std::vector<double> left = r;
            undo(r.data());
            for (size_t i = 0; i < r.size(); ++i) y[i] += r[i];
            const double next = error();
            if (!(next < now)) {
                std::copy(old.begin(), old.end(), y);
                r = left;
                break;
            }
            const bool slow = next > now / 2;
            now = next;
            if (slow) break;
        }
        const double whole = norm2(n, rhs);
        each[c].backwardError = now;
        each[c].residual = whole > 0 ? norm2(n, r.data()) / whole : norm2(n, r.data());
    };
    if (k > 3 && n > 100) util::parallelFor(static_cast<size_t>(k), 1, one);
    else for (Index c = 0; c < k; ++c) one(static_cast<size_t>(c));
    Trust worst;
    for (const Trust& t : each) {
        if (!(t.backwardError <= worst.backwardError)) worst.backwardError = t.backwardError;
        if (!(t.residual <= worst.residual)) worst.residual = t.residual;
    }
    worst.condition = condition();
    judge(worst);
    return worst;
}

void DenseFactor::product(const double* x, double* out, double* size) const {
    std::fill(out, out + n, 0.0);
    std::fill(size, size + n, 0.0);
    for (Index j = 0; j < n; ++j) {
        const double* c = a.col(j);
        const double v = x[j], w = std::fabs(v);
        if (v == 0) continue;
        for (Index i = 0; i < n; ++i) out[i] += c[i] * v, size[i] += std::fabs(c[i]) * w;
    }
}
void DenseFactor::productT(const double* x, double* out, double* size) const {
    for (Index j = 0; j < n; ++j) {
        const double* c = a.col(j);
        double s = 0, t = 0;
        for (Index i = 0; i < n; ++i) s += c[i] * x[i], t += std::fabs(c[i] * x[i]);
        out[j] = s, size[j] = t;
    }
}

// ---- LU --------------------------------------------------------------------------------

Index luInPlace(Index m, Index n, double* a, Index ld, Index* pivot) {
    const Index k = std::min(m, n);
    Index bad = -1;
    if (k <= 8) {
        for (Index j = 0; j < k; ++j) {
            double* const c = a + j * ld;
            Index p = j;
            for (Index i = j + 1; i < m; ++i)
                if (std::fabs(c[i]) > std::fabs(c[p])) p = i;
            pivot[j] = p;
            if (!(std::fabs(c[p]) > 0)) {
                if (bad < 0) bad = j;
                continue;
            }
            if (p != j)
                for (Index q = 0; q < n; ++q) std::swap(a[j + q * ld], a[p + q * ld]);
            for (Index i = j + 1; i < m; ++i) c[i] /= c[j];
            for (Index q = j + 1; q < n; ++q)
                if (const double w = a[j + q * ld]; w != 0) axpy(m - j - 1, -w, c + j + 1, a + j + 1 + q * ld);
        }
        return bad;
    }
    const Index h = k / 2;
    double *const right = a + h * ld, *const rest = right + h;
    bad = luInPlace(m, h, a, ld, pivot);
    swapRows(right, ld, n - h, pivot, h);
    trsm(true, true, h, n - h, {a, 1, ld}, {right, 1, ld});
    gemm(m - h, n - h, h, -1, {a + h, 1, ld}, {right, 1, ld}, {rest, 1, ld});
    const Index later = luInPlace(m - h, n - h, rest, ld, pivot + h);
    swapRows(a + h, ld, h, pivot + h, k - h);
    for (Index i = h; i < k; ++i) pivot[i] += h;
    return bad >= 0 ? bad : later >= 0 ? later + h : -1;
}

DenseLU::DenseLU(Dense matrix) {
    a = square(std::move(matrix), "lu");
    n = a.n;
    f = a;
    pivot.resize(static_cast<size_t>(n));
    if (const Index bad = luInPlace(n, n, f.a.data(), n, pivot.data()); bad >= 0)
        throw Failure("singular", "the matrix is singular: column " + std::to_string(bad) + " is a combination of those before it", bad);
}
void DenseLU::apply(double* b) const {
    swapRows(b, n, 1, pivot.data(), n);
    trsm(true, true, n, 1, {f.a.data(), 1, n}, {b, 1, n});
    trsm(false, false, n, 1, {f.a.data(), 1, n}, {b, 1, n});
}
void DenseLU::applyT(double* b) const {
    trsm(true, false, n, 1, {f.a.data(), n, 1}, {b, 1, n});
    trsm(false, true, n, 1, {f.a.data(), n, 1}, {b, 1, n});
    for (Index k = n - 1; k >= 0; --k)
        if (pivot[static_cast<size_t>(k)] != k) std::swap(b[k], b[pivot[static_cast<size_t>(k)]]);
}
void DenseLU::determinant(double& sign, double& logSize) const {
    sign = 1, logSize = 0;
    for (Index k = 0; k < n; ++k) {
        if ((pivot[static_cast<size_t>(k)] != k) != (f(k, k) < 0)) sign = -sign;
        logSize += std::log(std::fabs(f(k, k)));
    }
}

// ---- Cholesky ----------------------------------------------------------------------------

Index choleskyInPlace(Index n, double* a, Index ld) {
    if (n <= 32) {
        for (Index j = 0; j < n; ++j) {
            double* const c = a + j * ld;
            if (!(c[j] > 0) || std::isinf(c[j])) return j;
            const double d = c[j] = std::sqrt(c[j]);
            for (Index i = j + 1; i < n; ++i) c[i] /= d;
            for (Index q = j + 1; q < n; ++q) axpy(n - q, -c[q], c + q, a + q + q * ld);
        }
        return -1;
    }
    const Index h = n / 2, r = n - h;
    double *const below = a + h, *const rest = a + h + h * ld;
    if (const Index bad = choleskyInPlace(h, a, ld); bad >= 0) return bad;
    trsm(true, false, h, r, {a, 1, ld}, {below, ld, 1});
    gemm(r, r, h, -1, {below, 1, ld}, {below, ld, 1}, {rest, 1, ld}, true);
    const Index bad = choleskyInPlace(r, rest, ld);
    return bad >= 0 ? bad + h : -1;
}

DenseCholesky::DenseCholesky(Dense matrix) {
    a = symmetric(std::move(matrix), "cholesky");
    n = a.n;
    f = a;
    if (const Index bad = choleskyInPlace(n, f.a.data(), n); bad >= 0)
        throw Failure("indefinite", "the matrix is not positive definite: it fails at row " + std::to_string(bad) + ". For a symmetric one that need not be, there is 'ldlt'", bad);
    for (Index j = 1; j < n; ++j) std::fill(f.col(j), f.col(j) + j, 0.0);
}
void DenseCholesky::apply(double* b) const {
    trsm(true, false, n, 1, {f.a.data(), 1, n}, {b, 1, n});
    trsm(false, false, n, 1, {f.a.data(), n, 1}, {b, 1, n});
}
double DenseCholesky::logDeterminant() const {
    double s = 0;
    for (Index k = 0; k < n; ++k) s += 2 * std::log(f(k, k));
    return s;
}

// ---- LDLT --------------------------------------------------------------------------------

DenseLDLT::DenseLDLT(Dense matrix) {
    a = symmetric(std::move(matrix), "ldlt");
    n = a.n;
    f = a;
    pivot.assign(static_cast<size_t>(n), 0);
    const double alpha = (1 + std::sqrt(17.0)) / 8;
    std::vector<double> w(static_cast<size_t>(2 * n));
    const auto size = [&](Index i, Index j) { return std::fabs(f(i, j)); };
    for (Index k = 0; k < n;) {
        Index far = k, with = k, step = 1;
        double most = 0;
        for (Index i = k + 1; i < n; ++i)
            if (size(i, k) > most) most = size(i, k), far = i;
        if (std::max(size(k, k), most) == 0) throw Failure("singular", "the matrix is singular: nothing is left of column " + std::to_string(k), k);
        if (size(k, k) < alpha * most) {
            double row = 0;
            for (Index j = k; j < far; ++j) row = std::max(row, size(far, j));
            for (Index i = far + 1; i < n; ++i) row = std::max(row, size(i, far));
            if (size(k, k) >= alpha * most * (most / row)) with = k;
            else if (size(far, far) >= alpha * row) with = far;
            else with = far, step = 2;
        }
        const Index kk = k + step - 1;
        if (with != kk) {
            for (Index i = with + 1; i < n; ++i) std::swap(f(i, kk), f(i, with));
            for (Index i = kk + 1; i < with; ++i) std::swap(f(i, kk), f(with, i));
            std::swap(f(kk, kk), f(with, with));
            if (step == 2) std::swap(f(k + 1, k), f(with, k));
        }
        const Index from = k + step, left = n - from;
        double *const w1 = w.data(), *const w2 = w.data() + n;
        if (step == 1) {
            const double d = f(k, k);
            for (Index i = from; i < n; ++i) w1[i] = f(i, k) / d;
        } else {
            const double d21 = f(k + 1, k), d11 = f(k + 1, k + 1) / d21, d22 = f(k, k) / d21, t = 1 / (d11 * d22 - 1) / d21;
            for (Index i = from; i < n; ++i) w1[i] = t * (d11 * f(i, k) - f(i, k + 1)), w2[i] = t * (d22 * f(i, k + 1) - f(i, k));
        }
        const auto update = [&](size_t q) {
            const Index j = from + static_cast<Index>(q);
            axpy(n - j, -w1[j], f.col(k) + j, f.col(j) + j);
            if (step == 2) axpy(n - j, -w2[j], f.col(k + 1) + j, f.col(j) + j);
        };
        if (left > 256) util::parallelFor(static_cast<size_t>(left), 16, update);
        else for (Index q = 0; q < left; ++q) update(static_cast<size_t>(q));
        std::copy(w1 + from, w1 + n, f.col(k) + from);
        if (step == 2) std::copy(w2 + from, w2 + n, f.col(k + 1) + from);
        pivot[static_cast<size_t>(k)] = step == 1 ? with : ~with;
        if (step == 2) pivot[static_cast<size_t>(k + 1)] = ~with;
        k += step;
    }
}
void DenseLDLT::apply(double* b) const {
    for (Index k = 0; k < n;) {
        const Index p = pivot[static_cast<size_t>(k)];
        if (p >= 0) {
            if (p != k) std::swap(b[k], b[p]);
            axpy(n - k - 1, -b[k], f.col(k) + k + 1, b + k + 1);
            b[k] /= f(k, k);
            ++k;
            continue;
        }
        if (~p != k + 1) std::swap(b[k + 1], b[~p]);
        axpy(n - k - 2, -b[k], f.col(k) + k + 2, b + k + 2);
        axpy(n - k - 2, -b[k + 1], f.col(k + 1) + k + 2, b + k + 2);
        const double e = f(k + 1, k), d0 = f(k, k) / e, d1 = f(k + 1, k + 1) / e, t = d0 * d1 - 1, u = b[k] / e, v = b[k + 1] / e;
        b[k] = (d1 * u - v) / t;
        b[k + 1] = (d0 * v - u) / t;
        k += 2;
    }
    for (Index k = n - 1; k >= 0;) {
        const Index p = pivot[static_cast<size_t>(k)], after = n - k - 1;
        b[k] -= dot(after, f.col(k) + k + 1, b + k + 1);
        if (p < 0) b[k - 1] -= dot(after, f.col(k - 1) + k + 1, b + k + 1);
        const Index with = p < 0 ? ~p : p;
        if (with != k) std::swap(b[k], b[with]);
        k -= p < 0 ? 2 : 1;
    }
}
void DenseLDLT::inertia(Index& positive, Index& negative) const {
    positive = negative = 0;
    for (Index k = 0; k < n;) {
        if (pivot[static_cast<size_t>(k)] < 0) {  // a block of two always has one of each
            ++positive, ++negative, k += 2;
            continue;
        }
        ++(f(k, k) > 0 ? positive : negative);
        ++k;
    }
}

}  // namespace bro::linalg
