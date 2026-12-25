// The functions that look values up, name places in a sheet, and work on whole
// arrays.

#include "office/calc.h"

#include <algorithm>
#include <numeric>

namespace bro::office {

namespace {

using Args = std::span<Operand>;

// A row or column of a range or array as a list: `n` items, each by place.
struct Line {
    Calc& calc;
    const Operand& from;
    bool down = true;
    uint32_t n = 0;
    Area area;  // of a range, cut after the sheet's last row

    // Row or column `fixed` of `o`: a column when `isDown`.
    Line(Calc& c, const Operand& o, bool isDown, uint32_t at = 0) : calc(c), from(o), down(isDown), fixed(at) {
        if (o.kind == Operand::Kind::Refs && !o.refs.empty()) {
            area = c.clip(o.refs[0]);
            n = down ? area.r1 - area.r0 + 1 : area.c1 - area.c0 + 1;
        } else if (o.kind == Operand::Kind::Many) {
            n = down ? o.many->rows : o.many->cols;
        } else {
            n = 1;
        }
    }
    Scalar at(uint32_t i) const {
        if (from.kind == Operand::Kind::One) return from.one;
        if (from.kind == Operand::Kind::Many) return down ? from.many->at(i, fixed) : from.many->at(fixed, i);
        return down ? calc.cell(area.sheet, area.r0 + i, area.c0 + fixed) : calc.cell(area.sheet, area.r0 + fixed, area.c0 + i);
    }

    uint32_t fixed = 0;
};

bool sameKind(const Scalar& a, const Scalar& b) { return a.kind == b.kind; }

bool isWild(const Scalar& s) { return s.kind == CellKind::String && s.str.find_first_of("*?~") != std::string::npos; }

int64_t findExact(const Line& line, const Scalar& want, bool wild, bool backwards = false) {
    if (want.kind == CellKind::Empty) return findExact(line, Scalar::number(0), false, backwards);
    const bool pattern = wild && isWild(want);
    if (!pattern && !backwards && line.from.kind == Operand::Kind::Refs && line.n > 32) {
        Area a = line.area;
        if (line.down) a.c0 = a.c1 = line.area.c0 + line.fixed;
        else a.r0 = a.r1 = line.area.r0 + line.fixed;
        return line.calc.indexed(a, want);
    }
    const std::string low = foldCase(want.str);
    for (uint32_t k = 0; k < line.n; ++k) {
        const uint32_t i = backwards ? line.n - 1 - k : k;
        const Scalar s = line.at(i);
        if (!sameKind(s, want)) continue;
        if (want.kind != CellKind::String ? s.num == want.num
                                          : pattern ? wildcardMatch(low, foldCase(s.str)) : foldCase(s.str) == low)
            return i;
    }
    return -1;
}

// In a line sorted upwards, the last item not over `want` (or, downwards, the
// last not under it), found by halving as Excel does; -1 when there is none.
int64_t findSorted(const Line& line, const Scalar& want, bool downwards) {
    int64_t lo = 0, hi = int64_t{line.n} - 1, best = -1;
    while (lo <= hi) {
        const int64_t mid = (lo + hi) / 2;
        // Items of another kind are passed over.
        int64_t at = mid;
        Scalar s = line.at(static_cast<uint32_t>(at));
        while (at < hi && !sameKind(s, want)) s = line.at(static_cast<uint32_t>(++at));
        if (!sameKind(s, want)) {
            hi = mid - 1;
            continue;
        }
        const int order = compareScalars(s, want);
        if (downwards ? order >= 0 : order <= 0) {
            best = at;
            lo = at + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

// The nearest item not under (or not over) `want`, in any order.
int64_t findNearest(const Line& line, const Scalar& want, bool larger, bool backwards) {
    int64_t best = -1;
    Scalar held;
    for (uint32_t k = 0; k < line.n; ++k) {
        const uint32_t i = backwards ? line.n - 1 - k : k;
        const Scalar s = line.at(i);
        if (!sameKind(s, want)) continue;
        const int order = compareScalars(s, want);
        if (order == 0) return i;
        if (larger ? order < 0 : order > 0) continue;
        if (best < 0 || (larger ? compareScalars(s, held) < 0 : compareScalars(s, held) > 0)) {
            best = i;
            held = s;
        }
    }
    return best;
}

// Item (r, c) of an operand: of a range, the cell itself, so it can be a corner.
Operand pick(Calc& calc, const Operand& o, uint32_t r, uint32_t c) {
    if (o.kind == Operand::Kind::Refs && !o.refs.empty()) {
        const Area& a = o.refs[0];
        if (r > a.r1 - a.r0 || c > a.c1 - a.c0) return CellError::Ref;
        return Area{a.sheet, a.r0 + r, a.c0 + c, a.r0 + r, a.c0 + c};
    }
    const auto g = calc.grid(o);
    if (r >= g->rows || c >= g->cols) return CellError::Ref;
    return g->at(r, c);
}

// A whole row or column of an operand.
Operand slice(Calc& calc, const Operand& o, bool row, uint32_t at) {
    if (o.kind == Operand::Kind::Refs && !o.refs.empty()) {
        Area a = o.refs[0];
        if (row) a.r0 = a.r1 = a.r0 + at;
        else a.c0 = a.c1 = a.c0 + at;
        return a;
    }
    const auto g = calc.grid(o);
    Grid out(row ? 1 : g->rows, row ? g->cols : 1);
    for (uint32_t i = 0; i < out.cells.size(); ++i) out.cells[i] = row ? g->at(at, i) : g->at(i, at);
    return out;
}

template <bool Down>
Operand tableLookup(Calc& calc, Args a) {  // VLOOKUP, and HLOOKUP across
    if (a[1].isError()) return a[1];
    const Scalar& want = a[0].one;
    const double wanted = std::trunc(numArg(a, 2));
    uint32_t rows, cols;
    calc.shape(a[1], rows, cols);
    if (wanted < 1) return CellError::Value;
    if (wanted > (Down ? cols : rows)) return CellError::Ref;
    const Line keys(calc, a[1], Down);
    const bool near = !given(a, 3) ? a.size() < 4 : numArg(a, 3) != 0;
    const int64_t i = near ? findSorted(keys, want.kind == CellKind::Empty ? Scalar::number(0) : want, false) : findExact(keys, want, true);
    if (i < 0) return CellError::NA;
    const auto other = static_cast<uint32_t>(wanted) - 1, at = static_cast<uint32_t>(i);
    return Down ? pick(calc, a[1], at, other) : pick(calc, a[1], other, at);
}

Operand match(Calc& calc, Args a) {
    if (a[1].isError()) return a[1];
    uint32_t rows, cols;
    calc.shape(a[1], rows, cols);
    if (rows > 1 && cols > 1) return CellError::NA;
    const Line line(calc, a[1], cols == 1);
    const double how = numArg(a, 2, 1);
    const Scalar want = a[0].one.kind == CellKind::Empty ? Scalar::number(0) : a[0].one;
    const int64_t i = how == 0 ? findExact(line, want, true) : findSorted(line, want, how < 0);
    if (i < 0) return CellError::NA;
    return static_cast<double>(i) + 1;
}

// XMATCH's and XLOOKUP's ways: 0 exact, -1 or 1 also the next smaller or larger,
// 2 wildcards; searched from the first, the last, or by halving (2, -2).
int64_t xfind(const Line& line, const Scalar& given, double how, double search) {
    const Scalar want = given.kind == CellKind::Empty ? Scalar::number(0) : given;
    const bool backwards = search == -1;
    if (how == 2) return findExact(line, want, true, backwards);
    if (how == 0) return findExact(line, want, false, backwards);
    return findNearest(line, want, how > 0, backwards);
}

Operand xmatch(Calc& calc, Args a) {
    if (a[1].isError()) return a[1];
    uint32_t rows, cols;
    calc.shape(a[1], rows, cols);
    if (rows > 1 && cols > 1) return CellError::Value;
    const int64_t i = xfind(Line(calc, a[1], cols == 1), a[0].one, numArg(a, 2), numArg(a, 3, 1));
    if (i < 0) return CellError::NA;
    return static_cast<double>(i) + 1;
}

Operand xlookup(Calc& calc, Args a) {  // (value, keys, results, if none, match, search)
    if (a[1].isError()) return a[1];
    if (a[2].isError()) return a[2];
    uint32_t rows, cols, rrows, rcols;
    calc.shape(a[1], rows, cols);
    calc.shape(a[2], rrows, rcols);
    if (rows > 1 && cols > 1) return CellError::Value;
    const bool down = cols == 1 && (rows > 1 || rrows == 1);
    if (down ? rows != rrows : cols != rcols) return CellError::Value;
    const int64_t i = xfind(Line(calc, a[1], down), a[0].one, numArg(a, 4), numArg(a, 5, 1));
    if (i < 0) return given(a, 3) ? a[3] : Operand(CellError::NA);
    const auto at = static_cast<uint32_t>(i);
    if ((down ? rcols : rrows) == 1) return down ? pick(calc, a[2], at, 0) : pick(calc, a[2], 0, at);
    return slice(calc, a[2], down, at);
}

Operand lookup(Calc& calc, Args a) {
    if (a[1].isError()) return a[1];
    uint32_t rows, cols;
    calc.shape(a[1], rows, cols);
    const bool down = rows >= cols;
    const int64_t i = findSorted(Line(calc, a[1], down), a[0].one, false);
    if (i < 0) return CellError::NA;
    const auto at = static_cast<uint32_t>(i);
    if (!given(a, 2)) return down ? pick(calc, a[1], at, cols - 1) : pick(calc, a[1], rows - 1, at);
    uint32_t rrows, rcols;
    calc.shape(a[2], rrows, rcols);
    return rrows >= rcols ? pick(calc, a[2], at, 0) : pick(calc, a[2], 0, at);
}

Operand index(Calc& calc, Args a) {
    if (a[0].isError()) return a[0];
    uint32_t rows, cols;
    calc.shape(a[0], rows, cols);
    double r = std::trunc(numArg(a, 1)), c = std::trunc(numArg(a, 2));
    if (!given(a, 2) && rows == 1 && cols > 1) std::swap(r, c);  // INDEX(A1:F1, 3)
    if (r < 0 || c < 0) return CellError::Value;
    if (r > rows || c > cols) return CellError::Ref;
    if (r == 0 && rows == 1) r = 1;
    if (c == 0 && cols == 1) c = 1;
    if (r == 0 && c == 0) return a[0];
    if (r == 0) return slice(calc, a[0], false, static_cast<uint32_t>(c) - 1);
    if (c == 0) return slice(calc, a[0], true, static_cast<uint32_t>(r) - 1);
    return pick(calc, a[0], static_cast<uint32_t>(r) - 1, static_cast<uint32_t>(c) - 1);
}

Operand offset(Calc&, Args a) {
    if (a[0].kind != Operand::Kind::Refs || a[0].refs.empty()) return CellError::Value;
    const Area& o = a[0].refs[0];
    const double r = o.r0 + std::trunc(numArg(a, 1)), c = o.c0 + std::trunc(numArg(a, 2));
    double h = std::trunc(numArg(a, 3, o.r1 - o.r0 + 1.0)), w = std::trunc(numArg(a, 4, o.c1 - o.c0 + 1.0));
    if (h == 0 || w == 0) return CellError::Ref;
    const double r0 = h < 0 ? r + h + 1 : r, c0 = w < 0 ? c + w + 1 : c;
    h = std::fabs(h);
    w = std::fabs(w);
    if (r0 < 0 || c0 < 0 || r0 + h > kMaxRows || c0 + w > kMaxCols) return CellError::Ref;
    const auto y = static_cast<uint32_t>(r0), x = static_cast<uint32_t>(c0);
    return Area{o.sheet, y, x, y + static_cast<uint32_t>(h) - 1, x + static_cast<uint32_t>(w) - 1};
}

Operand address(Calc&, Args a) {  // (row, column, absolute, A1 style, sheet)
    const double r = std::trunc(numArg(a, 0)), c = std::trunc(numArg(a, 1)), how = numArg(a, 2, 1);
    if (r < 1 || c < 1 || r > kMaxRows || c > kMaxCols || how < 1 || how > 4) return CellError::Value;
    const std::string sheet = given(a, 4) ? quoteSheet(textArg(a, 4)) + "!" : std::string();
    const std::string row = std::to_string(static_cast<uint32_t>(r));
    if (given(a, 3) && numArg(a, 3) == 0) {
        const std::string col = std::to_string(static_cast<uint32_t>(c));
        return Scalar::text(sheet + (how <= 2 ? "R" + row : "R[" + row + "]") + (how == 1 || how == 3 ? "C" + col : "C[" + col + "]"));
    }
    return Scalar::text(sheet + (how == 1 || how == 3 ? "$" : "") + columnName(static_cast<uint32_t>(c) - 1) +
                        (how <= 2 ? "$" : "") + row);
}

template <bool Row>
Operand place(Calc& calc, Args a) {
    if (!given(a, 0)) return (Row ? calc.row : calc.col) + 1.0;
    if (a[0].kind != Operand::Kind::Refs || a[0].refs.empty()) return CellError::Value;
    const Area at = calc.clip(a[0].refs[0]);
    const uint32_t from = Row ? at.r0 : at.c0, n = Row ? at.r1 - at.r0 + 1 : at.c1 - at.c0 + 1;
    if (n == 1) return from + 1.0;
    Grid g(Row ? n : 1, Row ? 1 : n);
    for (uint32_t i = 0; i < n; ++i) g.cells[i] = Scalar::number(from + i + 1.0);
    return g;
}

// ---- whole arrays ----------------------------------------------------------------

// The rows (or, across, columns) of `g` in the order and choice of `at`.
Operand gather(const Grid& g, const std::vector<uint32_t>& at, bool across) {
    if (at.empty()) return CellError::Calc;
    const auto n = static_cast<uint32_t>(at.size());
    Grid out(across ? g.rows : n, across ? n : g.cols);
    for (uint32_t r = 0; r < out.rows; ++r)
        for (uint32_t c = 0; c < out.cols; ++c) out.at(r, c) = across ? g.at(r, at[c]) : g.at(at[r], c);
    return out;
}

std::vector<uint32_t> counting(uint32_t n) {
    std::vector<uint32_t> v(n);
    std::iota(v.begin(), v.end(), 0u);
    return v;
}

// Empty cells go last whichever way it is sorted.
int sortOrder(const Scalar& a, const Scalar& b, bool downwards) {
    const bool ea = a.kind == CellKind::Empty, eb = b.kind == CellKind::Empty;
    if (ea || eb) return ea == eb ? 0 : ea ? 1 : -1;
    const int o = compareScalars(a, b);
    return downwards ? -o : o;
}

Operand sorted(Calc& calc, Args a) {  // (array, by, order, across)
    const auto g = calc.grid(a[0]);
    const bool across = numArg(a, 3) != 0;
    const double by = std::trunc(numArg(a, 1, 1));
    if (by < 1 || by > (across ? g->rows : g->cols)) return CellError::Value;
    const auto key = static_cast<uint32_t>(by) - 1;
    const bool downwards = numArg(a, 2, 1) < 0;
    auto at = counting(across ? g->cols : g->rows);
    std::stable_sort(at.begin(), at.end(), [&](uint32_t x, uint32_t y) {
        return sortOrder(across ? g->at(key, x) : g->at(x, key), across ? g->at(key, y) : g->at(y, key), downwards) < 0;
    });
    return gather(*g, at, across);
}

Operand sortBy(Calc& calc, Args a) {  // (array, by, order, by, order, ...)
    const auto g = calc.grid(a[0]);
    std::vector<std::pair<std::shared_ptr<const Grid>, bool>> keys;
    for (size_t i = 1; i < a.size(); i += 2) {
        const Scalar order = i + 1 < a.size() ? calc.single(a[i + 1]) : Scalar::number(1);
        keys.emplace_back(calc.grid(a[i]), order.num < 0);
        if (keys.back().first->cells.size() != keys[0].first->cells.size()) return CellError::Value;
    }
    const bool across = keys[0].first->rows == 1 && keys[0].first->cols == g->cols && g->cols != 1;
    if (keys[0].first->cells.size() != (across ? g->cols : g->rows)) return CellError::Value;
    auto at = counting(across ? g->cols : g->rows);
    std::stable_sort(at.begin(), at.end(), [&](uint32_t x, uint32_t y) {
        for (const auto& [k, downwards] : keys)
            if (const int o = sortOrder(k->cells[x], k->cells[y], downwards)) return o < 0;
        return false;
    });
    return gather(*g, at, across);
}

Operand unique(Calc& calc, Args a) {  // (array, across, only those there once)
    const auto g = calc.grid(a[0]);
    const bool across = numArg(a, 1) != 0, once = numArg(a, 2) != 0;
    const uint32_t n = across ? g->cols : g->rows, m = across ? g->rows : g->cols;
    std::unordered_map<std::string, uint32_t> seen;
    std::vector<std::string> keys(n);
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t k = 0; k < m; ++k) {
            const Scalar& s = across ? g->at(k, i) : g->at(i, k);
            keys[i] += static_cast<char>('0' + static_cast<int>(s.kind));
            const std::string t = s.kind == CellKind::Number ? [&] { std::string x; appendNumber(x, s.num); return x; }() : foldCase(toText(s));
            keys[i] += std::to_string(t.size()) + ":" + t;
        }
        ++seen[keys[i]];
    }
    std::vector<uint32_t> at;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t& count = seen[keys[i]];
        if (count == 0 || (once && count > 1)) continue;
        at.push_back(i);
        if (!once) count = 0;
    }
    return gather(*g, at, across);
}

Operand filter(Calc& calc, Args a) {  // (array, include, if none)
    const auto g = calc.grid(a[0]), keep = calc.grid(a[1]);
    const bool across = keep->rows == 1 && keep->cols == g->cols && g->cols != 1;
    const uint32_t n = across ? g->cols : g->rows;
    // Whole columns are cut where each ends, so one may be the shorter.
    if (!across && keep->cols != 1) return CellError::Value;
    std::vector<uint32_t> at;
    for (uint32_t i = 0; i < n && i < keep->cells.size(); ++i) {
        const Scalar k = toNumber(keep->cells[i], calc.book.date1904);
        if (k.isError()) return k;
        if (k.num != 0) at.push_back(i);
    }
    if (at.empty() && given(a, 2)) return a[2];
    return gather(*g, at, across);
}

Operand sequence(Calc&, Args a) {
    const double r = std::trunc(numArg(a, 0, 1)), c = std::trunc(numArg(a, 1, 1));
    if (r < 1 || c < 1 || r * c > 4e6) return CellError::Value;
    Grid g(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
    const double from = numArg(a, 2, 1), step = numArg(a, 3, 1);
    for (size_t i = 0; i < g.cells.size(); ++i) g.cells[i] = Scalar::number(from + step * static_cast<double>(i));
    return g;
}

Operand transpose(Calc& calc, Args a) {
    const auto g = calc.grid(a[0]);
    Grid out(g->cols, g->rows);
    for (uint32_t r = 0; r < g->rows; ++r)
        for (uint32_t c = 0; c < g->cols; ++c) out.at(c, r) = g->at(r, c);
    return out;
}

// TAKE and DROP: the first `n` of `size`, or the last when it is negative.
template <bool Take>
bool span(double n, uint32_t size, uint32_t& from, uint32_t& to) {
    const double most = size, k = std::min(std::fabs(std::trunc(n)), most);
    const auto count = static_cast<uint32_t>(Take ? k : most - k);
    from = (n > 0) == Take ? 0 : size - count;
    to = from + count;
    return count > 0;
}

template <bool Take>
Operand part(Calc& calc, Args a) {
    const auto g = calc.grid(a[0]);
    uint32_t r0 = 0, r1 = g->rows, c0 = 0, c1 = g->cols;
    if (given(a, 1) && !span<Take>(numArg(a, 1), g->rows, r0, r1)) return CellError::Calc;
    if (given(a, 2) && !span<Take>(numArg(a, 2), g->cols, c0, c1)) return CellError::Calc;
    Grid out(r1 - r0, c1 - c0);
    for (uint32_t r = 0; r < out.rows; ++r)
        for (uint32_t c = 0; c < out.cols; ++c) out.at(r, c) = g->at(r0 + r, c0 + c);
    return out;
}

template <bool Down>
Operand stack(Calc& calc, Args a) {
    std::vector<std::shared_ptr<const Grid>> all;
    uint64_t rows = 0, cols = 0;
    for (const Operand& o : a) {
        all.push_back(calc.grid(o));
        rows = Down ? rows + all.back()->rows : std::max<uint64_t>(rows, all.back()->rows);
        cols = Down ? std::max<uint64_t>(cols, all.back()->cols) : cols + all.back()->cols;
    }
    if (rows * cols > 4'000'000) return CellError::Num;
    Grid out(static_cast<uint32_t>(rows), static_cast<uint32_t>(cols));
    std::fill(out.cells.begin(), out.cells.end(), Scalar::error(CellError::NA));
    uint32_t at = 0;
    for (const auto& g : all) {
        for (uint32_t r = 0; r < g->rows; ++r)
            for (uint32_t c = 0; c < g->cols; ++c) out.at(Down ? at + r : r, Down ? c : at + c) = g->at(r, c);
        at += Down ? g->rows : g->cols;
    }
    return out;
}

template <bool Columns>
Operand chosen(Calc& calc, Args a) {
    const auto g = calc.grid(a[0]);
    const uint32_t n = Columns ? g->cols : g->rows;
    std::vector<uint32_t> at;
    bool wrong = false;
    for (const Operand& o : a.subspan(1))
        calc.each(o, [&](const Item& i) {
            const double k = std::trunc(i.num);
            wrong = wrong || i.kind != CellKind::Number || k == 0 || std::fabs(k) > n;
            if (!wrong) at.push_back(static_cast<uint32_t>(k > 0 ? k - 1 : n + k));
            return !wrong;
        });
    if (wrong) return CellError::Value;
    return gather(*g, at, Columns);
}

const Formula* formulaAt(Calc& calc, const Operand& o) {
    if (o.kind != Operand::Kind::Refs || o.refs.empty()) return nullptr;
    const Area& a = o.refs[0];
    const Cell* c = calc.book.sheets[a.sheet]->find(a.r0, a.c0);
    return c && c->formula ? &calc.book.sheets[a.sheet]->formulas[c->formula - 1] : nullptr;
}

const FunctionEntry kLookup[] = {
    {"VLOOKUP", {"srnb", 3, 4, false}, tableLookup<true>},
    {"HLOOKUP", {"srnb", 3, 4, false}, tableLookup<false>},
    {"LOOKUP", {"sar", 2, 3, false}, lookup},
    {"MATCH", {"san", 2, 3, false}, match},
    {"XMATCH", {"sann", 2, 4, false}, xmatch},
    {"XLOOKUP", {"sarenn", 3, 6, false}, xlookup},
    {"INDEX", {"rnn", 2, 3, false}, index},
    {"OFFSET", {"rnnnn", 3, 5, false}, offset},
    {"INDIRECT", {"tb", 1, 2, false}, [](Calc& c, Args a) -> Operand { return c.reference(textArg(a, 0)); }},
    {"ADDRESS", {"nnnbt", 2, 5, false}, address},
    {"ROW", {"r", 0, 1, false}, place<true>},
    {"COLUMN", {"r", 0, 1, false}, place<false>},
    {"ROWS", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         uint32_t rows, cols;
         c.shape(a[0], rows, cols);
         return static_cast<double>(rows);
     }},
    {"COLUMNS", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         uint32_t rows, cols;
         c.shape(a[0], rows, cols);
         return static_cast<double>(cols);
     }},
    {"SHEET", {"r", 0, 1, false}, [](Calc& c, Args a) -> Operand {
         if (!given(a, 0)) return c.sheet + 1.0;
         if (a[0].kind != Operand::Kind::Refs || a[0].refs.empty()) return CellError::NA;
         return a[0].refs[0].sheet + 1.0;
     }},
    {"SHEETS", {"", 0, 0, false}, [](Calc& c, Args) -> Operand { return static_cast<double>(c.book.sheets.size()); }},
    {"ISFORMULA", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand { return Scalar::boolean(formulaAt(c, a[0]) != nullptr); }},
    {"FORMULATEXT", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand {
         const Formula* f = formulaAt(c, a[0]);
         return f ? Operand(Scalar::text("=" + f->text)) : Operand(CellError::NA);
     }},
    {"SORT", {"annb", 1, 4, true}, sorted},
    {"SORTBY", {"a", 2, 255, true}, sortBy},
    {"UNIQUE", {"abb", 1, 3, true}, unique},
    {"FILTER", {"aas", 2, 3, true}, filter},
    {"SEQUENCE", {"nnnn", 1, 4, true}, sequence},
    {"TRANSPOSE", {"a", 1, 1, true}, transpose},
    {"TAKE", {"ann", 2, 3, true}, part<true>},
    {"DROP", {"ann", 2, 3, true}, part<false>},
    {"VSTACK", {"a", 1, 255, true}, stack<true>},
    {"HSTACK", {"a", 1, 255, true}, stack<false>},
    {"CHOOSECOLS", {"a", 2, 255, true}, chosen<true>},
    {"CHOOSEROWS", {"a", 2, 255, true}, chosen<false>},
};

}  // namespace

std::span<const FunctionEntry> lookupFunctions() { return kLookup; }

}  // namespace bro::office
