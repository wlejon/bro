// Coercions, criteria, the table of functions, and the functions that take many
// values together: sums, statistics and logic.

#include "office/calc.h"
#include "util/from_chars.h"

#include <algorithm>
#include <charconv>
#include <functional>
#include <numbers>
#include <numeric>

namespace bro::office {

// ---- coercions -----------------------------------------------------------------

bool textToNumber(std::string_view s, bool date1904, double& out) {
    const auto trim = [&] {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    };
    trim();
    if (s.empty()) return false;
    double sign = 1, scale = 1;
    std::string_view body = s;
    if (body.size() > 2 && body.front() == '(' && body.back() == ')') {  // an accountant's minus
        sign = -1;
        body = body.substr(1, body.size() - 2);
    }
    for (bool more = true; more && !body.empty();) {
        more = false;
        if (body.front() == '-' || body.front() == '+') {
            if (body.front() == '-') sign = -sign;
            body.remove_prefix(1);
            more = body.empty() || (body.front() != '-' && body.front() != '+');
        } else if (body.front() == '$') {
            body.remove_prefix(1);
            more = true;
        }
    }
    if (!body.empty() && body.back() == '%') {
        scale = 0.01;
        body.remove_suffix(1);
    }
    std::string plain;
    int since = -1;  // digits since the last thousands comma
    bool point = false;
    bool good = !body.empty();
    for (const char c : body) {
        if (c == ',' && !point) {
            good = good && !plain.empty() && (since < 0 || since == 3);
            since = 0;
            continue;
        }
        if (c == '.' || c == 'e' || c == 'E') {
            good = good && (point || since < 0 || since == 3);
            point = true;
        } else if (since >= 0 && !point) {
            ++since;
        }
        plain += c;
    }
    good = good && (point || since < 0 || since == 3);
    if (good && (plain[0] == '.' || (plain[0] >= '0' && plain[0] <= '9'))) {
        double v = 0;
        const auto r = util::from_chars(plain.data(), plain.data() + plain.size(), v);
        if (r.ec == std::errc{} && r.ptr == plain.data() + plain.size()) {
            out = sign * v * scale;
            return true;
        }
    }
    if (parseIsoDate(s, date1904, out)) return true;
    // h:mm(:ss) and m/d/yyyy, the forms an English Excel reads.
    int n[3] = {}, count = 0;
    char between = 0;
    size_t p = 0;
    while (p < s.size() && count < 3) {
        const auto r = std::from_chars(s.data() + p, s.data() + s.size(), n[count]);
        if (r.ec != std::errc{} || n[count] < 0) return false;
        ++count;
        p = static_cast<size_t>(r.ptr - s.data());
        if (p == s.size()) break;
        if ((s[p] != ':' && s[p] != '/') || (between && s[p] != between)) break;
        between = s[p++];
    }
    double day = 0;
    std::string_view rest = s.substr(p);
    if (between == '/' && count == 3) {
        const int year = n[2] < 30 ? n[2] + 2000 : n[2] < 100 ? n[2] + 1900 : n[2];
        if (n[0] < 1 || n[0] > 12 || n[1] < 1 || n[1] > 31 || year < 1900 || year > 9999) return false;
        day = dateToSerial(year, n[0], n[1], date1904);
        if (rest.empty()) {
            out = day;
            return true;
        }
        double time = 0;
        if (rest[0] != ' ' || !textToNumber(rest.substr(1), date1904, time) || time < 0 || time >= 1) return false;
        out = day + time;
        return true;
    }
    if (between != ':' || count < 2) return false;
    if (!rest.empty()) {
        const std::string half = foldCase(rest);
        if ((half != " am" && half != " pm") || n[0] < 1 || n[0] > 12) return false;
        n[0] = n[0] % 12 + (half == " pm" ? 12 : 0);
    }
    if (n[1] > 59 || n[2] > 59) return false;
    out = (n[0] * 3600.0 + n[1] * 60.0 + n[2]) / 86400.0;
    return true;
}

Scalar toNumber(const Scalar& s, bool date1904) {
    switch (s.kind) {
        case CellKind::Empty: return Scalar::number(0);
        case CellKind::Bool: return Scalar::number(s.num);
        case CellKind::String: {
            double v = 0;
            return textToNumber(s.str, date1904, v) ? Scalar::number(v) : Scalar::error(CellError::Value);
        }
        default: return s;
    }
}

std::string toText(const Scalar& s) {
    switch (s.kind) {
        case CellKind::Empty: return {};
        case CellKind::Bool: return s.num != 0 ? "TRUE" : "FALSE";
        case CellKind::String: return s.str;
        case CellKind::Error: return cellErrorText(s.why());
        case CellKind::Number: break;
    }
    return formatNumber(s.num, {}, false);
}

int compareScalars(const Scalar& a, const Scalar& b) {
    const auto rank = [](CellKind k) { return k == CellKind::Number ? 0 : k == CellKind::String ? 1 : k == CellKind::Bool ? 2 : 3; };
    // An empty cell is whatever it is compared with: 0, "" or FALSE.
    const CellKind ka = a.kind == CellKind::Empty ? (b.kind == CellKind::Empty ? CellKind::Number : b.kind) : a.kind;
    const CellKind kb = b.kind == CellKind::Empty ? ka : b.kind;
    if (rank(ka) != rank(kb)) return rank(ka) < rank(kb) ? -1 : 1;
    if (ka == CellKind::String) {
        const std::string x = foldCase(a.str), y = foldCase(b.str);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    return a.num < b.num ? -1 : a.num > b.num ? 1 : 0;
}

bool wildcardMatch(std::string_view p, std::string_view t) {
    const auto next = [](std::string_view s, size_t i) {  // past one character
        for (++i; i < s.size() && (static_cast<uint8_t>(s[i]) & 0xC0) == 0x80;) ++i;
        return i;
    };
    size_t i = 0, k = 0, star = std::string_view::npos, mark = 0;
    while (k < t.size()) {
        if (i < p.size() && p[i] == '*') {
            star = ++i;
            mark = k;
            continue;
        }
        if (i < p.size() && p[i] == '?') {
            ++i;
            k = next(t, k);
            continue;
        }
        const bool escaped = i + 1 < p.size() && p[i] == '~' && (p[i + 1] == '*' || p[i + 1] == '?' || p[i + 1] == '~');
        if (i < p.size() && p[i + (escaped ? 1 : 0)] == t[k]) {
            i += escaped ? 2 : 1;
            ++k;
            continue;
        }
        if (star == std::string_view::npos) return false;
        i = star;
        k = mark = next(t, mark);
    }
    while (i < p.size() && p[i] == '*') ++i;
    return i == p.size();
}

Criterion::Criterion(const Scalar& s, bool date1904) : want_(s) {
    if (s.kind == CellKind::Empty) want_ = Scalar::number(0);
    if (s.kind != CellKind::String) return;
    std::string_view t = s.str;
    const auto starts = [&](std::string_view op, Op as) {
        if (!t.starts_with(op)) return false;
        t.remove_prefix(op.size());
        op_ = as;
        return true;
    };
    if (!starts("<>", Op::Ne) && !starts("<=", Op::Le) && !starts(">=", Op::Ge) && !starts("<", Op::Lt) && !starts(">", Op::Gt))
        starts("=", Op::Eq);
    double v = 0;
    CellError e;
    const std::string low = foldCase(t);
    if (textToNumber(t, date1904, v)) {
        want_ = Scalar::number(v);
    } else if (low == "true" || low == "false") {
        want_ = Scalar::boolean(low == "true");
    } else if (parseCellError(t, e)) {
        want_ = Scalar::error(e);
    } else {
        want_ = Scalar::text(low);
        wild_ = (op_ == Op::Eq || op_ == Op::Ne) && low.find_first_of("*?~") != std::string::npos;
    }
}

bool Criterion::operator()(CellKind kind, double num, std::string_view str) const {
    bool same = false;
    int order = 0;
    bool comparable = kind == want_.kind;
    if (want_.kind == CellKind::String) {
        if (want_.str.empty()) {  // "=" is an empty cell, "" an empty text too, "<>" the others
            same = kind == CellKind::Empty || (kind == CellKind::String && str.empty());
            comparable = true;
        } else if (kind == CellKind::String) {
            const std::string low = foldCase(str);
            same = wild_ ? wildcardMatch(want_.str, low) : low == want_.str;
            order = low.compare(want_.str);
        }
    } else if (comparable) {
        same = num == want_.num;
        order = num < want_.num ? -1 : num > want_.num ? 1 : 0;
    } else if (kind == CellKind::String && want_.kind == CellKind::Number && op_ == Op::Eq) {
        double v = 0;  // a number kept as text counts as that number
        same = textToNumber(str, false, v) && v == want_.num;
    }
    switch (op_) {
        case Op::Eq: return same;
        case Op::Ne: return !same;
        case Op::Lt: return comparable && order < 0;
        case Op::Le: return comparable && order <= 0;
        case Op::Gt: return comparable && order > 0;
        case Op::Ge: return comparable && order >= 0;
    }
    return false;
}

// ---- the table -----------------------------------------------------------------

const FunctionEntry* findFunction(std::string_view name) {
    static const std::unordered_map<std::string_view, const FunctionEntry*> kAll = [] {
        std::unordered_map<std::string_view, const FunctionEntry*> all;
        for (const auto list : {mathFunctions(), scalarFunctions(), financeFunctions(), textDateFunctions(), lookupFunctions(),
                                distributionFunctions(), statisticFunctions(), engineeringFunctions(), bondFunctions(),
                                matrixFunctions(), arrayFunctions(), groupFunctions(), oddBondFunctions()})
            for (const FunctionEntry& f : list) all.emplace(f.name, &f);
        return all;
    }();
    const auto it = kAll.find(name);
    return it == kAll.end() ? nullptr : it->second;
}

const FunctionInfo* functionInfo(std::string_view name) {
    const FunctionEntry* f = findFunction(name);
    return f ? &f->info : nullptr;
}

namespace {

using Args = std::span<Operand>;

// The numbers of the arguments: texts and booleans in cells are passed over,
// given directly they count. The first error stops it.
template <typename F>
Scalar numbers(Calc& calc, Args args, F&& f) {
    Scalar bad;
    for (const Operand& a : args) {
        calc.each(a, [&](const Item& i) {
            if (i.kind == CellKind::Error) {
                bad = scalarOf(i);
                return false;
            }
            if (i.kind == CellKind::Number) {
                f(i.num);
            } else if (!i.ref && a.kind == Operand::Kind::One) {
                const Scalar n = toNumber(scalarOf(i), calc.book.date1904);
                if (n.isError()) {
                    bad = n;
                    return false;
                }
                f(n.num);
            }
            return true;
        });
        if (bad.isError()) return bad;
    }
    return bad;
}

Scalar collectNumbers(Calc& calc, Args args, std::vector<double>& out) {
    return numbers(calc, args, [&](double v) { out.push_back(v); });
}

Operand fold(const Scalar& bad, double v) { return bad.isError() ? Operand(bad) : Operand(v); }

struct Spread {
    double mean = 0, squares = 0;
    size_t n = 0;
};
Spread spreadOf(const std::vector<double>& v) {
    Spread s;
    for (const double x : v) {
        ++s.n;
        const double d = x - s.mean;
        s.mean += d / static_cast<double>(s.n);
        s.squares += d * (x - s.mean);
    }
    return s;
}

// 0 variance, 1 deviation; of a sample or of the whole population.
template <bool Root, bool Sample>
Operand variance(Calc& calc, Args args) {
    std::vector<double> v;
    if (const Scalar bad = collectNumbers(calc, args, v); bad.isError()) return bad;
    const Spread s = spreadOf(v);
    if (s.n < (Sample ? 2u : 1u)) return CellError::Div0;
    const double var = s.squares / static_cast<double>(s.n - (Sample ? 1 : 0));
    return Root ? std::sqrt(var) : var;
}

double quantile(const std::vector<double>& sorted, double at) {  // `at` counts from 0
    const auto i = static_cast<size_t>(at);
    const double part = at - static_cast<double>(i);
    return i + 1 < sorted.size() ? sorted[i] + part * (sorted[i + 1] - sorted[i]) : sorted[i];
}

template <bool Exclusive, bool Quarter>
Operand percentile(Calc& calc, Args args) {
    std::vector<double> v;
    if (const Scalar bad = collectNumbers(calc, args.first(1), v); bad.isError()) return bad;
    const double k = Quarter ? std::trunc(numArg(args, 1)) / 4 : numArg(args, 1);
    if (v.empty() || !(k >= 0 && k <= 1)) return CellError::Num;
    std::sort(v.begin(), v.end());
    const auto n = static_cast<double>(v.size());
    if (!Exclusive) return quantile(v, k * (n - 1));
    const double at = k * (n + 1) - 1;
    if (at < 0 || at > n - 1) return CellError::Num;
    return quantile(v, at);
}

template <bool Largest>
Operand nth(Calc& calc, Args args) {
    std::vector<double> v;
    if (const Scalar bad = collectNumbers(calc, args.first(1), v); bad.isError()) return bad;
    const double k = std::ceil(numArg(args, 1));
    if (k < 1 || k > static_cast<double>(v.size())) return CellError::Num;
    const auto i = static_cast<std::ptrdiff_t>(k) - 1;
    if (Largest) std::nth_element(v.begin(), v.begin() + i, v.end(), std::greater<>());
    else std::nth_element(v.begin(), v.begin() + i, v.end());
    return v[static_cast<size_t>(i)];
}

template <bool Average>
Operand rank(Calc& calc, Args args) {
    std::vector<double> v;
    if (const Scalar bad = collectNumbers(calc, args.subspan(1, 1), v); bad.isError()) return bad;
    const double x = numArg(args, 0);
    const bool up = numArg(args, 2) != 0;
    double before = 0, same = 0;
    for (const double y : v) {
        if (y == x) ++same;
        else if (up ? y < x : y > x) ++before;
    }
    if (same == 0) return CellError::NA;
    return Average ? before + (same + 1) / 2 : before + 1;
}

// Pairs of numbers from two ranges of one size.
bool pairs(Calc& calc, const Operand& a, const Operand& b, std::vector<double>& x, std::vector<double>& y, Operand& bad) {
    const auto p = calc.grid(a), q = calc.grid(b);
    if (p->cells.size() != q->cells.size()) {
        bad = CellError::NA;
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

enum class Fit { Slope, Intercept, Correlation, Rsq, CovarianceP, CovarianceS };
template <Fit What>
Operand fit(Calc& calc, Args args) {
    std::vector<double> x, y;
    Operand bad;
    constexpr bool known = What == Fit::Slope || What == Fit::Intercept || What == Fit::Rsq;  // (ys, xs)
    if (!pairs(calc, args[known ? 1 : 0], args[known ? 0 : 1], x, y, bad)) return bad;
    const auto n = static_cast<double>(x.size());
    if (x.empty() || (What == Fit::CovarianceS && x.size() < 2)) return CellError::Div0;
    const Spread sx = spreadOf(x), sy = spreadOf(y);
    double both = 0;
    for (size_t i = 0; i < x.size(); ++i) both += (x[i] - sx.mean) * (y[i] - sy.mean);
    if (What == Fit::CovarianceP) return both / n;
    if (What == Fit::CovarianceS) return both / (n - 1);
    if (sx.squares == 0) return CellError::Div0;
    if (What == Fit::Slope) return both / sx.squares;
    if (What == Fit::Intercept) return sy.mean - both / sx.squares * sx.mean;
    if (sy.squares == 0) return CellError::Div0;
    const double r = both / std::sqrt(sx.squares * sy.squares);
    return What == Fit::Rsq ? r * r : r;
}

Operand forecast(Calc& calc, Args args) {
    const Operand m = fit<Fit::Slope>(calc, args.subspan(1)), b = fit<Fit::Intercept>(calc, args.subspan(1));
    if (m.isError()) return m;
    return m.one.num * numArg(args, 0) + b.one.num;
}

double normalCdf(double z) { return 0.5 * std::erfc(-z / std::numbers::sqrt2); }

double normalInverse(double p) {
    double lo = -40, hi = 40;
    for (int i = 0; i < 100; ++i) {
        const double mid = (lo + hi) / 2;
        (normalCdf(mid) < p ? lo : hi) = mid;
    }
    return (lo + hi) / 2;
}

// Which of a function's (range, criterion) pairs from `first` on hold, by place.
// The ranges are cut after the last row any of them has.
struct Chosen {
    std::vector<uint8_t> yes;
    uint32_t rows = 0, cols = 0;
    Operand bad;
    bool failed = false;
    bool at(uint32_t r, uint32_t c) const { return r < rows && c < cols && yes[size_t{r} * cols + c]; }
};

Chosen choose(Calc& calc, Args args, size_t first, const Operand* sum) {
    Chosen k;
    const auto fail = [&](CellError e) {
        k.bad = e;
        k.failed = true;
        return k;
    };
    uint32_t rows = 0, cols = 0;
    for (size_t i = first; i + 1 < args.size(); i += 2) {
        uint32_t r, c;
        calc.shape(args[i], r, c);
        if (i == first) {
            rows = r;
            cols = c;
        } else if (r != rows || c != cols) {
            return fail(CellError::Value);
        }
        const auto cut = [&](const Operand& o) {
            if (o.kind == Operand::Kind::Refs && o.refs.size() == 1) {
                const Area a = calc.clip(o.refs[0]);
                k.rows = std::max(k.rows, a.r1 - a.r0 + 1);
                k.cols = std::max(k.cols, a.c1 - a.c0 + 1);
            } else {
                k.rows = std::max(k.rows, r);
                k.cols = std::max(k.cols, c);
            }
        };
        cut(args[i]);
        if (i == first && sum) cut(*sum);
    }
    k.rows = std::min(k.rows, rows);
    k.cols = std::min(k.cols, cols);
    if (uint64_t{k.rows} * k.cols > 100'000'000) return fail(CellError::Num);
    k.yes.assign(size_t{k.rows} * k.cols, 1);
    std::vector<uint8_t> now;
    for (size_t i = first; i + 1 < args.size(); i += 2) {
        const Scalar want = args[i + 1].missing() ? Scalar{} : args[i + 1].one;
        const Criterion holds(want, calc.book.date1904);
        now.assign(k.yes.size(), holds.acceptsEmpty() ? 1 : 0);
        calc.each(args[i], [&](const Item& it) {
            if (it.row < k.rows && it.col < k.cols)
                now[size_t{it.row} * k.cols + it.col] = holds(it.kind, it.num, it.str) ? 1 : 0;
            return true;
        });
        for (size_t j = 0; j < now.size(); ++j) k.yes[j] &= now[j];
    }
    return k;
}

enum class Over { Sum, Average, Min, Max };
template <Over What>
Operand overChosen(Calc& calc, const Operand& range, const Chosen& k) {
    if (k.failed) return k.bad;
    double sum = 0, n = 0, low = INFINITY, high = -INFINITY;
    Scalar bad;
    calc.each(range, [&](const Item& i) {
        if (!k.at(i.row, i.col)) return true;
        if (i.kind == CellKind::Error) {
            bad = scalarOf(i);
            return false;
        }
        if (i.kind != CellKind::Number) return true;
        sum += i.num;
        ++n;
        low = std::min(low, i.num);
        high = std::max(high, i.num);
        return true;
    });
    if (bad.isError()) return bad;
    if (What == Over::Sum) return sum;
    if (What == Over::Average) return n > 0 ? Operand(sum / n) : Operand(CellError::Div0);
    return n > 0 ? (What == Over::Min ? low : high) : 0.0;
}

// SUMIF(range, criterion, sum): the sum's range takes the first one's size.
template <Over What>
Operand ifOne(Calc& calc, Args args) {
    Operand over = args.size() > 2 && !args[2].missing() ? args[2] : args[0];
    if (over.kind == Operand::Kind::Refs && !over.refs.empty() && args[0].kind == Operand::Kind::Refs) {
        uint32_t rows, cols;
        calc.shape(args[0], rows, cols);
        Area& a = over.refs[0];
        a.r1 = std::min(a.r0 + rows - 1, kMaxRows - 1);
        a.c1 = std::min(a.c0 + cols - 1, kMaxCols - 1);
    }
    return overChosen<What>(calc, over, choose(calc, args.first(2), 0, &over));
}

template <Over What>
Operand ifMany(Calc& calc, Args args) {
    if (args.size() % 2 == 0) return CellError::Value;
    uint32_t r0, c0, r1, c1;
    calc.shape(args[0], r0, c0);
    calc.shape(args[1], r1, c1);
    if (r0 != r1 || c0 != c1) return CellError::Value;
    return overChosen<What>(calc, args[0], choose(calc, args, 1, &args[0]));
}

Operand countIf(Calc& calc, Args args) {
    if (args.size() % 2 != 0) return CellError::Value;
    if (args.size() == 2) {  // no need for a mask
        const Criterion holds(args[1].missing() ? Scalar{} : args[1].one, calc.book.date1904);
        double n = 0, seen = 0;
        calc.each(args[0], [&](const Item& i) {
            ++seen;
            if (holds(i.kind, i.num, i.str)) ++n;
            return true;
        });
        if (holds.acceptsEmpty()) {
            uint32_t rows, cols;
            calc.shape(args[0], rows, cols);
            n += static_cast<double>(rows) * cols - seen;
        }
        return n;
    }
    const Chosen k = choose(calc, args, 0, nullptr);
    if (k.failed) return k.bad;
    return static_cast<double>(std::count(k.yes.begin(), k.yes.end(), uint8_t{1}));
}

Operand sumProduct(Calc& calc, Args args) {
    std::vector<std::shared_ptr<const Grid>> g;
    for (const Operand& a : args) g.push_back(calc.grid(a));
    double sum = 0;
    for (size_t i = 0; i < g.size(); ++i) {
        // Ranges of one sheet are cut alike; others may end at different rows.
        if (g[i]->cols != g[0]->cols) return CellError::Value;
        uint32_t r0, c0, r, c;
        calc.shape(args[0], r0, c0);
        calc.shape(args[i], r, c);
        if (r != r0) return CellError::Value;
    }
    const size_t n = std::min_element(g.begin(), g.end(), [](const auto& a, const auto& b) {
                         return a->cells.size() < b->cells.size();
                     })->get()->cells.size();
    for (size_t i = 0; i < n; ++i) {
        double v = 1;
        for (const auto& k : g) {
            const Scalar& s = k->cells[i];
            if (s.isError()) return s;
            v *= s.kind == CellKind::Number ? s.num : 0;
        }
        sum += v;
    }
    return sum;
}

Operand aggregate(Calc& calc, int what, const std::vector<double>& v, double texts) {
    std::vector<double> sorted;
    const Spread s = spreadOf(v);
    const auto n = static_cast<double>(v.size());
    (void)calc;
    switch (what) {
        case 1: return v.empty() ? Operand(CellError::Div0) : Operand(s.mean);
        case 2: return n;
        case 3: return n + texts;
        case 4: return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end());
        case 5: return v.empty() ? 0.0 : *std::min_element(v.begin(), v.end());
        case 6: return v.empty() ? 0.0 : std::accumulate(v.begin(), v.end(), 1.0, std::multiplies<>());
        case 7: return n < 2 ? Operand(CellError::Div0) : Operand(std::sqrt(s.squares / (n - 1)));
        case 8: return n < 1 ? Operand(CellError::Div0) : Operand(std::sqrt(s.squares / n));
        case 9: return std::accumulate(v.begin(), v.end(), 0.0);
        case 10: return n < 2 ? Operand(CellError::Div0) : Operand(s.squares / (n - 1));
        case 11: return n < 1 ? Operand(CellError::Div0) : Operand(s.squares / n);
        default: return CellError::Value;
    }
}

// Other SUBTOTALs inside its range are not counted twice; from 101 on, neither
// are hidden rows.
Operand subtotal(Calc& calc, Args args) {
    int what = static_cast<int>(std::clamp(numArg(args, 0), 0.0, 1000.0));
    const bool visible = what > 100;
    if (visible) what -= 100;
    std::vector<double> v;
    double texts = 0;
    for (const Operand& o : args.subspan(1)) {
        if (o.kind != Operand::Kind::Refs) return CellError::Value;
        for (const Area& a : o.refs) {
            Scalar bad;
            calc.each(Operand(a), [&](const Item& i) {
                const Sheet& on = *calc.book.sheets[a.sheet];
                if (visible && on.rows[a.r0 + i.row].hidden) return true;
                const Cell* c = on.find(a.r0 + i.row, a.c0 + i.col);
                if (c && c->formula && foldCase(on.formulas[c->formula - 1].text).starts_with("subtotal(")) return true;
                if (i.kind == CellKind::Error && what != 2 && what != 3) {
                    bad = scalarOf(i);
                    return false;
                }
                if (i.kind == CellKind::Number) v.push_back(i.num);
                else ++texts;
                return true;
            });
            if (bad.isError()) return bad;
        }
    }
    return aggregate(calc, what, v, texts);
}

Operand mode(Calc& calc, Args args) {
    std::vector<double> v;
    if (const Scalar bad = collectNumbers(calc, args, v); bad.isError()) return bad;
    std::unordered_map<double, size_t> counts;
    size_t most = 1;
    for (const double x : v) most = std::max(most, ++counts[x]);
    if (most < 2) return CellError::NA;
    for (const double x : v)
        if (counts[x] == most) return x;
    return CellError::NA;
}

template <bool All, bool Odd>
Operand logic(Calc& calc, Args args) {
    bool any = false, all = true, odd = false, some = false;
    Scalar bad;
    for (const Operand& a : args) {
        calc.each(a, [&](const Item& i) {
            if (i.kind == CellKind::Error) {
                bad = scalarOf(i);
                return false;
            }
            double v = i.num;
            if (i.kind == CellKind::String) {
                if (i.ref || a.kind != Operand::Kind::One) return true;
                const std::string low = foldCase(i.str);
                if (low != "true" && low != "false") {
                    bad = Scalar::error(CellError::Value);
                    return false;
                }
                v = low == "true" ? 1 : 0;
            }
            some = true;
            any = any || v != 0;
            all = all && v != 0;
            odd = odd != (v != 0);
            return true;
        });
        if (bad.isError()) return bad;
    }
    if (!some) return CellError::Value;
    return Scalar::boolean(Odd ? odd : All ? all : any);
}

template <bool Lcm>
Operand divisor(Calc& calc, Args args) {
    double out = Lcm ? 1 : 0;
    bool wrong = false;
    const Scalar bad = numbers(calc, args, [&](double v) {
        v = std::trunc(v);
        if (v < 0 || v > 9e15) {
            wrong = true;
            return;
        }
        double a = out, b = v;
        while (b != 0) {
            const double t = std::fmod(a, b);
            a = b;
            b = t;
        }
        out = Lcm ? (a == 0 ? 0 : out / a * v) : a;
    });
    if (wrong) return CellError::Num;
    return fold(bad, out);
}

const FunctionEntry kMath[] = {
    {"SUM", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double sum = 0, lost = 0;  // Kahan, so a long column of cents adds up
         const Scalar bad = numbers(c, a, [&](double v) {
             const double y = v - lost, t = sum + y;
             lost = (t - sum) - y;
             sum = t;
         });
         return fold(bad, sum);
     }},
    {"PRODUCT", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double v = 1;
         bool any = false;
         const Scalar bad = numbers(c, a, [&](double x) { v *= x; any = true; });
         return fold(bad, any ? v : 0);
     }},
    {"SUMSQ", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double v = 0;
         const Scalar bad = numbers(c, a, [&](double x) { v += x * x; });
         return fold(bad, v);
     }},
    {"SUMPRODUCT", {"a", 1, 255, false}, sumProduct},
    {"SUMIF", {"rsr", 2, 3, false}, ifOne<Over::Sum>},
    {"AVERAGEIF", {"rsr", 2, 3, false}, ifOne<Over::Average>},
    {"SUMIFS", {"rrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrs", 3, 255, false}, ifMany<Over::Sum>},
    {"AVERAGEIFS", {"rrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrs", 3, 255, false}, ifMany<Over::Average>},
    {"MINIFS", {"rrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrs", 3, 255, false}, ifMany<Over::Min>},
    {"MAXIFS", {"rrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrs", 3, 255, false}, ifMany<Over::Max>},
    {"COUNTIF", {"rs", 2, 2, false}, countIf},
    {"COUNTIFS", {"rsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrsrs", 2, 255, false}, countIf},
    {"SUBTOTAL", {"nr", 2, 255, false}, subtotal},
    {"COUNT", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double n = 0;
         for (const Operand& o : a)
             c.each(o, [&](const Item& i) {
                 double v = 0;
                 const bool direct = !i.ref && o.kind == Operand::Kind::One;
                 if (i.kind == CellKind::Number || (direct && (i.kind == CellKind::Bool ||
                     (i.kind == CellKind::String && textToNumber(i.str, c.book.date1904, v))))) ++n;
                 return true;
             });
         return n;
     }},
    {"COUNTA", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double n = 0;
         for (const Operand& o : a) c.each(o, [&](const Item&) { ++n; return true; });
         return n;
     }},
    {"COUNTBLANK", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         uint32_t rows, cols;
         c.shape(a[0], rows, cols);
         double n = static_cast<double>(rows) * cols;
         c.each(a[0], [&](const Item& i) { if (i.kind != CellKind::String || !i.str.empty()) --n; return true; });
         return n;
     }},
    {"AVERAGE", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double sum = 0, n = 0;
         const Scalar bad = numbers(c, a, [&](double v) { sum += v; ++n; });
         if (bad.isError()) return bad;
         return n > 0 ? Operand(sum / n) : Operand(CellError::Div0);
     }},
    {"AVERAGEA", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double sum = 0, n = 0;
         Scalar bad;
         for (const Operand& o : a)
             c.each(o, [&](const Item& i) {
                 if (i.kind == CellKind::Error) bad = scalarOf(i);
                 if (i.kind != CellKind::String) sum += i.num;
                 ++n;
                 return !bad.isError();
             });
         if (bad.isError()) return bad;
         return n > 0 ? Operand(sum / n) : Operand(CellError::Div0);
     }},
    {"MIN", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double v = INFINITY;
         const Scalar bad = numbers(c, a, [&](double x) { v = std::min(v, x); });
         return fold(bad, std::isfinite(v) ? v : 0);
     }},
    {"MAX", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double v = -INFINITY;
         const Scalar bad = numbers(c, a, [&](double x) { v = std::max(v, x); });
         return fold(bad, std::isfinite(v) ? v : 0);
     }},
    {"MEDIAN", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> v;
         if (const Scalar bad = collectNumbers(c, a, v); bad.isError()) return bad;
         if (v.empty()) return CellError::Num;
         std::sort(v.begin(), v.end());
         return quantile(v, static_cast<double>(v.size() - 1) / 2);
     }},
    {"MODE", {"r", 1, 255, false}, mode},
    {"MODE.SNGL", {"r", 1, 255, false}, mode},
    {"STDEV", {"r", 1, 255, false}, variance<true, true>},
    {"STDEV.S", {"r", 1, 255, false}, variance<true, true>},
    {"STDEVP", {"r", 1, 255, false}, variance<true, false>},
    {"STDEV.P", {"r", 1, 255, false}, variance<true, false>},
    {"VAR", {"r", 1, 255, false}, variance<false, true>},
    {"VAR.S", {"r", 1, 255, false}, variance<false, true>},
    {"VARP", {"r", 1, 255, false}, variance<false, false>},
    {"VAR.P", {"r", 1, 255, false}, variance<false, false>},
    {"PERCENTILE", {"rn", 2, 2, false}, percentile<false, false>},
    {"PERCENTILE.INC", {"rn", 2, 2, false}, percentile<false, false>},
    {"PERCENTILE.EXC", {"rn", 2, 2, false}, percentile<true, false>},
    {"QUARTILE", {"rn", 2, 2, false}, percentile<false, true>},
    {"QUARTILE.INC", {"rn", 2, 2, false}, percentile<false, true>},
    {"QUARTILE.EXC", {"rn", 2, 2, false}, percentile<true, true>},
    {"LARGE", {"rn", 2, 2, false}, nth<true>},
    {"SMALL", {"rn", 2, 2, false}, nth<false>},
    {"RANK", {"nrn", 2, 3, false}, rank<false>},
    {"RANK.EQ", {"nrn", 2, 3, false}, rank<false>},
    {"RANK.AVG", {"nrn", 2, 3, false}, rank<true>},
    {"CORREL", {"r", 2, 2, false}, fit<Fit::Correlation>},
    {"PEARSON", {"r", 2, 2, false}, fit<Fit::Correlation>},
    {"RSQ", {"r", 2, 2, false}, fit<Fit::Rsq>},
    {"SLOPE", {"r", 2, 2, false}, fit<Fit::Slope>},
    {"INTERCEPT", {"r", 2, 2, false}, fit<Fit::Intercept>},
    {"COVAR", {"r", 2, 2, false}, fit<Fit::CovarianceP>},
    {"COVARIANCE.P", {"r", 2, 2, false}, fit<Fit::CovarianceP>},
    {"COVARIANCE.S", {"r", 2, 2, false}, fit<Fit::CovarianceS>},
    {"FORECAST", {"nrr", 3, 3, false}, forecast},
    {"GEOMEAN", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double logs = 0, n = 0;
         bool wrong = false;
         const Scalar bad = numbers(c, a, [&](double v) { wrong = wrong || v <= 0; logs += std::log(v); ++n; });
         if (bad.isError()) return bad;
         return wrong || n == 0 ? Operand(CellError::Num) : Operand(std::exp(logs / n));
     }},
    {"HARMEAN", {"r", 1, 255, false}, [](Calc& c, Args a) -> Operand {
         double sum = 0, n = 0;
         bool wrong = false;
         const Scalar bad = numbers(c, a, [&](double v) { wrong = wrong || v <= 0; sum += 1 / v; ++n; });
         if (bad.isError()) return bad;
         return wrong || n == 0 ? Operand(CellError::Num) : Operand(n / sum);
     }},
    {"NORM.S.DIST", {"nb", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double z = numArg(a, 0);
         return numArg(a, 1) != 0 ? normalCdf(z) : std::exp(-z * z / 2) / std::sqrt(2 * std::numbers::pi);
     }},
    {"NORMSDIST", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand { return normalCdf(numArg(a, 0)); }},
    {"NORM.DIST", {"nnnb", 4, 4, false}, [](Calc&, Args a) -> Operand {
         const double s = numArg(a, 2);
         if (s <= 0) return CellError::Num;
         const double z = (numArg(a, 0) - numArg(a, 1)) / s;
         return numArg(a, 3) != 0 ? normalCdf(z) : std::exp(-z * z / 2) / (s * std::sqrt(2 * std::numbers::pi));
     }},
    {"NORM.S.INV", {"n", 1, 1, false}, [](Calc&, Args a) -> Operand {
         const double p = numArg(a, 0);
         return p > 0 && p < 1 ? Operand(normalInverse(p)) : Operand(CellError::Num);
     }},
    {"NORM.INV", {"nnn", 3, 3, false}, [](Calc&, Args a) -> Operand {
         const double p = numArg(a, 0), s = numArg(a, 2);
         return p > 0 && p < 1 && s > 0 ? Operand(numArg(a, 1) + s * normalInverse(p)) : Operand(CellError::Num);
     }},

    {"GCD", {"r", 1, 255, false}, divisor<false>},
    {"LCM", {"r", 1, 255, false}, divisor<true>},
    {"AND", {"r", 1, 255, false}, logic<true, false>},
    {"OR", {"r", 1, 255, false}, logic<false, false>},
    {"XOR", {"r", 1, 255, false}, logic<false, true>},
};

}  // namespace

std::span<const FunctionEntry> mathFunctions() { return kMath; }

}  // namespace bro::office
