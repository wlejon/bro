// bro::linalg without script. Answers are known beforehand, or are put back
// together and compared.
//
//   kernels    the vector instructions agree with plain code, at every length
//   dense      factors of every size about a block solve what they are given
//   order      an elimination order is one, and keeps the fill of a grid low
//   sparse     Cholesky and LU agree with dense ones, and are reused for new values
//   iterates   each method gets there with each preconditioner that suits it
//   eigen      a few eigenpairs of a grid are those of its formula
//   bounded    least squares within bounds end where the slope says they should
//   refuses    what has no answer is a Failure of its kind
//   threads    one factor solves on several threads at a time
//
//   bro_linalg_test [part]    a part by its name, or all of them

#include "linalg/sparse.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using namespace bro::linalg;

namespace {

std::string gWhere;

[[noreturn]] void broken(const std::string& promise, const std::string& how) {
    std::printf("BROKEN  %s: %s\n        in %s\n", promise.c_str(), how.c_str(), gWhere.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}
#define PROMISE(name, cond, how) do { if (!(cond)) broken(name, how); } while (0)

using Vec = std::vector<double>;
size_t u(Index i) { return static_cast<size_t>(i); }

std::mt19937_64 gRandom(12345);
double any() { return std::uniform_real_distribution<double>(-1, 1)(gRandom); }
Vec anyVec(Index n) {
    Vec v(u(n));
    for (double& x : v) x = any();
    return v;
}
Dense anyDense(Index m, Index n) {
    Dense a(m, n);
    for (double& x : a.a) x = any();
    return a;
}
double apart(const Vec& a, const Vec& b) {
    double most = a.size() == b.size() ? 0 : INFINITY;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) most = std::max(most, std::fabs(a[i] - b[i]));
    return most;
}

Sparse grid(Index w, Index h, double wind = 0) {
    std::vector<int32_t> i, j;
    Vec x;
    const auto put = [&](Index a, Index b, double v) { i.push_back(static_cast<int32_t>(a)), j.push_back(static_cast<int32_t>(b)), x.push_back(v); };
    for (Index y = 0; y < h; ++y)
        for (Index c = 0; c < w; ++c) {
            const Index k = y * w + c;
            put(k, k, 4);
            if (c) put(k, k - 1, -1 - wind), put(k - 1, k, -1 + wind);
            if (y) put(k, k - w, -1), put(k - w, k, -1);
        }
    return fromTriplets(w * h, w * h, i.data(), j.data(), x.data(), static_cast<Index>(x.size()));
}
Sparse scattered(Index n, int each) {
    std::vector<int32_t> i, j;
    Vec x;
    for (Index c = 0; c < n; ++c) {
        i.push_back(static_cast<int32_t>((c + 1) % n)), j.push_back(static_cast<int32_t>(c)), x.push_back(3 + any());
        for (int k = 0; k < each; ++k) i.push_back(static_cast<int32_t>(gRandom() % static_cast<uint64_t>(n))), j.push_back(static_cast<int32_t>(c)), x.push_back(any());
    }
    return fromTriplets(n, n, i.data(), j.data(), x.data(), static_cast<Index>(x.size()));
}
Dense whole(const Sparse& s) {
    Dense a(s.m, s.n);
    for (Index j = 0; j < s.n; ++j)
        for (Index q = s.p[u(j)]; q < s.p[u(j) + 1]; ++q) a(s.i[u(q)], j) = s.x[u(q)];
    return a;
}

void solves(const Factor& f, const std::string& what) {
    const Vec x = anyVec(f.n);
    Vec b(u(f.n)), size(u(f.n)), got(u(f.n));
    for (const bool turned : {false, true}) {
        turned ? f.productT(x.data(), b.data(), size.data()) : f.product(x.data(), b.data(), size.data());
        const Trust t = f.solve(b.data(), got.data(), 1, turned);
        PROMISE(gWhere, t.backwardError < 1e-14, what + (turned ? ", turned" : "") + ": backward error " + std::to_string(t.backwardError * 1e16) + "e-16");
        PROMISE(gWhere, apart(got, x) <= 1e-13 * std::max(1.0, f.condition()), what + (turned ? ", turned" : "") + ": off by " + std::to_string(apart(got, x)) + " at a condition of " + std::to_string(f.condition()));
    }
}

void testKernels() {
    const Kernels &fast = kernels(), &plain = plainKernels();
    for (Index n = 0; n < 40; ++n) {
        const Vec x = anyVec(n), y = anyVec(n);
        PROMISE("kernels", std::fabs(fast.dot(n, x.data(), y.data()) - plain.dot(n, x.data(), y.data())) < 1e-14, "dot of " + std::to_string(n));
        Vec a = y, b = y;
        fast.axpy(n, 0.7, x.data(), a.data()), plain.axpy(n, 0.7, x.data(), b.data());
        PROMISE("kernels", apart(a, b) < 1e-15, "axpy of " + std::to_string(n));
        Vec x1 = x, x2 = x;
        fast.rotate(n, 0.6, 0.8, x1.data(), a.data()), plain.rotate(n, 0.6, 0.8, x2.data(), b.data());
        PROMISE("kernels", apart(a, b) < 1e-15 && apart(x1, x2) < 1e-15, "rotate of " + std::to_string(n));
    }
    for (const auto& [m, n, k] : {std::array<Index, 3>{1, 1, 1}, {13, 5, 3}, {24, 8, 300}, {131, 77, 263}}) {
        const Dense a = anyDense(m, k), b = anyDense(k, n);
        Dense c(m, n), d(m, n);
        gemm(m, n, k, 2, {a.a.data(), 1, m}, {b.a.data(), 1, k}, {c.a.data(), 1, m});
        for (Index j = 0; j < n; ++j)
            for (Index i = 0; i < m; ++i)
                for (Index q = 0; q < k; ++q) d(i, j) += 2 * a(i, q) * b(q, j);
        PROMISE("kernels", apart(c.a, d.a) < 1e-12, "a product of " + std::to_string(m) + ", " + std::to_string(k) + ", " + std::to_string(n) + " off by " + std::to_string(apart(c.a, d.a)));
    }
}

void testDense() {
    for (const Index n : {1, 2, 3, 15, 16, 17, 63, 64, 65, 130, 257}) {
        const std::string at = std::to_string(n);
        const Dense a = anyDense(n, n);
        solves(DenseLU(a), "LU " + at);
        Dense s(n, n);
        gemm(n, n, n, 1, {a.a.data(), n, 1}, {a.a.data(), 1, n}, {s.a.data(), 1, n});
        for (Index i = 0; i < n; ++i) s(i, i) += 1;
        solves(DenseCholesky(s), "Cholesky " + at);
        Dense h = a;
        for (Index j = 0; j < n; ++j)
            for (Index i = 0; i < n; ++i) h(i, j) = a(i, j) + a(j, i);
        solves(DenseLDLT(h), "LDLT " + at);
    }
}

void testOrder() {
    for (const auto& [w, h] : {std::pair<Index, Index>{1, 1}, {7, 1}, {20, 20}, {80, 80}}) {
        const Sparse a = grid(w, h);
        std::vector<int32_t> o = minimumDegree(a.n, a.p.data(), a.i.data());
        std::sort(o.begin(), o.end());
        bool each = o.size() == u(a.n);
        for (size_t i = 0; each && i < o.size(); ++i) each = o[i] == static_cast<int32_t>(i);
        PROMISE("order", each, "not every unknown is there once, " + std::to_string(w) + " by " + std::to_string(h));
    }
    const auto plan = planCholesky(grid(80, 80));
    PROMISE("order", plan->entries < 6400 * 45, "a grid of 80 by 80 has " + std::to_string(plan->entries) + " entries in its factor");
    // One that touches all, and parts that touch nothing.
    std::vector<int32_t> i, j;
    Vec x;
    for (int32_t k = 0; k < 500; ++k) i.push_back(k), j.push_back(k), x.push_back(600);
    for (int32_t k = 1; k < 400; ++k) i.push_back(0), j.push_back(k), x.push_back(1), i.push_back(k), j.push_back(0), x.push_back(1);
    const Sparse arrow = fromTriplets(500, 500, i.data(), j.data(), x.data(), static_cast<Index>(x.size()));
    PROMISE("order", planCholesky(arrow)->entries < 1500, "an arrow has " + std::to_string(planCholesky(arrow)->entries) + " entries in its factor");
}

void testSparse() {
    for (const auto& [w, h] : {std::pair<Index, Index>{1, 1}, {3, 2}, {17, 11}, {60, 60}, {150, 150}}) {
        const std::string at = std::to_string(w) + " by " + std::to_string(h);
        SparseCholesky c(grid(w, h));
        solves(c, "Cholesky, a grid of " + at);
        if (w * h < 200) PROMISE("sparse", std::fabs(c.logDeterminant() - DenseCholesky(whole(c.a)).logDeterminant()) < 1e-10, "the determinant of " + at);
        Sparse more = c.a;
        for (double& v : more.x) v *= v > 0 ? 1.5 : 1;
        PROMISE("sparse", c.refactor(more), "the same pattern is not known again");
        solves(c, "Cholesky refactored, " + at);
        const SparseCholesky again(more, c.plan);
        PROMISE("sparse", again.l == c.l, "a plan used twice gives two answers");
        solves(SparseLU(grid(w, h, 0.4)), "LU, a grid with wind of " + at);
    }
    for (const auto& [n, each] : {std::pair<Index, int>{1, 0}, {10, 2}, {200, 2}, {200, 20}, {2000, 2}}) {
        SparseLU f(scattered(n, each));
        const std::string at = std::to_string(n) + " with " + std::to_string(each) + " to a column";
        solves(f, "LU, " + at);
        Sparse more = f.a;
        for (double& v : more.x) v *= 1 + 1e-3 * any();
        PROMISE("sparse", f.refactor(more) && f.kept, "the pivots are not kept, " + at);
        solves(f, "LU refactored, " + at);
        for (double& v : more.x) v = any();
        PROMISE("sparse", f.refactor(more), "the same pattern is not known again");
        PROMISE("sparse", f.condition() > 0, "no condition");
        PROMISE("sparse", !f.refactor(scattered(n + 1, each)), "another pattern passes for the same");
    }
}

void testIterates() {
    const Sparse a = grid(50, 40);
    const Vec b = anyVec(a.n);
    for (const auto& [method, by] : {std::pair<const char*, const char*>{"cg", ""}, {"cg", "jacobi"}, {"cg", "ic"}, {"cg", "amg"}, {"minres", "ic"}, {"gmres", ""}, {"gmres", "ilu"}, {"bicgstab", ""}, {"bicgstab", "ilu"}}) {
        IterativeOptions o;
        o.method = method;
        const auto m = *by ? makePreconditioner(by, a) : nullptr;
        const IterativeResult r = iterate(a, b.data(), nullptr, m.get(), o);
        PROMISE("iterates", r.converged && r.trust.residual < 1e-9, std::string(method) + " " + by + ": " + std::to_string(r.iterations) + " steps, residual " + std::to_string(r.trust.residual * 1e9) + "e-9");
    }
    // Multigrid's steps hardly grow with the size.
    Index steps[2] = {0, 0};
    for (int k = 0; k < 2; ++k) {
        const Sparse g = grid(k ? 200 : 50, k ? 200 : 50);
        const Vec c = anyVec(g.n);
        steps[k] = iterate(g, c.data(), nullptr, makePreconditioner("amg", g).get(), {}).iterations;
    }
    PROMISE("iterates", steps[1] <= steps[0] * 2 && steps[1] < 60, "cg with amg takes " + std::to_string(steps[0]) + " steps for 2,500 and " + std::to_string(steps[1]) + " for 40,000");
}

void testEigen() {
    for (const auto& [w, h] : {std::pair<Index, Index>{25, 16}, {20, 20}}) {  // the square one has each twice
    const Sparse a = grid(w, h);
    Vec all;
    const double pi = std::acos(-1.0);
    for (Index p = 1; p <= w; ++p)
        for (Index q = 1; q <= h; ++q) all.push_back(4 - 2 * std::cos(static_cast<double>(p) * pi / static_cast<double>(w + 1)) - 2 * std::cos(static_cast<double>(q) * pi / static_cast<double>(h + 1)));
    std::sort(all.begin(), all.end());
    for (const auto& [method, which] : {std::pair<const char*, const char*>{"lanczos", "smallest"}, {"lanczos", "largest"}, {"lobpcg", "smallest"}, {"lobpcg", "largest"}}) {
        EigenOptions o;
        o.count = 5, o.method = method, o.which = which;
        const auto m = makePreconditioner("ic", a);
        const EigenPairs e = eigenPairs(a, nullptr, o.which == "smallest" ? m.get() : nullptr, o);
        const Vec want = o.which == "smallest" ? Vec(all.begin(), all.begin() + 5) : Vec(all.end() - 5, all.end());
        PROMISE("eigen", e.converged && apart(e.values, want) < 1e-7, std::string(method) + ", " + which + " of " + std::to_string(w) + " by " + std::to_string(h) + (e.converged ? "" : ", not converged") + ": off by " + std::to_string(apart(e.values, want)) + " after " + std::to_string(e.iterations));
    }
    }
    // A chain of springs with masses at every second place: what has none follows, so
    // it is a chain of half as many, and its eigenvalues are known.
    const Index n = 41;
    const double pi = std::acos(-1.0);
    std::vector<int32_t> i, j, k;
    Vec x, one;
    for (int32_t r = 0; r < n; ++r) {
        i.push_back(r), j.push_back(r), x.push_back(2);
        if (r) i.push_back(r), j.push_back(r - 1), x.push_back(-1), i.push_back(r - 1), j.push_back(r), x.push_back(-1);
        if (r % 2) k.push_back(r), one.push_back(1);
    }
    const Sparse chain = fromTriplets(n, n, i.data(), j.data(), x.data(), static_cast<Index>(x.size()));
    const Sparse mass = fromTriplets(n, n, k.data(), k.data(), one.data(), static_cast<Index>(one.size()));
    const auto known = [&](Index q) { return 1 - std::cos(static_cast<double>(q) * pi / 21); };
    const Csc b = mass.view();
    EigenOptions o;
    o.count = 4;
    EigenPairs e = eigenPairs(chain, &b, nullptr, o);
    PROMISE("eigen", e.converged && apart(e.values, {known(1), known(2), known(3), known(4)}) < 1e-9, "masses missing: off by " + std::to_string(apart(e.values, {known(1), known(2), known(3), known(4)})));
    o.count = 30;
    e = eigenPairs(chain, &b, nullptr, o);
    PROMISE("eigen", e.values.size() == 20 && std::fabs(e.values.back() - known(20)) < 1e-9, "20 masses have " + std::to_string(e.values.size()) + " eigenvalues, the last off by " + std::to_string(std::fabs(e.values.back() - known(20)) * 1e9) + "e-9");
    PROMISE("eigen", e.converged, "every one of the 20 fits A v = w B v");
}

void testBounded() {
    // The least is known by its conditions: a slope of zero between the bounds, inward at them.
    const double inf = INFINITY;
    for (const auto& [m, n, damp] : {std::tuple<Index, Index, double>{60, 40, 0}, {400, 300, 0}, {30, 50, 0}, {30, 50, 0.1}}) {
        std::vector<int32_t> i, j;
        Vec x;
        for (Index c = 0; c < n; ++c)
            for (int k = 0; k < 4; ++k) i.push_back(static_cast<int32_t>(gRandom() % static_cast<uint64_t>(m))), j.push_back(static_cast<int32_t>(c)), x.push_back(any() * (c % 7 ? 1 : 1000));
        const Sparse a = fromTriplets(m, n, i.data(), j.data(), x.data(), static_cast<Index>(x.size()));
        const Vec b = anyVec(m);
        Vec lo(u(n)), hi(u(n));
        for (Index c = 0; c < n; ++c) lo[u(c)] = c % 3 ? -0.05 * (1 + any()) : -inf, hi[u(c)] = c % 5 == 0 ? inf : c % 11 == 0 ? lo[u(c)] = 0.02 : 0.05 * (1 + any()) + 0.01;
        BoundedOptions o;
        o.damp = damp;
        const BoundedLeastSquares s = boundedLeastSquares(a, b.data(), lo.data(), hi.data(), o);
        const std::string at = std::to_string(m) + " by " + std::to_string(n) + ", damp " + std::to_string(damp);
        PROMISE("bounded", s.converged, at + ": not converged, optimality " + std::to_string(s.optimality * 1e9) + "e-9 after " + std::to_string(s.iterations));
        Vec r(u(m)), g(u(n));
        multiply(a, s.x.data(), r.data());
        for (size_t k = 0; k < r.size(); ++k) r[k] -= b[k];
        multiplyT(a, r.data(), g.data());
        Index held = 0;
        for (Index c = 0; c < n; ++c) {
            const size_t k = u(c);
            const double slope = (g[k] + damp * damp * s.x[k]) / (c % 7 ? 1 : 1000);
            PROMISE("bounded", s.x[k] >= lo[k] && s.x[k] <= hi[k], at + ": unknown " + std::to_string(c) + " is outside its range");
            held += s.active[k] != 0;
            const bool right = lo[k] == hi[k] || (s.active[k] == 0 ? std::fabs(slope) < 1e-7 : s.active[k] < 0 ? slope > -1e-7 : slope < 1e-7);
            PROMISE("bounded", right, at + ": unknown " + std::to_string(c) + " (" + std::to_string(s.active[k]) + ") has a slope of " + std::to_string(slope));
        }
        PROMISE("bounded", held > 0, at + ": no bound is reached, so this tests nothing");
    }
}

void refused(const char* kind, const std::string& what, const std::function<void()>& f) {
    std::string got = "an answer";
    try {
        f();
    } catch (const Failure& e) {
        got = e.kind;
    }
    PROMISE("refuses", got == kind, what + ": " + got + ", not " + kind);
}
void testRefuses() {
    Dense flat(3, 3);
    for (Index j = 0; j < 3; ++j)
        for (Index i = 0; i < 3; ++i) flat(i, j) = static_cast<double>((i + 1) * (j + 1));
    refused("singular", "a dense matrix of rank 1", [&] { DenseLU f(flat); });
    Sparse minus = grid(4, 4);
    for (double& v : minus.x) v = -v;
    refused("indefinite", "a negative matrix", [&] { SparseCholesky f(minus); });
    Sparse hole = grid(4, 4);
    for (Index q = hole.p[5]; q < hole.p[6]; ++q) hole.x[u(q)] = 0;
    refused("singular", "a column of zeros", [&] { SparseLU f(hole); });
    const int32_t p[3] = {0, 1, 2}, i[2] = {0, 5};
    const double x[2] = {1, 1};
    refused("input", "an entry outside", [&] { checkPattern({2, 2, p, i, x}, 3, 2, 2); });
    const Vec b(16, 1.0);
    refused("indefinite", "cg on a negative matrix", [&] { iterate(minus, b.data(), nullptr, nullptr, {}); });
}

void testThreads() {
    const SparseCholesky f(grid(60, 60));
    const Vec b = anyVec(f.n);
    std::vector<Vec> got(6, Vec(u(f.n)));
    std::vector<std::thread> all;
    for (Vec& x : got) all.emplace_back([&] { f.solve(b.data(), x.data(), 1); });
    for (std::thread& t : all) t.join();
    for (const Vec& x : got) PROMISE("threads", x == got[0], "two threads have two answers");
}

const std::vector<std::pair<std::string, void (*)()>> kParts = {
    {"kernels", testKernels}, {"dense", testDense}, {"order", testOrder}, {"sparse", testSparse},
    {"iterates", testIterates}, {"eigen", testEigen}, {"bounded", testBounded}, {"refuses", testRefuses}, {"threads", testThreads},
};

}  // namespace

int main(int argc, char** argv) {
    bool ran = false;
    for (const auto& [name, test] : kParts) {
        if (argc > 1 && name != argv[1]) continue;
        gWhere = name;
        try {
            test();
        } catch (const std::exception& e) {
            broken(name, std::string("an error got out: ") + e.what());
        }
        std::printf("kept    %s\n", name.c_str());
        std::fflush(stdout);
        ran = true;
    }
    if (!ran) std::printf("there is no part '%s'\n", argv[1]);
    return ran ? 0 : 1;
}
