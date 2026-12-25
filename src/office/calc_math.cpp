// Mathematics beyond formula_scalar.cpp: more trigonometry, numerals, matrices,
// AGGREGATE; and what cells and the workbook say of themselves.

#include "office/calc.h"
#include "office/calc_special.h"

#include <algorithm>
#include <functional>
#include <numbers>
#include <numeric>
#include <random>

namespace bro::office {

namespace {

using Args = std::span<Operand>;
constexpr CellError kNum = CellError::Num, kValue = CellError::Value, kDiv = CellError::Div0;

template <double (*F)(double)>
Operand one(Calc&, Args a) {
    const double v = F(numArg(a, 0));
    return std::isfinite(v) ? Operand(v) : Operand(kNum);
}
double asinhOf(double x) { return std::asinh(x); }
double acoshOf(double x) { return std::acosh(x); }
double atanhOf(double x) { return std::atanh(x); }
double acotOf(double x) { return std::numbers::pi / 2 - std::atan(x); }
double acothOf(double x) { return std::atanh(1 / x); }
double secOf(double x) { return 1 / std::cos(x); }
double sechOf(double x) { return 1 / std::cosh(x); }
double sinOf(double x) { return std::sin(x); }
double tanOf(double x) { return std::tan(x); }
double sinhOf(double x) { return std::sinh(x); }
double tanhOf(double x) { return std::tanh(x); }
double sqrtPi(double x) { return std::sqrt(x * std::numbers::pi); }

template <double (*F)(double)>
Operand under(Calc&, Args a) {  // 1 / F
    const double v = F(numArg(a, 0));
    return v == 0 ? Operand(kDiv) : Operand(1 / v);
}

Operand factDouble(Calc&, Args a) {
    const double n = std::trunc(numArg(a, 0));
    if (n < -1 || n > 300) return kNum;
    double v = 1;
    for (double k = n; k > 1; k -= 2) v *= k;
    return v;
}

Operand multinomial(Calc& calc, Args a) {
    std::vector<double> v;
    if (const Scalar bad = numbersOf(calc, a, v); bad.isError()) return bad;
    double sum = 0, out = 1;
    for (double x : v) {
        x = std::trunc(x);
        if (x < 0 || sum + x > 1e6) return kNum;
        for (double k = 1; k <= x; ++k) out *= ++sum / k;
    }
    return std::round(out);
}

Operand combina(Calc&, Args a) {
    const double n = std::trunc(numArg(a, 0)), k = std::trunc(numArg(a, 1));
    if (n < 0 || k < 0 || (n == 0 && k > 0)) return kNum;
    double v = 1;
    for (double i = 1; i <= k && std::isfinite(v); ++i) v *= (n + i - 1) / i;
    return std::isfinite(v) ? Operand(v < 1e15 ? std::round(v) : v) : Operand(kNum);
}

// To a multiple of `step`, up or down whatever the sign.
template <bool Up>
Operand precise(Calc&, Args a) {
    const double x = numArg(a, 0), step = std::fabs(numArg(a, 1, 1));
    if (step == 0) return 0.0;
    const double k = x / step, near = std::round(k);
    return step * (std::fabs(k - near) < 1e-12 * std::max(1.0, std::fabs(k)) ? near : Up ? std::ceil(k) : std::floor(k));
}

Operand base(Calc&, Args a) {
    double v = std::trunc(numArg(a, 0));
    const double radix = std::trunc(numArg(a, 1)), least = std::trunc(numArg(a, 2));
    if (v < 0 || v >= 9007199254740992.0 || radix < 2 || radix > 36 || least < 0 || least > 255) return kNum;
    std::string s;
    do {
        s += "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[static_cast<size_t>(std::fmod(v, radix))];
        v = std::floor(v / radix);
    } while (v > 0);
    if (static_cast<double>(s.size()) < least) s.append(static_cast<size_t>(least) - s.size(), '0');
    std::reverse(s.begin(), s.end());
    return Scalar::text(std::move(s));
}
Operand decimal(Calc&, Args a) {
    const std::string s = foldCase(textArg(a, 0));
    const double radix = std::trunc(numArg(a, 1));
    if (radix < 2 || radix > 36 || s.size() > 255) return kNum;
    double v = 0;
    for (const char c : s) {
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : 99;
        if (d >= radix) return kNum;
        v = v * radix + d;
    }
    return v;
}

Operand roman(Calc&, Args a) {  // (number, how short: 0 to 4)
    int n = static_cast<int>(std::clamp(std::trunc(numArg(a, 0)), -1.0, 4000.0));
    const double form = a.size() > 1 && a[1].kind == Operand::Kind::One && a[1].one.kind == CellKind::Bool ? (a[1].one.num != 0 ? 0 : 4) : std::trunc(numArg(a, 1));
    if (n < 0 || n > 3999 || form < 0 || form > 4) return kValue;
    static constexpr struct {
        int size;
        const char* text;
        int form;  // the first in which it is written so
    } kParts[] = {{1000, "M", 0},  {999, "IM", 4},   {995, "VM", 3},  {990, "XM", 2},  {950, "LM", 1},  {900, "CM", 0}, {500, "D", 0},   {499, "ID", 4},
                  {495, "VD", 3},  {490, "XD", 2},   {450, "LD", 1},  {400, "CD", 0},  {100, "C", 0},   {99, "IC", 2},  {95, "VC", 1},   {90, "XC", 0},
                  {50, "L", 0},    {49, "IL", 2},    {45, "VL", 1},   {40, "XL", 0},   {10, "X", 0},    {9, "IX", 0},   {5, "V", 0},     {4, "IV", 0},
                  {1, "I", 0}};
    std::string out;
    for (const auto& p : kParts)
        for (; p.form <= form && n >= p.size; n -= p.size) out += p.text;
    return Scalar::text(std::move(out));
}
Operand arabic(Calc&, Args a) {
    std::string s = foldCase(textArg(a, 0));
    std::erase(s, ' ');
    double sign = 1, sum = 0, last = 0;
    if (!s.empty() && s[0] == '-') {
        sign = -1;
        s.erase(0, 1);
    }
    for (size_t i = s.size(); i-- > 0;) {
        const size_t at = std::string_view("ivxlcdm").find(s[i]);
        if (at == std::string_view::npos) return kValue;
        static constexpr double kSizes[] = {1, 5, 10, 50, 100, 500, 1000};
        const double v = kSizes[at];
        sum += v < last ? -v : v;
        last = std::max(last, v);
    }
    return sign * sum;
}

Operand seriesSum(Calc& calc, Args a) {  // (x, first power, step, coefficients)
    std::vector<double> k;
    if (const Scalar bad = numbersOf(calc, a.subspan(3, 1), k); bad.isError()) return bad;
    double sum = 0;
    for (size_t i = 0; i < k.size(); ++i) sum += k[i] * std::pow(numArg(a, 0), numArg(a, 1) + static_cast<double>(i) * numArg(a, 2));
    return sum;
}

template <double (*F)(double, double)>
Operand sumPairs(Calc& calc, Args a) {
    const auto x = calc.grid(a[0]), y = calc.grid(a[1]);
    if (x->cells.size() != y->cells.size()) return CellError::NA;
    double sum = 0;
    for (size_t i = 0; i < x->cells.size(); ++i) {
        const Scalar &p = x->cells[i], &q = y->cells[i];
        if (p.isError()) return p;
        if (q.isError()) return q;
        if (p.kind == CellKind::Number && q.kind == CellKind::Number) sum += F(p.num, q.num);
    }
    return sum;
}
double lessSquares(double x, double y) { return x * x - y * y; }
double moreSquares(double x, double y) { return x * x + y * y; }
double apartSquares(double x, double y) { return (x - y) * (x - y); }

// ---- matrices ------------------------------------------------------------------

struct Matrix {
    uint32_t rows = 0, cols = 0;
    std::vector<double> v;
    double& at(uint32_t r, uint32_t c) { return v[size_t{r} * cols + c]; }
};

bool readMatrix(Calc& calc, const Operand& o, Matrix& m, Operand& bad) {
    const auto g = calc.grid(o);
    m.rows = g->rows;
    m.cols = g->cols;
    for (const Scalar& s : g->cells) {
        if (s.kind != CellKind::Number) {
            bad = s.isError() ? Operand(s) : Operand(kValue);
            return false;
        }
        m.v.push_back(s.num);
    }
    return true;
}

// Elimination with the largest pivot; `right`, when given, becomes the inverse
// of `m` times it. Answers the determinant.
double eliminate(Matrix& m, Matrix* right) {
    double det = 1, most = 0;
    for (const double x : m.v) most = std::max(most, std::fabs(x));
    const uint32_t n = m.rows;
    for (uint32_t c = 0; c < n; ++c) {
        uint32_t p = c;
        for (uint32_t r = c + 1; r < n; ++r)
            if (std::fabs(m.at(r, c)) > std::fabs(m.at(p, c))) p = r;
        if (std::fabs(m.at(p, c)) <= most * n * 1e-17) return 0;
        if (p != c) {
            det = -det;
            for (uint32_t k = 0; k < n; ++k) std::swap(m.at(p, k), m.at(c, k));
            if (right)
                for (uint32_t k = 0; k < right->cols; ++k) std::swap(right->at(p, k), right->at(c, k));
        }
        const double pivot = m.at(c, c);
        det *= pivot;
        for (uint32_t r = right ? 0 : c + 1; r < n; ++r) {
            if (r == c) continue;
            const double f = m.at(r, c) / pivot;
            if (f == 0) continue;
            for (uint32_t k = c; k < n; ++k) m.at(r, k) -= f * m.at(c, k);
            if (right)
                for (uint32_t k = 0; k < right->cols; ++k) right->at(r, k) -= f * right->at(c, k);
        }
        if (right)
            for (uint32_t k = 0; k < right->cols; ++k) right->at(c, k) /= pivot;
        if (right)
            for (uint32_t k = c + 1; k < n; ++k) m.at(c, k) /= pivot;
        if (right) m.at(c, c) = 1;
    }
    return det;
}

Operand determinant(Calc& calc, Args a) {
    Matrix m;
    Operand bad;
    if (!readMatrix(calc, a[0], m, bad)) return bad;
    return m.rows != m.cols ? Operand(kValue) : Operand(eliminate(m, nullptr));
}
Matrix unitMatrix(uint32_t n) {
    Matrix m;
    m.rows = m.cols = n;
    m.v.assign(size_t{n} * n, 0);
    for (uint32_t i = 0; i < n; ++i) m.at(i, i) = 1;
    return m;
}
Operand gridOf(const Matrix& m) {
    Grid g(m.rows, m.cols);
    for (size_t i = 0; i < m.v.size(); ++i) g.cells[i] = Scalar::number(m.v[i]);
    return g;
}
Operand inverse(Calc& calc, Args a) {
    Matrix m;
    Operand bad;
    if (!readMatrix(calc, a[0], m, bad)) return bad;
    if (m.rows != m.cols) return kValue;
    Matrix out = unitMatrix(m.rows);
    return eliminate(m, &out) == 0 ? Operand(kNum) : gridOf(out);
}
Operand product(Calc& calc, Args a) {
    Matrix x, y;
    Operand bad;
    if (!readMatrix(calc, a[0], x, bad) || !readMatrix(calc, a[1], y, bad)) return bad;
    if (x.cols != y.rows) return kValue;
    Matrix m;
    m.rows = x.rows;
    m.cols = y.cols;
    m.v.assign(size_t{m.rows} * m.cols, 0);
    for (uint32_t r = 0; r < m.rows; ++r)
        for (uint32_t k = 0; k < x.cols; ++k)
            for (uint32_t c = 0; c < m.cols; ++c) m.at(r, c) += x.at(r, k) * y.at(k, c);
    return gridOf(m);
}

Operand randArray(Calc&, Args a) {  // (rows, columns, least, most, whole)
    const double r = std::trunc(numArg(a, 0, 1)), c = std::trunc(numArg(a, 1, 1)), lo = numArg(a, 2, 0), hi = numArg(a, 3, 1);
    const bool whole = numArg(a, 4) != 0;
    if (r < 1 || c < 1 || r * c > 4e6 || lo > hi || (whole && (lo != std::floor(lo) || hi != std::floor(hi)))) return kValue;
    thread_local std::mt19937_64 dice{std::random_device{}()};
    Grid g(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
    std::uniform_real_distribution<double> part(0, 1);
    for (Scalar& s : g.cells) s = Scalar::number(whole ? lo + std::floor(part(dice) * (hi - lo + 1)) : lo + part(dice) * (hi - lo));
    return g;
}

// ---- AGGREGATE -----------------------------------------------------------------

// (function, what is passed over, ranges, k): 0 to 3 pass over other AGGREGATEs
// and SUBTOTALs; 1, 3, 5, 7 hidden rows; 2, 3, 6, 7 errors.
Operand aggregate(Calc& calc, Args a) {
    const int what = static_cast<int>(std::clamp(numArg(a, 0), 0.0, 100.0)), how = static_cast<int>(std::clamp(numArg(a, 1), -1.0, 100.0));
    if (what < 1 || what > 19 || how < 0 || how > 7) return kValue;
    const bool hidden = how % 2 == 1, errors = how == 2 || how == 3 || how >= 6, nested = how < 4;
    if (what > 13 && a.size() < 4) return kValue;
    std::vector<double> v;
    double filled = 0;
    Scalar bad;
    const auto take = [&](const Item& i) {
        if (i.kind == CellKind::Error) {
            if (!errors && what != 2 && what != 3) bad = scalarOf(i);
            if (what == 3 && !errors) ++filled;
            return !bad.isError();
        }
        ++filled;
        if (i.kind == CellKind::Number) v.push_back(i.num);
        return true;
    };
    for (const Operand& o : what > 13 ? a.subspan(2, 1) : a.subspan(2)) {
        if (o.kind != Operand::Kind::Refs) {
            if (what <= 13) return kValue;
            calc.each(o, take);
        } else {
            for (const Area& area : o.refs)
                calc.each(Operand(area), [&](const Item& i) {
                    const Sheet& on = *calc.book.sheets[area.sheet];
                    if (hidden && on.rows[area.r0 + i.row].hidden) return true;
                    const Cell* c = on.find(area.r0 + i.row, area.c0 + i.col);
                    if (nested && c && c->formula) {
                        const std::string text = foldCase(on.formulas[c->formula - 1].text);
                        if (text.starts_with("subtotal(") || text.starts_with("aggregate(")) return true;
                    }
                    return take(i);
                });
        }
        if (bad.isError()) return bad;
    }
    if (what == 2) return static_cast<double>(v.size());
    if (what == 3) return filled;
    static constexpr const char* kNames[] = {"AVERAGE", "", "", "MAX", "MIN", "PRODUCT", "STDEV.S", "STDEV.P", "SUM", "VAR.S", "VAR.P", "MEDIAN", "MODE.SNGL",
                                             "LARGE", "SMALL", "PERCENTILE.INC", "QUARTILE.INC", "PERCENTILE.EXC", "QUARTILE.EXC"};
    Grid g(static_cast<uint32_t>(v.size()), 1);
    for (size_t i = 0; i < v.size(); ++i) g.cells[i] = Scalar::number(v[i]);
    std::vector<Operand> args{Operand(std::move(g))};
    if (what > 13) {
        const Scalar k = toNumber(calc.single(a[3]), calc.book.date1904);
        if (k.isError()) return k;
        args.push_back(Operand(k));
    }
    return findFunction(kNames[what - 1])->body(calc, args);
}

// ---- what cells say of themselves --------------------------------------------------

Operand cellInfo(Calc& calc, Args a) {
    const std::string what = foldCase(textArg(a, 0));
    Area at{calc.sheet, calc.row, calc.col, calc.row, calc.col};
    if (given(a, 1)) {
        if (a[1].kind != Operand::Kind::Refs || a[1].refs.empty()) return kValue;
        at = a[1].refs[0];
    }
    if (what == "row") return at.r0 + 1.0;
    if (what == "col") return at.c0 + 1.0;
    if (what == "address")
        return Scalar::text((at.sheet == calc.sheet ? std::string() : quoteSheet(calc.book.sheets[at.sheet]->name) + "!") + "$" + columnName(at.c0) + "$" + std::to_string(at.r0 + 1));
    if (what == "contents") return calc.cell(at.sheet, at.r0, at.c0);
    if (what == "type") {
        const CellKind k = calc.cell(at.sheet, at.r0, at.c0).kind;
        return Scalar::text(k == CellKind::Empty ? "b" : k == CellKind::String ? "l" : "v");
    }
    if (what == "filename") return Scalar::text("[]" + calc.book.sheets[at.sheet]->name);
    if (what == "protect") return 1.0;
    if (what == "color" || what == "parentheses") return 0.0;
    if (what == "prefix") return Scalar::text("");
    if (what == "format") {
        const Cell* c = calc.book.sheets[at.sheet]->find(at.r0, at.c0);
        return Scalar::text(c && calc.book.isDate(c->style) ? "D4" : "G");
    }
    return kValue;
}

const FunctionEntry kMore[] = {
    {"ASINH", {"n", 1, 1, false}, one<asinhOf>},
    {"ACOSH", {"n", 1, 1, false}, one<acoshOf>},
    {"ATANH", {"n", 1, 1, false}, one<atanhOf>},
    {"ACOT", {"n", 1, 1, false}, one<acotOf>},
    {"ACOTH", {"n", 1, 1, false}, one<acothOf>},
    {"SEC", {"n", 1, 1, false}, one<secOf>},
    {"SECH", {"n", 1, 1, false}, one<sechOf>},
    {"CSC", {"n", 1, 1, false}, under<sinOf>},
    {"CSCH", {"n", 1, 1, false}, under<sinhOf>},
    {"COT", {"n", 1, 1, false}, under<tanOf>},
    {"COTH", {"n", 1, 1, false}, under<tanhOf>},
    {"SQRTPI", {"n", 1, 1, false}, one<sqrtPi>},
    {"FACTDOUBLE", {"n", 1, 1, false}, factDouble},
    {"MULTINOMIAL", {"r", 1, 255, false}, multinomial},
    {"COMBINA", {"nn", 2, 2, false}, combina},
    {"PERMUTATIONA", {"nn", 2, 2, false}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 0)), k = std::trunc(numArg(a, 1));
         return n < 0 || k < 0 ? Operand(kNum) : Operand(std::pow(n, k));
     }},
    {"CEILING.PRECISE", {"nn", 1, 2, false}, precise<true>},
    {"ISO.CEILING", {"nn", 1, 2, false}, precise<true>},
    {"FLOOR.PRECISE", {"nn", 1, 2, false}, precise<false>},
    {"BASE", {"nnn", 2, 3, false}, base},
    {"DECIMAL", {"tn", 2, 2, false}, decimal},
    {"ROMAN", {"ns", 1, 2, false}, roman},
    {"ARABIC", {"t", 1, 1, false}, arabic},
    {"SERIESSUM", {"nnnr", 4, 4, false}, seriesSum},
    {"SUMX2MY2", {"a", 2, 2, false}, sumPairs<lessSquares>},
    {"SUMX2PY2", {"a", 2, 2, false}, sumPairs<moreSquares>},
    {"SUMXMY2", {"a", 2, 2, false}, sumPairs<apartSquares>},
    {"MDETERM", {"a", 1, 1, false}, determinant},
    {"MINVERSE", {"a", 1, 1, true}, inverse},
    {"MMULT", {"a", 2, 2, true}, product},
    {"MUNIT", {"n", 1, 1, true}, [](Calc&, Args a) -> Operand {
         const double n = std::trunc(numArg(a, 0));
         return n < 1 || n > 2000 ? Operand(kValue) : gridOf(unitMatrix(static_cast<uint32_t>(n)));
     }},
    {"RANDARRAY", {"nnnnb", 0, 5, true}, randArray},
    {"AGGREGATE", {"nna", 3, 255, false}, aggregate},
    {"PERCENTOF", {"a", 2, 2, false}, [](Calc& c, Args a) -> Operand {
         std::vector<double> part, all;
         if (const Scalar bad = numbersOf(c, a.first(1), part); bad.isError()) return bad;
         if (const Scalar bad = numbersOf(c, a.subspan(1), all); bad.isError()) return bad;
         const double sum = std::accumulate(all.begin(), all.end(), 0.0);
         return sum == 0 ? Operand(kDiv) : Operand(std::accumulate(part.begin(), part.end(), 0.0) / sum);
     }},
    {"CELL", {"tr", 1, 2, false}, cellInfo},
    {"INFO", {"t", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         const std::string what = foldCase(textArg(a, 0));
         if (what == "numfile") return static_cast<double>(c.book.sheets.size());
         if (what == "recalc") return Scalar::text("Automatic");
         if (what == "release") return Scalar::text("16.0");
         if (what == "system") return Scalar::text("pcdos");
         if (what == "origin") return Scalar::text("$A:$A$1");
         return kValue;
     }},
};

}  // namespace

std::span<const FunctionEntry> matrixFunctions() { return kMore; }

}  // namespace bro::office
