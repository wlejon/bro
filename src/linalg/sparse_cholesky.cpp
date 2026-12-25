// Sparse Cholesky by supernodes, multifrontal: each block of columns that share
// their rows is factored dense, and what it does to the columns after it is kept
// as one dense triangle that its parent in the elimination tree adds up.

#include "linalg/sparse.h"
#include "util/parallel.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <new>

namespace bro::linalg {

namespace {

size_t u(int64_t v) { return static_cast<size_t>(v); }

/// The tree of a symmetric pattern taken in an order: each column's parent is the
/// first row below its diagonal in the factor.
std::vector<int32_t> eliminationTree(const Sparse& a, const std::vector<int32_t>& order, const std::vector<int32_t>& at) {
    const auto n = static_cast<int32_t>(a.n);
    std::vector<int32_t> parent(u(n), -1), top(u(n), -1);
    for (int32_t k = 0; k < n; ++k)
        for (int32_t q = a.p[u(order[u(k)])]; q < a.p[u(order[u(k)]) + 1]; ++q)
            for (int32_t i = at[u(a.i[u(q)])]; i >= 0 && i < k;) {
                const int32_t up = top[u(i)];
                top[u(i)] = k;
                if (up < 0) parent[u(i)] = k;
                i = up;
            }
    return parent;
}

/// Children before parents, each subtree together: post[k] is the k-th.
std::vector<int32_t> postorder(const std::vector<int32_t>& parent) {
    const auto n = static_cast<int32_t>(parent.size());
    std::vector<int32_t> child(u(n), -1), beside(u(n), -1), out, stack;
    for (int32_t j = n - 1; j >= 0; --j)
        if (parent[u(j)] >= 0) beside[u(j)] = child[u(parent[u(j)])], child[u(parent[u(j)])] = j;
    out.reserve(u(n));
    for (int32_t r = 0; r < n; ++r) {
        if (parent[u(r)] >= 0) continue;
        stack.push_back(r);
        while (!stack.empty()) {
            const int32_t v = stack.back(), c = child[u(v)];
            if (c < 0) out.push_back(v), stack.pop_back();
            else child[u(v)] = beside[u(c)], stack.push_back(c);
        }
    }
    return out;
}

struct Group {
    int32_t first, columns;
    int64_t rows, held;  // held: entries that are not padding
};
int64_t entriesOf(int64_t columns, int64_t rows) { return columns * rows - columns * (columns - 1) / 2; }

}  // namespace

std::shared_ptr<const CholeskyPlan> planCholesky(const Sparse& a) {
    auto made = std::make_shared<CholeskyPlan>();
    CholeskyPlan& P = *made;
    const auto n = static_cast<int32_t>(a.n);
    P.n = n, P.p = a.p, P.i = a.i;
    P.order = minimumDegree(n, a.p.data(), a.i.data());
    P.at.resize(u(n));
    const auto turnRound = [&] {
        for (int32_t k = 0; k < n; ++k) P.at[u(P.order[u(k)])] = k;
    };
    turnRound();
    std::vector<int32_t> parent = eliminationTree(a, P.order, P.at);
    {
        const std::vector<int32_t> post = postorder(parent);
        std::vector<int32_t> order(u(n)), where(u(n)), up(u(n));
        for (int32_t k = 0; k < n; ++k) order[u(k)] = P.order[u(post[u(k)])], where[u(post[u(k)])] = k;
        for (int32_t k = 0; k < n; ++k) up[u(where[u(k)])] = parent[u(k)] < 0 ? -1 : where[u(parent[u(k)])];
        P.order = std::move(order), parent = std::move(up);
        turnRound();
    }

    // How many rows each column of the factor has.
    std::vector<int32_t> count(u(n), 1), mark(u(n), -1);
    for (int32_t k = 0; k < n; ++k) {
        mark[u(k)] = k;
        for (int32_t q = a.p[u(P.order[u(k)])]; q < a.p[u(P.order[u(k)]) + 1]; ++q)
            for (int32_t i = P.at[u(a.i[u(q)])]; i < k && mark[u(i)] != k; i = parent[u(i)]) ++count[u(i)], mark[u(i)] = k;
    }

    // Columns with the same rows go together, and small blocks into the next one up
    // where that adds few zeros.
    std::vector<Group> groups;
    for (int32_t j = 0; j < n;) {
        Group g{j, 1, count[u(j)], count[u(j)]};
        while (j + 1 < n && parent[u(j)] == j + 1 && count[u(j + 1)] == count[u(j)] - 1) ++j, ++g.columns, g.held += count[u(j)];
        ++j;
        while (!groups.empty()) {
            const Group& s = groups.back();
            const int32_t up = parent[u(s.first + s.columns - 1)];
            if (up < g.first || up >= g.first + g.columns) break;
            const int64_t columns = s.columns + g.columns, rows = s.columns + g.rows, all = entriesOf(columns, rows), held = s.held + g.held;
            const double empty = static_cast<double>(all - held) / static_cast<double>(all);
            if (!(columns <= 4 || (columns <= 16 && empty < 0.8) || (columns <= 48 && empty < 0.1) || empty < 0.05)) break;
            g = {s.first, static_cast<int32_t>(columns), rows, held};
            groups.pop_back();
        }
        groups.push_back(g);
    }

    const auto ns = static_cast<int32_t>(groups.size());
    std::vector<int32_t> super(u(n));
    P.parent.assign(u(ns), -1), P.children.resize(u(ns));
    P.rowAt.push_back(0), P.blockAt.push_back(0);
    for (int32_t s = 0; s < ns; ++s) {
        P.first.push_back(groups[u(s)].first);
        for (int32_t c = 0; c < groups[u(s)].columns; ++c) super[u(groups[u(s)].first + c)] = s;
    }
    P.first.push_back(n);
    std::fill(mark.begin(), mark.end(), -1);
    std::vector<int32_t> height(u(ns), 0);
    for (int32_t s = 0; s < ns; ++s) {
        const int32_t from = P.first[u(s)], to = P.first[u(s) + 1];
        const size_t start = P.rows.size();
        const auto take = [&](int32_t r) {
            if (r >= to && mark[u(r)] != s) mark[u(r)] = s, P.rows.push_back(r);
        };
        for (int32_t c = from; c < to; ++c) P.rows.push_back(c);
        for (int32_t c = from; c < to; ++c)
            for (int32_t q = a.p[u(P.order[u(c)])]; q < a.p[u(P.order[u(c)]) + 1]; ++q) take(P.at[u(a.i[u(q)])]);
        for (const int32_t c : P.children[u(s)]) {
            for (int64_t q = P.rowAt[u(c)] + P.first[u(c) + 1] - P.first[u(c)]; q < P.rowAt[u(c) + 1]; ++q) take(P.rows[u(q)]);
            height[u(s)] = std::max(height[u(s)], height[u(c)] + 1);
        }
        std::sort(P.rows.begin() + static_cast<std::ptrdiff_t>(start) + (to - from), P.rows.end());
        const auto rows = static_cast<int64_t>(P.rows.size() - start), columns = static_cast<int64_t>(to - from);
        P.rowAt.push_back(static_cast<int64_t>(P.rows.size()));
        P.blockAt.push_back(P.blockAt.back() + rows * columns);
        P.entries += entriesOf(columns, rows);
        P.work += static_cast<double>(columns) * static_cast<double>(rows) * static_cast<double>(rows) / 2;
        if (rows > columns) {
            P.parent[u(s)] = super[u(P.rows[start + u(columns)])];
            P.children[u(P.parent[u(s)])].push_back(s);
        }
        if (P.levels.size() <= u(height[u(s)])) P.levels.resize(u(height[u(s)]) + 1);
        P.levels[u(height[u(s)])].push_back(s);
    }
    P.into.assign(P.rows.size(), -1);
    for (int32_t s = 0; s < ns; ++s) {
        if (P.parent[u(s)] < 0) continue;
        const auto up = u(P.parent[u(s)]);
        int64_t there = P.rowAt[up];
        for (int64_t q = P.rowAt[u(s)] + P.first[u(s) + 1] - P.first[u(s)]; q < P.rowAt[u(s) + 1]; ++q) {
            while (P.rows[u(there)] < P.rows[u(q)]) ++there;
            P.into[u(q)] = static_cast<int32_t>(there - P.rowAt[up]);
        }
    }
    P.entry.assign(a.i.size(), -1);
    for (int32_t j = 0; j < n; ++j) {
        const int32_t c = P.at[u(j)], s = super[u(c)];
        const auto from = P.rows.begin() + P.rowAt[u(s)], to = P.rows.begin() + P.rowAt[u(s) + 1];
        for (int32_t q = a.p[u(j)]; q < a.p[u(j) + 1]; ++q) {
            const int32_t r = P.at[u(a.i[u(q)])];
            if (r < c) continue;
            P.entry[u(q)] = P.blockAt[u(s)] + (c - P.first[u(s)]) * static_cast<int64_t>(to - from) + (std::lower_bound(from, to, r) - from);
        }
    }
    return made;
}

SparseCholesky::SparseCholesky(Sparse whole, std::shared_ptr<const CholeskyPlan> use) : a(std::move(whole)), plan(std::move(use)) {
    n = a.n;
    if (!plan) plan = planCholesky(a);
    else if (plan->n != n || plan->p != a.p || plan->i != a.i) throw Failure("input", "cholesky: the plan is for another pattern");
    factor();
}

bool SparseCholesky::refactor(Sparse whole) {
    if (whole.n != n || whole.p != a.p || whole.i != a.i) return false;
    a = std::move(whole);
    valuesChanged();
    factor();
    return true;
}

void SparseCholesky::factor() {
    const CholeskyPlan& P = *plan;
    l.assign(u(P.blockAt.back()), 0.0);
    for (size_t q = 0; q < a.x.size(); ++q)
        if (P.entry[q] >= 0) l[u(P.entry[q])] = a.x[q];
    std::vector<std::vector<double>> left(u(P.supernodes()));  // each one's triangle, till its parent has it
    std::atomic<int64_t> bad{-1};
    std::atomic<bool> full{false};
    const auto one = [&](int32_t s) {
        const Index rows = static_cast<Index>(P.rowAt[u(s) + 1] - P.rowAt[u(s)]), columns = P.first[u(s) + 1] - P.first[u(s)], below = rows - columns;
        double* const block = l.data() + P.blockAt[u(s)];
        std::vector<double>& own = left[u(s)];
        own.assign(u(below * below), 0.0);
        for (const int32_t c : P.children[u(s)]) {
            std::vector<double>& from = left[u(c)];
            const Index skip = P.first[u(c) + 1] - P.first[u(c)], size = static_cast<Index>(P.rowAt[u(c) + 1] - P.rowAt[u(c)]) - skip;
            const int32_t* const into = P.into.data() + P.rowAt[u(c)] + skip;
            for (Index j = 0; j < size; ++j) {
                const double* const x = from.data() + j * size;
                const Index to = into[j];
                if (to < columns) {
                    double* const y = block + to * rows;
                    for (Index i = j; i < size; ++i) y[into[i]] += x[i];
                } else {
                    double* const y = own.data() + (to - columns) * below;
                    for (Index i = j; i < size; ++i) y[into[i] - columns] += x[i];
                }
            }
            std::vector<double>().swap(from);
        }
        if (const Index k = choleskyInPlace(columns, block, rows); k >= 0) {
            int64_t none = -1;
            bad.compare_exchange_strong(none, P.first[u(s)] + k);
            return;
        }
        if (!below) return;
        trsm(true, false, columns, below, {block, 1, rows}, {block + columns, rows, 1});
        gemm(below, below, columns, -1, {block + columns, 1, rows}, {block + columns, rows, 1}, {own.data(), 1, below}, true);
    };
    const auto guarded = [&](int32_t s) {  // nothing may leave a helper thread
        if (bad.load(std::memory_order_relaxed) >= 0 || full.load(std::memory_order_relaxed)) return;
        try {
            one(s);
        } catch (const std::bad_alloc&) {
            full.store(true);
        }
    };
    for (const std::vector<int32_t>& level : P.levels) {
        // Many small ones at once; a large one alone, on every core itself.
        std::vector<int32_t> small, large;
        for (const int32_t s : level) {
            const double rows = static_cast<double>(P.rowAt[u(s) + 1] - P.rowAt[u(s)]), columns = P.first[u(s) + 1] - P.first[u(s)];
            (rows * rows * columns > 4e6 ? large : small).push_back(s);
        }
        if (P.work > 1e6) util::parallelFor(small.size(), small.size() > 256 ? 16 : 1, [&](size_t k) { guarded(small[k]); });
        else for (const int32_t s : small) guarded(s);
        for (const int32_t s : large) guarded(s);
        if (full.load()) throw Failure("input", "cholesky: there is not enough memory for a factor of " + std::to_string(P.entries) + " entries");
        if (const int64_t k = bad.load(); k >= 0) {
            const Index at = P.order[u(k)];
            throw Failure("indefinite", "the matrix is not positive definite: it fails at row " + std::to_string(at) + ". 'lu' takes one that is not", at);
        }
    }
}

void SparseCholesky::apply(double* b) const {
    const CholeskyPlan& P = *plan;
    std::vector<double> x(u(n)), t(u(n)), y(u(n));
    for (Index k = 0; k < n; ++k) x[u(k)] = b[P.order[u(k)]];
    for (Index s = 0; s < P.supernodes(); ++s) {
        const Index rows = static_cast<Index>(P.rowAt[u(s) + 1] - P.rowAt[u(s)]), columns = P.first[u(s) + 1] - P.first[u(s)], below = rows - columns;
        const double* const block = l.data() + P.blockAt[u(s)];
        double* const own = x.data() + P.first[u(s)];
        trsm(true, false, columns, 1, {block, 1, rows}, {own, 1, columns});
        if (!below) continue;
        gemv(below, columns, block + columns, rows, own, t.data());
        const int32_t* const at = P.rows.data() + P.rowAt[u(s)] + columns;
        for (Index i = 0; i < below; ++i) x[u(at[i])] -= t[u(i)];
    }
    for (Index s = P.supernodes() - 1; s >= 0; --s) {
        const Index rows = static_cast<Index>(P.rowAt[u(s) + 1] - P.rowAt[u(s)]), columns = P.first[u(s) + 1] - P.first[u(s)], below = rows - columns;
        const double* const block = l.data() + P.blockAt[u(s)];
        double* const own = x.data() + P.first[u(s)];
        if (below) {
            const int32_t* const at = P.rows.data() + P.rowAt[u(s)] + columns;
            for (Index i = 0; i < below; ++i) t[u(i)] = x[u(at[i])];
            gemvT(below, columns, block + columns, rows, t.data(), y.data());
            for (Index j = 0; j < columns; ++j) own[j] -= y[u(j)];
        }
        trsm(false, false, columns, 1, {block, rows, 1}, {own, 1, columns});
    }
    for (Index k = 0; k < n; ++k) b[P.order[u(k)]] = x[u(k)];
}

void SparseCholesky::product(const double* x, double* out, double* size) const {
    std::fill(out, out + n, 0.0), std::fill(size, size + n, 0.0);
    for (Index j = 0; j < n; ++j)
        for (Index q = a.p[u(j)]; q < a.p[u(j) + 1]; ++q) {
            const double v = a.x[u(q)] * x[j];
            out[a.i[u(q)]] += v, size[a.i[u(q)]] += std::fabs(v);
        }
}

double SparseCholesky::logDeterminant() const {
    const CholeskyPlan& P = *plan;
    double sum = 0;
    for (Index s = 0; s < P.supernodes(); ++s) {
        const int64_t rows = P.rowAt[u(s) + 1] - P.rowAt[u(s)];
        for (int64_t c = 0; c < P.first[u(s) + 1] - P.first[u(s)]; ++c) sum += 2 * std::log(l[u(P.blockAt[u(s)] + c * (rows + 1))]);
    }
    return sum;
}

}  // namespace bro::linalg
