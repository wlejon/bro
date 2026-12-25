// Statistics of samples: moments, ranks, regression, tests; and the functions
// that read a range as a database.

#include "office/calc.h"
#include "office/calc_special.h"

#include <algorithm>
#include <functional>
#include <numeric>

namespace bro::office {

namespace {

using Args = std::span<Operand>;
constexpr CellError kNum = CellError::Num, kDiv = CellError::Div0, kNA = CellError::NA;

struct Moments {
    double n = 0, mean = 0, squares = 0;
};
Moments momentsOf(const std::vector<double>& v) {
    Moments m;
    for (const double x : v) {
        ++m.n;
        const double d = x - m.mean;
        m.mean += d / m.n;
        m.squares += d * (x - m.mean);
    }
    return m;
}

template <Operand (*Body)(const std::vector<double>&, const Moments&)>
Operand ofSample(Calc& calc, Args a) {
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a, v); bad.isError()) return bad;
    return Body(v, momentsOf(v));
}

double power(const std::vector<double>& v, double mean, double scale, int p) {
    double sum = 0;
    for (const double x : v) sum += std::pow((x - mean) / scale, p);
    return sum;
}

Operand aveDev(const std::vector<double>& v, const Moments& m) {
    if (v.empty()) return kNum;
    double sum = 0;
    for (const double x : v) sum += std::fabs(x - m.mean);
    return sum / m.n;
}
Operand devSq(const std::vector<double>& v, const Moments& m) { return v.empty() ? Operand(kNum) : Operand(m.squares); }
Operand skew(const std::vector<double>& v, const Moments& m) {
    if (m.n < 3 || m.squares == 0) return kDiv;
    return power(v, m.mean, std::sqrt(m.squares / (m.n - 1)), 3) * m.n / ((m.n - 1) * (m.n - 2));
}
Operand skewP(const std::vector<double>& v, const Moments& m) {
    if (m.n < 3 || m.squares == 0) return kDiv;
    return power(v, m.mean, std::sqrt(m.squares / m.n), 3) / m.n;
}
Operand kurt(const std::vector<double>& v, const Moments& m) {
    const double n = m.n;
    if (n < 4 || m.squares == 0) return kDiv;
    return power(v, m.mean, std::sqrt(m.squares / (n - 1)), 4) * n * (n + 1) / ((n - 1) * (n - 2) * (n - 3)) - 3 * (n - 1) * (n - 1) / ((n - 2) * (n - 3));
}

// The A functions: texts in cells count as 0, booleans as 0 and 1.
enum class All { Min, Max, Dev, DevP, Var, VarP };
template <All What>
Operand withTexts(Calc& calc, Args args) {
    std::vector<double> v;
    Scalar bad;
    for (const Operand& a : args) {
        calc.each(a, [&](const Item& i) {
            if (i.kind == CellKind::Error) bad = scalarOf(i);
            else if (i.kind != CellKind::String) v.push_back(i.num);
            else if (i.ref) v.push_back(0);
            else if (a.kind == Operand::Kind::One) {
                const Scalar n = toNumber(scalarOf(i), calc.book.date1904);
                if (n.isError()) bad = n;
                else v.push_back(n.num);
            }
            return !bad.isError();
        });
        if (bad.isError()) return bad;
    }
    if (What == All::Min) return v.empty() ? 0.0 : *std::min_element(v.begin(), v.end());
    if (What == All::Max) return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end());
    const Moments m = momentsOf(v);
    const double n = m.n - (What == All::Dev || What == All::Var ? 1 : 0);
    if (n <= 0) return kDiv;
    return What == All::Dev || What == All::DevP ? std::sqrt(m.squares / n) : m.squares / n;
}

template <bool Exclusive>
Operand percentRank(Calc& calc, Args a) {  // (range, x, digits)
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a.first(1), v); bad.isError()) return bad;
    const double x = numArg(a, 1), digits = std::trunc(numArg(a, 2, 3));
    if (v.empty() || digits < 1) return kNum;
    std::sort(v.begin(), v.end());
    if (x < v.front() || x > v.back()) return kNA;
    const auto at = std::lower_bound(v.begin(), v.end(), x);
    double place = static_cast<double>(at - v.begin());
    if (*at != x) place = place - 1 + (x - *(at - 1)) / (*at - *(at - 1));
    const auto n = static_cast<double>(v.size());
    const double r = Exclusive ? (place + 1) / (n + 1) : n == 1 ? 1 : place / (n - 1);
    const double unit = std::pow(10, digits);
    return std::floor(r * unit + 1e-9) / unit;
}

Operand modeMult(Calc& calc, Args a) {
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a, v); bad.isError()) return bad;
    std::unordered_map<double, size_t> counts;
    size_t most = 1;
    for (const double x : v) most = std::max(most, ++counts[x]);
    if (most < 2) return kNA;
    std::vector<double> out;
    for (const double x : v)
        if (size_t& n = counts[x]; n == most) {
            out.push_back(x);
            n = 0;
        }
    Grid g(static_cast<uint32_t>(out.size()), 1);
    for (size_t i = 0; i < out.size(); ++i) g.cells[i] = Scalar::number(out[i]);
    return g;
}

Operand trimMean(Calc& calc, Args a) {
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a.first(1), v); bad.isError()) return bad;
    const double part = numArg(a, 1);
    if (v.empty() || part < 0 || part >= 1) return kNum;
    std::sort(v.begin(), v.end());
    const auto cut = static_cast<size_t>(static_cast<double>(v.size()) * part / 2);
    return std::accumulate(v.begin() + static_cast<std::ptrdiff_t>(cut), v.end() - static_cast<std::ptrdiff_t>(cut), 0.0) / static_cast<double>(v.size() - 2 * cut);
}

Operand frequency(Calc& calc, Args a) {  // (data, upper limits)
    std::vector<double> v, bins;
    if (const Scalar bad = numbersOf(calc, a.first(1), v); bad.isError()) return bad;
    if (const Scalar bad = numbersOf(calc, a.subspan(1, 1), bins); bad.isError()) return bad;
    std::sort(v.begin(), v.end());
    Grid g(static_cast<uint32_t>(bins.size()) + 1, 1);
    // The limits may be in any order; each counts what is over the next lower one.
    std::vector<size_t> order(bins.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return bins[x] < bins[y]; });
    size_t done = 0;
    for (const size_t i : order) {
        const auto upto = static_cast<size_t>(std::upper_bound(v.begin(), v.end(), bins[i]) - v.begin());
        g.cells[i] = Scalar::number(static_cast<double>(upto - done));
        done = upto;
    }
    g.cells.back() = Scalar::number(static_cast<double>(v.size() - done));
    return g;
}

// ---- regression ----------------------------------------------------------------

// A numbers-only array; false and `bad` when something in it is not one.
bool matrixOf(Calc& calc, const Operand& o, std::vector<double>& out, uint32_t& rows, uint32_t& cols, Operand& bad) {
    const auto g = calc.grid(o);
    rows = g->rows;
    cols = g->cols;
    out.reserve(g->cells.size());
    for (const Scalar& s : g->cells) {
        if (s.kind != CellKind::Number) {
            bad = s.isError() ? Operand(s) : Operand(CellError::Value);
            return false;
        }
        out.push_back(s.num);
    }
    return true;
}

// Least squares by Householder reflections: columns that add nothing get 0, as
// LINEST gives them.
struct Regression {
    std::vector<double> x;  // by row, `terms` wide
    std::vector<double> y;
    uint32_t n = 0, terms = 0;  // the constant's term last, if there is one
    bool constant = true;
    bool down = true;  // observations run down
    std::vector<double> beta, error;
    double rss = 0, total = 0, df = 0;

    void solve() {
        std::vector<double> q = x, r = y;
        std::vector<uint8_t> live(terms, 0);
        std::vector<uint32_t> pivot;
        std::vector<double> scale(terms);
        for (uint32_t c = 0; c < terms; ++c)
            for (uint32_t i = 0; i < n; ++i) scale[c] += q[i * terms + c] * q[i * terms + c];
        uint32_t k = 0;
        std::vector<uint32_t> sequence;  // the constant first, so a constant column is the one left out
        if (constant) sequence.push_back(terms - 1);
        for (uint32_t c = 0; c < terms - (constant ? 1 : 0); ++c) sequence.push_back(c);
        for (const uint32_t c : sequence) {
            if (k >= n) break;
            double norm = 0;
            for (uint32_t i = k; i < n; ++i) norm += q[i * terms + c] * q[i * terms + c];
            if (norm <= scale[c] * 1e-20 || norm == 0) continue;
            norm = std::sqrt(norm);
            const double head = q[k * terms + c], alpha = head > 0 ? -norm : norm;
            std::vector<double> v(n - k);
            for (uint32_t i = k; i < n; ++i) v[i - k] = q[i * terms + c];
            v[0] -= alpha;
            double vv = 0;
            for (const double t : v) vv += t * t;
            const auto reflect = [&](double* at, uint32_t step) {
                double dot = 0;
                for (uint32_t i = 0; i < n - k; ++i) dot += v[i] * at[size_t{i} * step];
                for (uint32_t i = 0; i < n - k; ++i) at[size_t{i} * step] -= 2 * dot / vv * v[i];
            };
            for (uint32_t j = 0; j < terms; ++j) reflect(&q[size_t{k} * terms + j], terms);
            reflect(&r[k], 1);
            live[c] = 1;
            pivot.push_back(c);
            ++k;
        }
        beta.assign(terms, 0);
        error.assign(terms, 0);
        const auto at = [&](uint32_t i, uint32_t c) { return q[size_t{i} * terms + pivot[c]]; };
        for (uint32_t i = k; i-- > 0;) {
            double sum = r[i];
            for (uint32_t j = i + 1; j < k; ++j) sum -= at(i, j) * beta[pivot[j]];
            beta[pivot[i]] = sum / at(i, i);
        }
        rss = 0;
        for (uint32_t i = k; i < n; ++i) rss += r[i] * r[i];
        df = static_cast<double>(n) - k;
        double mean = 0;
        if (constant) mean = std::accumulate(y.begin(), y.end(), 0.0) / n;
        total = 0;
        for (const double t : y) total += (t - mean) * (t - mean);
        // The standard errors come from the inverse of R.
        for (uint32_t c = 0; c < k; ++c) {
            std::vector<double> col(k, 0);
            col[c] = 1 / at(c, c);
            for (uint32_t i = c; i-- > 0;) {
                double sum = 0;
                for (uint32_t j = i + 1; j <= c; ++j) sum -= at(i, j) * col[j];
                col[i] = sum / at(i, i);
            }
            for (uint32_t i = 0; i <= c; ++i) error[pivot[i]] += col[i] * col[i];
        }
        for (double& e : error) e = df > 0 ? std::sqrt(e * rss / df) : 0;
    }
};

// Reads (known ys, known xs, constant). `logs`: of the ys, for a curve.
bool readRegression(Calc& calc, Args a, bool constant, bool logs, Regression& g, Operand& bad) {
    uint32_t yr, yc, xr = 0, xc = 0;
    std::vector<double> xs;
    if (!matrixOf(calc, a[0], g.y, yr, yc, bad)) return false;
    if (logs)
        for (double& y : g.y) {
            if (y <= 0) {
                bad = kNum;
                return false;
            }
            y = std::log(y);
        }
    g.n = static_cast<uint32_t>(g.y.size());
    g.down = yc == 1 || yr != 1;
    if (given(a, 1)) {
        if (!matrixOf(calc, a[1], xs, xr, xc, bad)) return false;
    } else {
        xs.resize(g.n);
        std::iota(xs.begin(), xs.end(), 1.0);
        xr = yr;
        xc = yc;
    }
    uint32_t vars;
    if (xr == yr && xc == yc) vars = 1;
    else if (yc == 1 && xr == yr) vars = xc;
    else if (yr == 1 && xc == yc) vars = xr;
    else {
        bad = CellError::Ref;
        return false;
    }
    const bool across = vars > 1 && yr == 1 && yc > 1;
    g.constant = constant;
    g.terms = vars + (constant ? 1 : 0);
    g.x.assign(size_t{g.n} * g.terms, 1);
    for (uint32_t i = 0; i < g.n; ++i)
        for (uint32_t v = 0; v < vars; ++v) g.x[size_t{i} * g.terms + v] = across ? xs[size_t{v} * xc + i] : xs[size_t{i} * vars + v];
    g.solve();
    return true;
}

template <bool Curve>
Operand lineStats(Calc& calc, Args a) {  // LINEST and LOGEST
    Regression g;
    Operand bad;
    const bool constant = !given(a, 2) || numArg(a, 2) != 0;
    if (!readRegression(calc, a, constant, Curve, g, bad)) return bad;
    const uint32_t vars = g.terms - (constant ? 1 : 0), cols = vars + 1;
    const bool stats = numArg(a, 3) != 0;
    Grid out(stats ? 5 : 1, cols);
    for (Scalar& s : out.cells) s = Scalar::error(kNA);
    const auto shown = [&](double b) { return Scalar::number(Curve ? std::exp(b) : b); };
    for (uint32_t v = 0; v < vars; ++v) {
        out.at(0, vars - 1 - v) = shown(g.beta[v]);
        if (stats) out.at(1, vars - 1 - v) = Scalar::number(g.error[v]);
    }
    out.at(0, vars) = constant ? shown(g.beta[vars]) : Scalar::number(Curve ? 1 : 0);
    if (!stats) return out;
    if (constant) out.at(1, vars) = Scalar::number(g.error[vars]);
    const double explained = std::max(0.0, g.total - g.rss);
    out.at(2, 0) = Scalar::number(g.total == 0 ? 1 : explained / g.total);
    out.at(2, 1) = Scalar::number(g.df > 0 ? std::sqrt(g.rss / g.df) : 0);
    const double used = g.n - g.df - (constant ? 1 : 0);
    out.at(3, 0) = g.df > 0 && g.rss > 0 && used > 0 ? Scalar::number(explained / used / (g.rss / g.df)) : Scalar::error(kNum);
    out.at(3, 1) = Scalar::number(g.df);
    out.at(4, 0) = Scalar::number(explained);
    out.at(4, 1) = Scalar::number(g.rss);
    return out;
}

template <bool Curve>
Operand trend(Calc& calc, Args a) {  // (ys, xs, new xs, constant)
    Regression g;
    Operand bad;
    if (!readRegression(calc, a, !given(a, 3) || numArg(a, 3) != 0, Curve, g, bad)) return bad;
    const uint32_t vars = g.terms - (g.constant ? 1 : 0);
    std::vector<double> xs;
    uint32_t rows = 0, cols = 0;
    if (given(a, 2)) {
        if (!matrixOf(calc, a[2], xs, rows, cols, bad)) return bad;
    } else {
        const Operand& old = given(a, 1) ? a[1] : a[0];
        if (given(a, 1)) {
            if (!matrixOf(calc, old, xs, rows, cols, bad)) return bad;
        } else {
            calc.shape(old, rows, cols);
            xs.resize(g.n);
            std::iota(xs.begin(), xs.end(), 1.0);
        }
    }
    const bool one = vars == 1, down = g.down;
    if (!one && (down ? cols : rows) != vars) return CellError::Ref;
    Grid out(one ? rows : down ? rows : 1, one ? cols : down ? 1 : cols);
    for (size_t i = 0; i < out.cells.size(); ++i) {
        double y = g.constant ? g.beta[vars] : 0;
        for (uint32_t v = 0; v < vars; ++v) y += g.beta[v] * (one ? xs[i] : down ? xs[i * cols + v] : xs[size_t{v} * cols + i]);
        out.cells[i] = Scalar::number(Curve ? std::exp(y) : y);
    }
    return out;
}

// Pairs of numbers from two ranges of one size.
bool pairsOf(Calc& calc, const Operand& a, const Operand& b, std::vector<double>& x, std::vector<double>& y, Operand& bad) {
    const auto p = calc.grid(a), q = calc.grid(b);
    if (p->cells.size() != q->cells.size()) {
        bad = kNA;
        return false;
    }
    for (size_t i = 0; i < p->cells.size(); ++i) {
        for (const Scalar* s : {&p->cells[i], &q->cells[i]})
            if (s->isError()) {
                bad = *s;
                return false;
            }
        if (p->cells[i].kind != CellKind::Number || q->cells[i].kind != CellKind::Number) continue;
        x.push_back(p->cells[i].num);
        y.push_back(q->cells[i].num);
    }
    return true;
}

Operand steyx(Calc& calc, Args a) {
    std::vector<double> y, x;
    Operand bad;
    if (!pairsOf(calc, a[0], a[1], y, x, bad)) return bad;
    const Moments mx = momentsOf(x), my = momentsOf(y);
    double both = 0;
    for (size_t i = 0; i < x.size(); ++i) both += (x[i] - mx.mean) * (y[i] - my.mean);
    if (x.size() < 3 || mx.squares == 0) return kDiv;
    return std::sqrt((my.squares - both * both / mx.squares) / (mx.n - 2));
}

// ---- tests ---------------------------------------------------------------------

Operand tTest(Calc& calc, Args a) {  // (first, second, tails, kind)
    const double tails = std::trunc(numArg(a, 2)), kind = std::trunc(numArg(a, 3));
    if ((tails != 1 && tails != 2) || kind < 1 || kind > 3) return kNum;
    std::vector<double> x, y;
    double t, df;
    if (kind == 1) {
        Operand bad;
        if (!pairsOf(calc, a[0], a[1], x, y, bad)) return bad;
        for (size_t i = 0; i < x.size(); ++i) x[i] -= y[i];
        const Moments m = momentsOf(x);
        if (m.n < 2 || m.squares == 0) return kDiv;
        df = m.n - 1;
        t = m.mean / std::sqrt(m.squares / df / m.n);
    } else {
        if (const Scalar bad = numbersOf(calc, a.first(1), x); bad.isError()) return bad;
        if (const Scalar bad = numbersOf(calc, a.subspan(1, 1), y); bad.isError()) return bad;
        const Moments m = momentsOf(x), k = momentsOf(y);
        if (m.n < 2 || k.n < 2) return kDiv;
        const double u = m.squares / (m.n - 1) / m.n, v = k.squares / (k.n - 1) / k.n;
        if (kind == 2) {
            df = m.n + k.n - 2;
            t = (m.mean - k.mean) / std::sqrt((m.squares + k.squares) / df * (1 / m.n + 1 / k.n));
        } else {
            df = (u + v) * (u + v) / (u * u / (m.n - 1) + v * v / (k.n - 1));
            t = (m.mean - k.mean) / std::sqrt(u + v);
        }
        if (!std::isfinite(t)) return kDiv;
    }
    return studentTail(t, df) * tails / 2;
}

Operand fTest(Calc& calc, Args a) {
    std::vector<double> x, y;
    if (const Scalar bad = numbersOf(calc, a.first(1), x); bad.isError()) return bad;
    if (const Scalar bad = numbersOf(calc, a.subspan(1, 1), y); bad.isError()) return bad;
    const Moments m = momentsOf(x), k = momentsOf(y);
    if (m.n < 2 || k.n < 2 || m.squares == 0 || k.squares == 0) return kDiv;
    const double p = fisherTail(m.squares / (m.n - 1) / (k.squares / (k.n - 1)), m.n - 1, k.n - 1);
    return 2 * std::min(p, 1 - p);
}

Operand zTest(Calc& calc, Args a) {  // (range, mean, deviation)
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a.first(1), v); bad.isError()) return bad;
    const Moments m = momentsOf(v);
    if (v.empty()) return kNA;
    if (!given(a, 2) && m.n < 2) return kDiv;
    const double s = given(a, 2) ? numArg(a, 2) : std::sqrt(m.squares / (m.n - 1));
    if (s <= 0) return given(a, 2) ? kNum : kDiv;
    return normalCdf(-(m.mean - numArg(a, 1)) / (s / std::sqrt(m.n)));
}

Operand chiTest(Calc& calc, Args a) {  // (found, expected)
    const auto x = calc.grid(a[0]), e = calc.grid(a[1]);
    if (x->rows != e->rows || x->cols != e->cols || x->cells.size() < 2) return kNA;
    double sum = 0;
    for (size_t i = 0; i < x->cells.size(); ++i) {
        const Scalar &p = x->cells[i], &q = e->cells[i];
        if (p.isError()) return p;
        if (q.isError()) return q;
        if (p.kind != CellKind::Number || q.kind != CellKind::Number) continue;
        if (q.num == 0) return kDiv;
        if (q.num < 0) return kNum;
        sum += (p.num - q.num) * (p.num - q.num) / q.num;
    }
    const double df = x->rows > 1 && x->cols > 1 ? (x->rows - 1.0) * (x->cols - 1.0) : static_cast<double>(x->cells.size()) - 1;
    return gammaQ(df / 2, sum / 2);
}

template <bool Student>
Operand confidence(Calc&, Args a) {  // (alpha, deviation, size)
    const double al = numArg(a, 0), s = numArg(a, 1), n = std::trunc(numArg(a, 2));
    if (al <= 0 || al >= 1 || s <= 0 || n < 1) return kNum;
    if (Student && n < 2) return kDiv;
    return (Student ? studentInverseTail(al, n - 1) : -normalInverse(al / 2)) * s / std::sqrt(n);
}

Operand prob(Calc& calc, Args a) {  // (values, chances, from, to)
    std::vector<double> x, p;
    Operand bad;
    if (!pairsOf(calc, a[0], a[1], x, p, bad)) return bad;
    const double lo = numArg(a, 2), hi = numArg(a, 3, lo);
    double sum = 0, all = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        if (p[i] <= 0 || p[i] > 1) return kNum;
        all += p[i];
        if (x[i] >= lo && x[i] <= hi) sum += p[i];
    }
    return std::fabs(all - 1) > 1e-7 ? Operand(kNum) : Operand(sum);
}

// ---- databases -----------------------------------------------------------------

enum class Of { Sum, Average, Count, CountA, Get, Max, Min, Product, Dev, DevP, Var, VarP };

// (table with a header, column, criteria: a header and rows of which one must hold)
template <Of What>
Operand database(Calc& calc, Args a) {
    const auto t = calc.grid(a[0]), want = calc.grid(a[2]);
    if (t->rows < 1 || want->rows < 2) return CellError::Value;
    const auto column = [&](const std::string& name) {
        for (uint32_t c = 0; c < t->cols; ++c)
            if (foldCase(toText(t->at(0, c))) == name) return static_cast<int64_t>(c);
        return int64_t{-1};
    };
    int64_t field = -1;
    if (given(a, 1)) {
        const Scalar& f = a[1].one;
        field = f.kind == CellKind::Number ? static_cast<int64_t>(f.num) - 1 : column(foldCase(toText(f)));
        if (field < 0 || field >= t->cols) return CellError::Value;
    } else if (What != Of::Count && What != Of::CountA) {
        return CellError::Value;
    }
    struct Condition {
        uint32_t col;
        Criterion holds;
    };
    std::vector<std::vector<Condition>> rows;
    for (uint32_t r = 1; r < want->rows; ++r) {
        rows.emplace_back();
        for (uint32_t c = 0; c < want->cols; ++c) {
            Scalar s = want->at(r, c);
            if (s.kind == CellKind::Empty) continue;
            const int64_t col = column(foldCase(toText(want->at(0, c))));
            if (col < 0) continue;
            // Here a text means all that begin with it.
            if (s.kind == CellKind::String && s.str.find_first_of("=<>*?") == std::string::npos) s.str += '*';
            rows.back().push_back({static_cast<uint32_t>(col), Criterion(s, calc.book.date1904)});
        }
    }
    std::vector<double> v;
    double filled = 0, met = 0;
    Scalar got;
    for (uint32_t r = 1; r < t->rows; ++r) {
        const bool yes = std::any_of(rows.begin(), rows.end(), [&](const std::vector<Condition>& all) {
            return std::all_of(all.begin(), all.end(), [&](const Condition& k) {
                const Scalar& s = t->at(r, k.col);
                return k.holds(s.kind, s.num, s.str);
            });
        });
        if (!yes) continue;
        ++met;
        if (field < 0) continue;
        const Scalar& s = t->at(r, static_cast<uint32_t>(field));
        if (s.kind == CellKind::Empty) continue;
        if (s.isError() && What != Of::Count && What != Of::CountA) return s;
        ++filled;
        got = s;
        if (s.kind == CellKind::Number) v.push_back(s.num);
    }
    const Moments m = momentsOf(v);
    switch (What) {
        case Of::Sum: return std::accumulate(v.begin(), v.end(), 0.0);
        case Of::Average: return v.empty() ? Operand(kDiv) : Operand(m.mean);
        case Of::Count: return field < 0 ? met : m.n;
        case Of::CountA: return field < 0 ? met : filled;
        case Of::Get: return met == 0 || filled == 0 ? Operand(CellError::Value) : met > 1 ? Operand(kNum) : Operand(got);
        case Of::Max: return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end());
        case Of::Min: return v.empty() ? 0.0 : *std::min_element(v.begin(), v.end());
        case Of::Product: return v.empty() ? 0.0 : std::accumulate(v.begin(), v.end(), 1.0, std::multiplies<>());
        case Of::Dev: return m.n < 2 ? Operand(kDiv) : Operand(std::sqrt(m.squares / (m.n - 1)));
        case Of::DevP: return m.n < 1 ? Operand(kDiv) : Operand(std::sqrt(m.squares / m.n));
        case Of::Var: return m.n < 2 ? Operand(kDiv) : Operand(m.squares / (m.n - 1));
        case Of::VarP: return m.n < 1 ? Operand(kDiv) : Operand(m.squares / m.n);
    }
    return CellError::Value;
}

const FunctionEntry kStatistics[] = {
    {"AVEDEV", {"r", 1, 255, false}, ofSample<aveDev>},
    {"DEVSQ", {"r", 1, 255, false}, ofSample<devSq>},
    {"SKEW", {"r", 1, 255, false}, ofSample<skew>},
    {"SKEW.P", {"r", 1, 255, false}, ofSample<skewP>},
    {"KURT", {"r", 1, 255, false}, ofSample<kurt>},
    {"MINA", {"r", 1, 255, false}, withTexts<All::Min>},
    {"MAXA", {"r", 1, 255, false}, withTexts<All::Max>},
    {"STDEVA", {"r", 1, 255, false}, withTexts<All::Dev>},
    {"STDEVPA", {"r", 1, 255, false}, withTexts<All::DevP>},
    {"VARA", {"r", 1, 255, false}, withTexts<All::Var>},
    {"VARPA", {"r", 1, 255, false}, withTexts<All::VarP>},
    {"PERCENTRANK", {"rnn", 2, 3, false}, percentRank<false>},
    {"PERCENTRANK.INC", {"rnn", 2, 3, false}, percentRank<false>},
    {"PERCENTRANK.EXC", {"rnn", 2, 3, false}, percentRank<true>},
    {"MODE.MULT", {"r", 1, 255, true}, modeMult},
    {"TRIMMEAN", {"rn", 2, 2, false}, trimMean},
    {"FREQUENCY", {"r", 2, 2, true}, frequency},
    {"STANDARDIZE", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         return numArg(a, 2) <= 0 ? Operand(kNum) : Operand((numArg(a, 0) - numArg(a, 1)) / numArg(a, 2));
     }},
    {"FISHER", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand {
         return std::fabs(numArg(a, 0)) >= 1 ? Operand(kNum) : Operand(std::atanh(numArg(a, 0)));
     }},
    {"FISHERINV", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return std::tanh(numArg(a, 0)); }},
    {"LINEST", {"aabb", 1, 4, true}, lineStats<false>},
    {"LOGEST", {"aabb", 1, 4, true}, lineStats<true>},
    {"TREND", {"aaab", 1, 4, true}, trend<false>},
    {"GROWTH", {"aaab", 1, 4, true}, trend<true>},
    {"FORECAST.LINEAR", {"nrr", 3, 3, false}, [](Calc& c, Args a) -> Operand { return findFunction("FORECAST")->body(c, a); }},
    {"STEYX", {"r", 2, 2, false}, steyx},
    {"T.TEST", {"rrnn", 4, 4, false}, tTest},
    {"TTEST", {"rrnn", 4, 4, false}, tTest},
    {"F.TEST", {"r", 2, 2, false}, fTest},
    {"FTEST", {"r", 2, 2, false}, fTest},
    {"Z.TEST", {"rnn", 2, 3, false}, zTest},
    {"ZTEST", {"rnn", 2, 3, false}, zTest},
    {"CHISQ.TEST", {"r", 2, 2, false}, chiTest},
    {"CHITEST", {"r", 2, 2, false}, chiTest},
    {"CONFIDENCE", {"nnn", 3, 3, false}, confidence<false>},
    {"CONFIDENCE.NORM", {"nnn", 3, 3, false}, confidence<false>},
    {"CONFIDENCE.T", {"nnn", 3, 3, false}, confidence<true>},
    {"PROB", {"rrnn", 3, 4, false}, prob},
    {"DSUM", {"rsr", 3, 3, false}, database<Of::Sum>},
    {"DAVERAGE", {"rsr", 3, 3, false}, database<Of::Average>},
    {"DCOUNT", {"rsr", 3, 3, false}, database<Of::Count>},
    {"DCOUNTA", {"rsr", 3, 3, false}, database<Of::CountA>},
    {"DGET", {"rsr", 3, 3, false}, database<Of::Get>},
    {"DMAX", {"rsr", 3, 3, false}, database<Of::Max>},
    {"DMIN", {"rsr", 3, 3, false}, database<Of::Min>},
    {"DPRODUCT", {"rsr", 3, 3, false}, database<Of::Product>},
    {"DSTDEV", {"rsr", 3, 3, false}, database<Of::Dev>},
    {"DSTDEVP", {"rsr", 3, 3, false}, database<Of::DevP>},
    {"DVAR", {"rsr", 3, 3, false}, database<Of::Var>},
    {"DVARP", {"rsr", 3, 3, false}, database<Of::VarP>},
};

}  // namespace

Scalar numbersOf(Calc& calc, std::span<Operand> args, std::vector<double>& out) {
    Scalar bad;
    for (const Operand& a : args) {
        calc.each(a, [&](const Item& i) {
            if (i.kind == CellKind::Error) {
                bad = scalarOf(i);
            } else if (i.kind == CellKind::Number) {
                out.push_back(i.num);
            } else if (!i.ref && a.kind == Operand::Kind::One) {
                const Scalar n = toNumber(scalarOf(i), calc.book.date1904);
                if (n.isError()) bad = n;
                else out.push_back(n.num);
            }
            return !bad.isError();
        });
        if (bad.isError()) break;
    }
    return bad;
}

std::span<const FunctionEntry> statisticFunctions() { return kStatistics; }

}  // namespace bro::office
