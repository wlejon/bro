#include "linalg/sparse.h"

#include "util/parallel.h"

#include <algorithm>
#include <cmath>

namespace bro::linalg {

namespace {

constexpr int64_t kMost = 2'000'000'000;

std::string placeOf(Index i, Index j) { return "(" + std::to_string(i) + ", " + std::to_string(j) + ")"; }

}  // namespace

void checkPattern(const Csc& a, Index pn, Index in, Index xn) {
    if (a.m < 0 || a.n < 0 || a.m > kMost || a.n > kMost) throw Failure("input", "sparse: a matrix of " + std::to_string(a.m) + " by " + std::to_string(a.n));
    if (pn != a.n + 1 || a.p[0] != 0) throw Failure("input", "sparse: p needs the number of columns and one more, from 0");
    for (Index j = 0; j < a.n; ++j)
        if (a.p[j + 1] < a.p[j]) throw Failure("input", "sparse: p falls at column " + std::to_string(j), j);
    if (a.p[a.n] > in || a.p[a.n] > xn) throw Failure("input", "sparse: p speaks of " + std::to_string(a.p[a.n]) + " entries, and there are " + std::to_string(std::min(in, xn)));
    for (Index j = 0; j < a.n; ++j)
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q) {
            if (a.i[q] < 0 || a.i[q] >= a.m) throw Failure("input", "sparse: an entry at " + placeOf(a.i[q], j) + " is outside the matrix", j);
            if (q > a.p[j] && a.i[q] <= a.i[q - 1]) throw Failure("input", "sparse: the rows of column " + std::to_string(j) + " do not rise; bro.linalg.sparse puts entries in order", j);
        }
}

Sparse fromTriplets(Index m, Index n, const int32_t* row, const int32_t* col, const double* value, Index count) {
    if (m < 0 || n < 0 || m > kMost || n > kMost || count > kMost) throw Failure("input", "sparse: the matrix is too large");
    // By rows first, then the rows in order into columns, which leaves those sorted.
    std::vector<int32_t> at(static_cast<size_t>(m) + 1), cols(static_cast<size_t>(count));
    std::vector<double> vals(static_cast<size_t>(count));
    for (Index k = 0; k < count; ++k) {
        if (row[k] < 0 || row[k] >= m || col[k] < 0 || col[k] >= n) throw Failure("input", "sparse: an entry at " + placeOf(row[k], col[k]) + " is outside a matrix of " + std::to_string(m) + " by " + std::to_string(n), k);
        ++at[static_cast<size_t>(row[k]) + 1];
    }
    for (size_t r = 0; r < static_cast<size_t>(m); ++r) at[r + 1] += at[r];
    std::vector<int32_t> next(at.begin(), at.end() - 1);
    for (Index k = 0; k < count; ++k) {
        const auto q = static_cast<size_t>(next[static_cast<size_t>(row[k])]++);
        cols[q] = col[k], vals[q] = value[k];
    }
    Sparse out;
    out.m = m, out.n = n;
    out.p.assign(static_cast<size_t>(n) + 1, 0);
    std::vector<int32_t> last(static_cast<size_t>(n), -1);
    for (int32_t r = 0; r < m; ++r)
        for (int32_t q = at[static_cast<size_t>(r)]; q < at[static_cast<size_t>(r) + 1]; ++q)
            if (const auto j = static_cast<size_t>(cols[static_cast<size_t>(q)]); last[j] != r) last[j] = r, ++out.p[j + 1];
    for (size_t j = 0; j < static_cast<size_t>(n); ++j) out.p[j + 1] += out.p[j];
    out.i.resize(static_cast<size_t>(out.p.back()));
    out.x.resize(out.i.size());
    next.assign(out.p.begin(), out.p.end() - 1);
    std::fill(last.begin(), last.end(), -1);
    for (int32_t r = 0; r < m; ++r)
        for (int32_t q = at[static_cast<size_t>(r)]; q < at[static_cast<size_t>(r) + 1]; ++q) {
            const auto j = static_cast<size_t>(cols[static_cast<size_t>(q)]);
            if (last[j] == r) {
                out.x[static_cast<size_t>(next[j]) - 1] += vals[static_cast<size_t>(q)];
                continue;
            }
            last[j] = r;
            const auto to = static_cast<size_t>(next[j]++);
            out.i[to] = r, out.x[to] = vals[static_cast<size_t>(q)];
        }
    return out;
}

Sparse copyOf(const Csc& a) {
    Sparse out;
    out.m = a.m, out.n = a.n;
    out.p.assign(a.p, a.p + a.n + 1);
    out.i.assign(a.i, a.i + a.count());
    if (a.x) out.x.assign(a.x, a.x + a.count());
    return out;
}

Sparse transpose(const Csc& a) {
    Sparse t;
    t.m = a.n, t.n = a.m;
    const auto nnz = static_cast<size_t>(a.count());
    t.p.assign(static_cast<size_t>(a.m) + 1, 0);
    t.i.resize(nnz);
    if (a.x) t.x.resize(nnz);
    for (size_t q = 0; q < nnz; ++q) ++t.p[static_cast<size_t>(a.i[q]) + 1];
    for (size_t r = 0; r < static_cast<size_t>(a.m); ++r) t.p[r + 1] += t.p[r];
    std::vector<int32_t> next(t.p.begin(), t.p.end() - 1);
    for (Index j = 0; j < a.n; ++j)
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q) {
            const auto to = static_cast<size_t>(next[static_cast<size_t>(a.i[q])]++);
            t.i[to] = static_cast<int32_t>(j);
            if (a.x) t.x[to] = a.x[q];
        }
    return t;
}

Sparse add(const Csc& a, const Csc& b, double s) {
    if (a.m != b.m || a.n != b.n) throw Failure("input", "sparse: a sum of matrices of different sizes");
    Sparse out;
    out.m = a.m, out.n = a.n;
    out.p.reserve(static_cast<size_t>(a.n) + 1);
    out.i.reserve(static_cast<size_t>(a.count() + b.count()));
    out.x.reserve(out.i.capacity());
    for (Index j = 0; j < a.n; ++j) {
        Index q = a.p[j], r = b.p[j];
        while (q < a.p[j + 1] || r < b.p[j + 1]) {
            const Index i = q < a.p[j + 1] ? a.i[q] : a.m, k = r < b.p[j + 1] ? b.i[r] : a.m;
            out.i.push_back(static_cast<int32_t>(std::min(i, k)));
            out.x.push_back((i <= k ? a.x[q] : 0) + (k <= i ? s * b.x[r] : 0));
            q += i <= k, r += k <= i;
        }
        out.p.push_back(static_cast<int32_t>(out.i.size()));
    }
    return out;
}

Sparse product(const Csc& a, const Csc& b) {
    if (a.n != b.m) throw Failure("input", "sparse: a product of " + std::to_string(a.m) + " by " + std::to_string(a.n) + " and " + std::to_string(b.m) + " by " + std::to_string(b.n));
    constexpr Index kLot = 256;
    const Index lots = (b.n + kLot - 1) / kLot;
    struct Lot {
        std::vector<int32_t> i, count;
        std::vector<double> x;
    };
    std::vector<Lot> done(static_cast<size_t>(lots));
    util::parallelFor(done.size(), 1, [&](size_t k) {
        static thread_local std::vector<double> w;
        static thread_local std::vector<uint8_t> have;
        if (w.size() < static_cast<size_t>(a.m)) w.resize(static_cast<size_t>(a.m)), have.resize(static_cast<size_t>(a.m));
        Lot& out = done[k];
        for (Index j = static_cast<Index>(k) * kLot; j < std::min(b.n, static_cast<Index>(k + 1) * kLot); ++j) {
            const size_t from = out.i.size();
            for (Index q = b.p[j]; q < b.p[j + 1]; ++q) {
                const Index c = b.i[q];
                const double v = b.x[q];
                for (Index r = a.p[c]; r < a.p[c + 1]; ++r) {
                    const auto i = static_cast<size_t>(a.i[r]);
                    if (!have[i]) have[i] = 1, w[i] = 0, out.i.push_back(a.i[r]);
                    w[i] += a.x[r] * v;
                }
            }
            std::sort(out.i.begin() + static_cast<std::ptrdiff_t>(from), out.i.end());
            for (size_t q = from; q < out.i.size(); ++q) out.x.push_back(w[static_cast<size_t>(out.i[q])]), have[static_cast<size_t>(out.i[q])] = 0;
            out.count.push_back(static_cast<int32_t>(out.i.size() - from));
        }
    });
    int64_t all = 0;
    for (const Lot& l : done) all += static_cast<int64_t>(l.i.size());
    if (all > kMost) throw Failure("input", "sparse: the product has more entries than a matrix may");
    Sparse out;
    out.m = a.m, out.n = b.n;
    out.i.reserve(static_cast<size_t>(all)), out.x.reserve(static_cast<size_t>(all));
    for (const Lot& l : done) {
        out.i.insert(out.i.end(), l.i.begin(), l.i.end());
        out.x.insert(out.x.end(), l.x.begin(), l.x.end());
        for (const int32_t c : l.count) out.p.push_back(out.p.back() + c);
    }
    return out;
}

void multiply(const Csc& a, const double* x, double* y) {
    std::fill(y, y + a.m, 0.0);
    for (Index j = 0; j < a.n; ++j)
        if (const double v = x[j]; v != 0)
            for (Index q = a.p[j]; q < a.p[j + 1]; ++q) y[a.i[q]] += a.x[q] * v;
}

void multiplyT(const Csc& a, const double* x, double* y) {
    const auto lot = [&](size_t k) {
        for (Index j = static_cast<Index>(k) * 1024; j < std::min(a.n, static_cast<Index>(k + 1) * 1024); ++j) {
            double s = 0;
            for (Index q = a.p[j]; q < a.p[j + 1]; ++q) s += a.x[q] * x[a.i[q]];
            y[j] = s;
        }
    };
    const auto lots = static_cast<size_t>((a.n + 1023) / 1024);
    if (a.count() > 60'000) util::parallelFor(lots, 1, lot);
    else for (size_t k = 0; k < lots; ++k) lot(k);
}

double norm1(const Csc& a) {
    double most = 0;
    for (Index j = 0; j < a.n; ++j) {
        double s = 0;
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q) s += std::fabs(a.x[q]);
        if (!(s <= most)) most = s;
    }
    return most;
}

Sparse wholeSymmetric(const Csc& a, const char* what) {
    if (a.m != a.n) throw Failure("input", std::string(what) + ": the matrix is " + std::to_string(a.m) + " by " + std::to_string(a.n) + ", not square");
    bool above = false, below = false;
    double most = 0;
    for (Index j = 0; j < a.n; ++j)
        for (Index q = a.p[j]; q < a.p[j + 1]; ++q) {
            above |= a.i[q] < j, below |= a.i[q] > j;
            if (!std::isfinite(a.x[q])) throw Failure("input", std::string(what) + ": entry " + placeOf(a.i[q], j) + " is not a finite number", j);
            most = std::max(most, std::fabs(a.x[q]));
        }
    if (!above && !below) return copyOf(a);
    const Sparse t = transpose(a);
    if (above != below) {
        Sparse sum = add(a, t, 1);
        for (Index j = 0; j < a.n; ++j)
            for (Index q = sum.p[static_cast<size_t>(j)]; q < sum.p[static_cast<size_t>(j) + 1]; ++q)
                if (sum.i[static_cast<size_t>(q)] == j) sum.x[static_cast<size_t>(q)] /= 2;
        return sum;
    }
    // Whole: both halves are to say the same, but for rounding.
    Sparse mean = add(a, t, 1);
    const Sparse gap = add(a, t, -1);
    for (Index j = 0; j < a.n; ++j)
        for (Index q = gap.p[static_cast<size_t>(j)]; q < gap.p[static_cast<size_t>(j) + 1]; ++q)
            if (std::fabs(gap.x[static_cast<size_t>(q)]) > 1e-9 * most)
                throw Failure("input", std::string(what) + ": the matrix is not symmetric: entries " + placeOf(gap.i[static_cast<size_t>(q)], j) + " and " + placeOf(j, gap.i[static_cast<size_t>(q)]) + " differ", j);
    for (double& v : mean.x) v /= 2;
    return mean;
}

}  // namespace bro::linalg
