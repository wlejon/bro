// A few eigenpairs of a large symmetric matrix: Lanczos's method with full
// orthogonalisation and thick restarts (Wu and Simon), by a factorisation where
// the ones wanted are not the largest; and LOBPCG (Knyazev), which needs none.

#include "linalg/sparse.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>

namespace bro::linalg {

namespace {

using Vec = std::vector<double>;
using Map = std::function<void(const double*, double*)>;

class Random {
public:
    explicit Random(uint64_t seed) : s_(seed * 0x9E3779B97F4A7C15ull | 1) {}
    double next() {
        s_ ^= s_ << 13, s_ ^= s_ >> 7, s_ ^= s_ << 17;
        return static_cast<double>(s_ >> 11) * 0x1p-53 - 0.5;
    }

private:
    uint64_t s_;
};

struct Problem {
    Sparse a, b;     // whole; b with n = 0 is the identity
    Index n;
    double sizeA;    // 1-norms
    double sizeB;
    void timesA(const double* x, double* y) const { multiplyT(a, x, y); }
    void timesB(const double* x, double* y) const {
        if (b.n) multiplyT(b, x, y);
        else std::copy(x, x + n, y);
    }
};

/// Measures each vector against A v = w B v, and puts them in the order of their w.
EigenPairs finish(const Problem& P, Dense vectors, Index iterations, double tolerance) {
    const Index count = vectors.n;
    Vec av(static_cast<size_t>(P.n)), bv(av.size()), values;
    for (Index k = 0; k < count; ++k) {
        double* const v = vectors.col(k);
        P.timesB(v, bv.data());
        const double size = std::sqrt(std::max(dot(P.n, v, bv.data()), 1e-300));
        for (Index i = 0; i < P.n; ++i) v[i] /= size;
        P.timesA(v, av.data());
        values.push_back(dot(P.n, v, av.data()));  // nearer than what the method had
    }
    std::vector<Index> order(values.size());
    std::iota(order.begin(), order.end(), Index{0});
    std::sort(order.begin(), order.end(), [&](Index i, Index j) { return values[static_cast<size_t>(i)] < values[static_cast<size_t>(j)]; });
    EigenPairs out;
    out.vectors = Dense(P.n, count);
    out.iterations = iterations;
    out.converged = true;
    for (size_t k = 0; k < order.size(); ++k) {
        double* const v = out.vectors.col(static_cast<Index>(k));
        std::copy(vectors.col(order[k]), vectors.col(order[k]) + P.n, v);
        P.timesB(v, bv.data()), P.timesA(v, av.data());
        const double w = values[static_cast<size_t>(order[k])];
        out.values.push_back(w);
        axpy(P.n, -w, bv.data(), av.data());
        const double all = P.sizeA * norm2(P.n, v) + std::fabs(w) * norm2(P.n, bv.data()), r = all > 0 ? norm2(P.n, av.data()) / all : 0;
        out.residuals.push_back(r);
        if (!(r <= std::max(100 * tolerance, 1e-10))) out.converged = false;
    }
    return out;
}

/// The `count` eigenpairs of `op` that are largest in size (or largest), where op is
/// symmetric in the product x' B y, among what is square to the columns of `known`.
/// Fewer when there are no more.
void lanczos(const Problem& P, const Map& op, bool bySize, const EigenOptions& o, const Dense& known, Vec& values, Dense& vectors, Index& rounds) {
    const Index n = P.n, space = n - known.n, k = std::min(o.count, space), m = std::min(space, std::max(2 * k + 20, k + 40));
    values.clear(), vectors = Dense(n, 0), rounds = 0;
    if (k < 1) return;
    Dense BK(n, known.n);
    for (Index c = 0; c < known.n; ++c) P.timesB(known.col(c), BK.col(c));
    Dense V(n, m + 1), BV(n, m + 1), T(m, m);  // BV = B V
    Random random(o.seed);
    Vec h(static_cast<size_t>(m) + 1);
    // Takes out of w what is along the first `have` columns, twice; adds up what it was.
    const auto clean = [&](double* w, Index have) {
        std::fill(h.begin(), h.end(), 0.0);
        Vec c(static_cast<size_t>(std::max(have, known.n)) + 1), t(static_cast<size_t>(n));
        for (int again = 0; again < 2; ++again) {
            if (known.n) {
                gemvT(n, known.n, BK.a.data(), n, w, c.data());
                gemv(n, known.n, known.a.data(), n, c.data(), t.data());
                axpy(n, -1, t.data(), w);
            }
            gemvT(n, have, BV.a.data(), n, w, c.data());
            gemv(n, have, V.a.data(), n, c.data(), t.data());
            axpy(n, -1, t.data(), w);
            for (Index i = 0; i < have; ++i) h[static_cast<size_t>(i)] += c[static_cast<size_t>(i)];
        }
    };
    // Makes column j a direction of length one, or a new one where nothing is left.
    const auto place = [&](Index j) {
        double* const v = V.col(j);
        P.timesB(v, BV.col(j));
        const double s = dot(n, v, BV.col(j));
        if (P.b.n && s < -1e-10 * norm2(n, v) * norm2(n, BV.col(j))) throw Failure("indefinite", "eigs: B has a negative eigenvalue");
        const double size = std::sqrt(std::max(s, 0.0));
        if (size > 0) for (Index i = 0; i < n; ++i) v[i] /= size, BV(i, j) /= size;
        return size;
    };
    const auto fresh = [&](Index j) {
        for (int tries = 0; tries < 5; ++tries) {
            for (Index i = 0; i < n; ++i) V(i, j) = random.next();
            if (P.b.n) {
                // Where B is singular a vector may hold parts that B does not see, and
                // that would stay; those that op makes have none.
                Vec made(static_cast<size_t>(n));
                op(V.col(j), made.data());
                std::copy(made.begin(), made.end(), V.col(j));
            }
            place(j);
            clean(V.col(j), j);
            if (place(j) > 1e-8) return true;
        }
        return false;
    };
    Index have = 0;  // columns of T that stand
    if (!fresh(0)) return;
    double scale = 0;
    for (rounds = 1;; ++rounds) {
        Index size = m;
        double beta = 0;
        for (Index j = have; j < m; ++j) {
            op(V.col(j), V.col(j + 1));
            clean(V.col(j + 1), j + 1);
            for (Index i = 0; i <= j; ++i) T(i, j) = T(j, i) = h[static_cast<size_t>(i)], scale = std::max(scale, std::fabs(h[static_cast<size_t>(i)]));
            beta = place(j + 1);
            if (!(beta > 1e-13 * scale)) {  // the space is closed: what is in it is exact
                beta = 0;
                if (j + 1 >= space || !fresh(j + 1)) {
                    size = j + 1;
                    break;
                }
            }
            if (!std::isfinite(beta)) throw Failure("diverged", "eigs: the numbers are not finite");
        }
        Dense small(size, size);
        for (Index j = 0; j < size; ++j) std::copy(T.col(j), T.col(j) + size, small.col(j));
        const SymmetricEigen e = eigenSymmetric(small);
        std::vector<Index> order(static_cast<size_t>(size));
        std::iota(order.begin(), order.end(), Index{0});
        const auto rank = [&](Index i) { return bySize ? std::fabs(e.values[static_cast<size_t>(i)]) : e.values[static_cast<size_t>(i)]; };
        std::sort(order.begin(), order.end(), [&](Index i, Index j) { return rank(i) > rank(j); });
        const Index want = std::min(k, size);
        Index good = 0;
        while (good < want && std::fabs(beta * e.vectors(size - 1, order[static_cast<size_t>(good)])) <= o.tolerance * std::max(std::fabs(e.values[static_cast<size_t>(order[static_cast<size_t>(good)])]), 1e-300)) ++good;
        const bool end = good >= want || size < m || size == space || rounds >= o.most;
        const Index keep = end ? want : std::min(size - 1, std::max(k + good / 2 + 8, (k + m) / 2));
        Dense S(size, keep), X(n, keep);
        for (Index c = 0; c < keep; ++c) std::copy(e.vectors.col(order[static_cast<size_t>(c)]), e.vectors.col(order[static_cast<size_t>(c)]) + size, S.col(c));
        gemm(n, keep, size, 1, {V.a.data(), 1, n}, {S.a.data(), 1, size}, {X.a.data(), 1, n});
        if (end) {
            for (Index c = 0; c < keep; ++c) values.push_back(e.values[static_cast<size_t>(order[static_cast<size_t>(c)])]);
            // What B does not see of a direction is not held to anything above, and its
            // rounding error grows with each step by the ratio of T's entries. op makes
            // that part anew from the part B sees (Nour-Omid, Parlett, Ericsson, Jensen).
            if (bySize && P.b.n) {
                Vec made(static_cast<size_t>(n)), weighed(static_cast<size_t>(n));
                for (Index c = 0; c < keep; ++c) {
                    if (values[static_cast<size_t>(c)] == 0) continue;
                    op(X.col(c), made.data());
                    // Of length one again: lanczosAll takes these out of what it looks through next.
                    P.timesB(made.data(), weighed.data());
                    const double length = std::sqrt(std::max(dot(n, made.data(), weighed.data()), 0.0));
                    if (!(length > 0)) continue;
                    for (Index i = 0; i < n; ++i) X(i, c) = made[static_cast<size_t>(i)] / length;
                }
            }
            vectors = std::move(X);
            return;
        }
        std::copy(X.a.begin(), X.a.end(), V.a.begin());
        std::copy(V.col(m), V.col(m) + n, V.col(keep));
        std::fill(T.a.begin(), T.a.end(), 0.0);
        for (Index c = 0; c < keep; ++c) T(c, c) = e.values[static_cast<size_t>(order[static_cast<size_t>(c)])], P.timesB(V.col(c), BV.col(c));
        clean(V.col(keep), keep);
        if (!(place(keep) > 0.1) && !fresh(keep)) throw Failure("diverged", "eigs: the directions are lost");
        have = keep;  // the next column's products fill in what joins it to these
    }
}

/// Lanczos from one start sees one vector of a repeated eigenvalue, the others by
/// chance. So what is square to those found is searched for a better one, until
/// there is none.
Dense lanczosAll(const Problem& P, const Map& op, bool bySize, const EigenOptions& o, Index& rounds) {
    Vec values, more;
    Dense vectors, extra;
    lanczos(P, op, bySize, o, Dense(P.n, 0), values, vectors, rounds);
    const auto rank = [&](double v) { return bySize ? std::fabs(v) : v; };
    EigenOptions one = o;
    one.count = 1;
    for (Index tries = 0; tries < o.count && vectors.n == o.count && vectors.n < P.n; ++tries) {
        Index spent = 0;
        one.seed = o.seed + static_cast<uint64_t>(tries) + 1;
        lanczos(P, op, bySize, one, vectors, more, extra, spent);
        rounds += spent;
        size_t least = 0;
        for (size_t c = 1; c < values.size(); ++c)
            if (rank(values[c]) < rank(values[least])) least = c;
        if (more.empty() || !(rank(more[0]) > rank(values[least]) + 1e-8 * std::fabs(values[least]))) break;
        values[least] = more[0];
        std::copy(extra.a.begin(), extra.a.begin() + P.n, vectors.col(static_cast<Index>(least)));
    }
    return vectors;
}

/// Columns of S (n by k) with S' B S = 1, and as many as are independent. BS goes along.
Index orthonormal(Dense& S, Dense& BS) {
    const Index n = S.m, k = S.n;
    for (Index c = 0; c < k; ++c) {
        const double s = std::sqrt(std::max(dot(n, S.col(c), BS.col(c)), 0.0));
        if (s > 0) for (Index i = 0; i < n; ++i) S(i, c) /= s, BS(i, c) /= s;
    }
    Dense G(k, k);
    gemm(k, k, n, 1, {S.a.data(), n, 1}, {BS.a.data(), 1, n}, {G.a.data(), 1, k});
    const SymmetricEigen e = eigenSymmetric(G);
    Index from = 0;
    while (from < k && !(e.values[static_cast<size_t>(from)] > 1e-13 * e.values.back())) ++from;
    const Index kept = k - from;
    Dense C(k, kept), S1(n, kept), B1(n, kept);
    for (Index c = 0; c < kept; ++c)
        for (Index i = 0; i < k; ++i) C(i, c) = e.vectors(i, from + c) / std::sqrt(e.values[static_cast<size_t>(from + c)]);
    gemm(n, kept, k, 1, {S.a.data(), 1, n}, {C.a.data(), 1, k}, {S1.a.data(), 1, n});
    gemm(n, kept, k, 1, {BS.a.data(), 1, n}, {C.a.data(), 1, k}, {B1.a.data(), 1, n});
    S = std::move(S1), BS = std::move(B1);
    return kept;
}

EigenPairs lobpcg(const Problem& P, const Preconditioner* M, const EigenOptions& o) {
    if (o.which == "near") throw Failure("input", "eigs: lobpcg finds the smallest or the largest; 'near' is for lanczos");
    const double sign = o.which == "largest" ? -1 : 1;  // the largest of A are the smallest of -A
    // A few more than wanted: the last to settle are then not among those asked for.
    const Index n = P.n, k = std::min(n, o.count + std::min<Index>(std::max<Index>(2, o.count / 4), 8));
    Random random(o.seed);
    Dense X(n, k), AX(n, k), BX(n, k), D, AD, BD;  // D: the last steps
    for (double& v : X.a) v = random.next();
    Vec w(static_cast<size_t>(k)), r(static_cast<size_t>(n));
    const auto images = [&](const Dense& S, Dense& AS) {
        AS = Dense(n, S.n);
        for (Index c = 0; c < S.n; ++c) {
            P.timesA(S.col(c), AS.col(c));
            if (sign < 0) for (Index i = 0; i < n; ++i) AS(i, c) = -AS(i, c);
        }
    };
    const auto weigh = [&](const Dense& S, Dense& BS) {
        BS = Dense(n, S.n);
        for (Index c = 0; c < S.n; ++c) P.timesB(S.col(c), BS.col(c));
    };
    weigh(X, BX);
    if (orthonormal(X, BX) < k) throw Failure("diverged", "eigs: B is not positive definite, or the start is not of full rank");
    images(X, AX);
    Index step = 0;
    for (;; ++step) {
        // Of X alone first; then of X, the residuals W and the last steps D together.
        Dense S = X, BS;
        bool done = step > 0;
        if (step) {
            Dense W(n, k);
            Index open = 0;
            for (Index c = 0; c < k; ++c) {
                for (Index i = 0; i < n; ++i) r[static_cast<size_t>(i)] = AX(i, c) - w[static_cast<size_t>(c)] * BX(i, c);
                const double all = P.sizeA * norm2(n, X.col(c)) + std::fabs(w[static_cast<size_t>(c)]) * norm2(n, BX.col(c));
                const bool settled = norm2(n, r.data()) <= o.tolerance * all;
                if (!settled && c < o.count) done = false;
                if (settled) continue;
                if (M) M->apply(r.data(), W.col(open));
                else std::copy(r.begin(), r.end(), W.col(open));
                ++open;
            }
            if (done || step > o.most) break;
            S.a.insert(S.a.end(), W.a.begin(), W.a.begin() + open * n);
            S.a.insert(S.a.end(), D.a.begin(), D.a.end());
            S.n = k + open + D.n;
        }
        // W and D made square to X first: near the end they are almost along it.
        weigh(S, BS);
        if (step) {
            const Index rest = S.n - k;
            Dense G(k, rest);
            gemm(k, rest, n, 1, {BX.a.data(), n, 1}, {S.col(k), 1, n}, {G.a.data(), 1, k});
            gemm(n, rest, k, -1, {X.a.data(), 1, n}, {G.a.data(), 1, k}, {S.col(k), 1, n});
            gemm(n, rest, k, -1, {BX.a.data(), 1, n}, {G.a.data(), 1, k}, {BS.col(k), 1, n});
        }
        const Index all = orthonormal(S, BS);
        if (all < k) throw Failure("diverged", "eigs: lobpcg lost its directions");
        Dense AS, G(all, all);
        images(S, AS);
        gemm(all, all, n, 1, {S.a.data(), n, 1}, {AS.a.data(), 1, n}, {G.a.data(), 1, all});
        const SymmetricEigen e = eigenSymmetric(G);
        const Dense old = X, oldB = BX;
        const auto mix = [&](const Dense& from, Dense& to) {
            to = Dense(n, k);
            gemm(n, k, all, 1, {from.a.data(), 1, n}, {e.vectors.a.data(), 1, all}, {to.a.data(), 1, n});
        };
        mix(S, X), mix(BS, BX), mix(AS, AX);
        std::copy(e.values.begin(), e.values.begin() + k, w.begin());
        if (!step) continue;
        // The step: what of the new X is not along the old one.
        D = X;
        Dense C(k, k);
        gemm(k, k, n, 1, {oldB.a.data(), n, 1}, {X.a.data(), 1, n}, {C.a.data(), 1, k});
        gemm(n, k, k, -1, {old.a.data(), 1, n}, {C.a.data(), 1, k}, {D.a.data(), 1, n});
    }
    Dense out(n, o.count);
    std::copy(X.a.begin(), X.a.begin() + o.count * n, out.a.begin());
    return finish(P, std::move(out), step, o.tolerance);
}

}  // namespace

EigenPairs eigenPairs(const Csc& a, const Csc* b, const Preconditioner* M, const EigenOptions& o) {
    Problem P;
    P.a = wholeSymmetric(a, "eigs");
    P.n = a.n;
    if (b && b->n) {
        if (b->n != a.n) throw Failure("input", "eigs: A and B are of different sizes");
        P.b = wholeSymmetric(*b, "eigs");
    }
    P.sizeA = norm1(P.a), P.sizeB = P.b.n ? norm1(P.b) : 1;
    if (o.count < 1 || o.count > P.n) throw Failure("input", "eigs: " + std::to_string(o.count) + " pairs of a matrix of " + std::to_string(P.n));
    if (o.which != "smallest" && o.which != "largest" && o.which != "near") throw Failure("input", "eigs: which is 'smallest', 'largest' or 'near'");
    if (o.method == "lobpcg") return lobpcg(P, M, o);
    if (o.method != "lanczos") throw Failure("input", "eigs: the method is 'lanczos' or 'lobpcg'");

    Index rounds = 0;
    std::unique_ptr<Factor> f;
    Vec t(static_cast<size_t>(P.n));
    if (o.which == "largest") {
        if (P.b.n) {
            try {
                f = std::make_unique<SparseCholesky>(P.b);
            } catch (const Failure& e) {
                if (std::string(e.kind) == "input") throw;
                throw Failure("indefinite", "eigs: B is singular or has a negative eigenvalue; with a singular B the largest eigenvalues are infinite: ask for 'smallest' or 'near'", e.at);
            }
        }
        const Dense vectors = lanczosAll(P, [&](const double* x, double* y) {
            P.timesA(x, y);
            if (f) f->apply(y);
        }, false, o, rounds);
        return finish(P, vectors, rounds, o.tolerance);
    }

    // The largest of (A - s B)^-1 B are those next to s. For the smallest s lies below
    // them all, which the factorisation proves: Cholesky's exists only then.
    double s = o.near;
    const auto shifted = [&](double by) {
        if (P.b.n) return add(P.a, P.b, -by);
        Sparse one;
        one.m = one.n = P.n;
        for (int32_t i = 0; i < P.n; ++i) one.i.push_back(i), one.x.push_back(1), one.p.push_back(i + 1);
        return add(P.a, one, -by);
    };
    if (o.which == "near") {
        f = std::make_unique<SparseLU>(shifted(s));
    } else {
        double most = 0;
        for (Index j = 0; j < P.n; ++j)
            for (Index q = P.a.p[static_cast<size_t>(j)]; q < P.a.p[static_cast<size_t>(j) + 1]; ++q)
                if (P.a.i[static_cast<size_t>(q)] == j) most = std::max(most, std::fabs(P.a.x[static_cast<size_t>(q)]));
        const double unit = std::max(most + P.sizeA > 0 ? std::max(most, P.sizeA * 1e-3) / P.sizeB : 1, 1e-300);
        if (!std::isfinite(1e14 * unit)) throw Failure("input", "eigs: the matrix has entries that are too large, or not finite");
        s = 0;
        for (double back = 1e-6 * unit; !f; s = -back, back *= 30) {
            if (back > 1e14 * unit) throw Failure("indefinite", "eigs: no shift lies below all eigenvalues; is B positive definite?");
            try {
                f = std::make_unique<SparseCholesky>(shifted(s));
            } catch (const Failure& e) {
                if (std::string(e.kind) != "indefinite") throw;
                continue;
            }
            break;
        }
    }
    const Dense vectors = lanczosAll(P, [&](const double* x, double* y) {
        P.timesB(x, y);
        f->apply(y);
    }, true, o, rounds);
    if (!vectors.n) throw Failure("indefinite", "eigs: B is zero, so there is no finite eigenvalue");
    return finish(P, vectors, rounds, o.tolerance);
}

}  // namespace bro::linalg
