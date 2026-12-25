// GROUPBY and PIVOTBY: rows gathered by the fields they have in common, and a
// function of the values of each group.

#include "office/calc.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace bro::office {

namespace {

using Args = std::span<Operand>;
using Rows = std::vector<uint32_t>;
constexpr CellError kValue = CellError::Value;
constexpr uint64_t kMaxCells = 4'000'000;

// Blanks after everything else.
int order(const Scalar& a, const Scalar& b) {
    const bool x = a.kind == CellKind::Empty, y = b.kind == CellKind::Empty;
    return x || y ? static_cast<int>(x) - static_cast<int>(y) : compareScalars(a, b);
}

// The values and what is made of them.
struct Totals {
    Calc& calc;
    const Lambda& f;
    const Grid& values;
    bool relative;  // it takes what a group is a part of too

    Totals(Calc& c, const Lambda& l, const Grid& v)
        : calc(c), f(l), values(v), relative(l.builtin ? std::strcmp(l.builtin->name, "PERCENTOF") == 0 : l.params.size() > 1) {}
    Operand column(const Rows& rows, uint32_t c) const {
        Grid g(static_cast<uint32_t>(rows.size()), 1);
        for (size_t i = 0; i < rows.size(); ++i) g.cells[i] = values.at(rows[i], c);
        return g;
    }
    Scalar of(const Rows& rows, uint32_t c, const Rows& whole) const {
        if (rows.empty()) return Scalar::text("");
        std::vector<Operand> args{column(rows, c)};
        if (relative) args.push_back(column(whole, c));
        Scalar s = calc.invokeOne(f, args);
        return s.kind == CellKind::Empty ? Scalar::text("") : s;
    }
};

// A line of the result, or a column of it: the rows with the first `depth` fields of
// `keys` in common. With all of them it is a group, with fewer a total.
struct Line {
    std::vector<Scalar> keys;
    size_t depth = 0;
    Rows rows;
};

// What one side is arranged by.
struct Side {
    const Grid& fields;
    const Totals& totals;
    std::vector<double> sorts;  // a column from 1, the fields and then the values; negative from high to low
    int depth = 1;              // of totals: 1 the grand one, 2 those of the first field too; negative above
    bool table = false;         // the fields are no levels of each other

    bool valid() const {
        const int most = table ? 1 : static_cast<int>(fields.cols);
        if (std::abs(depth) > most) return false;
        return std::all_of(sorts.begin(), sorts.end(), [&](double s) { return s == std::trunc(s) && s != 0 && std::abs(s) <= fields.cols + totals.values.cols; });
    }

    // The groups of `rows` by the fields from `from` to before `to`, in their order.
    std::vector<Line> split(const Rows& rows, uint32_t from, uint32_t to, const Rows& whole) const {
        const auto differ = [&](uint32_t a, uint32_t b) {
            for (uint32_t c = from; c < to; ++c)
                if (const int d = order(fields.at(a, c), fields.at(b, c))) return d;
            return 0;
        };
        Rows sorted = rows;
        std::stable_sort(sorted.begin(), sorted.end(), [&](uint32_t a, uint32_t b) { return differ(a, b) < 0; });
        std::vector<Line> out;
        for (const uint32_t r : sorted) {
            if (out.empty() || differ(out.back().rows[0], r) != 0) out.emplace_back();
            out.back().rows.push_back(r);
        }
        if (sorts.empty()) return out;
        // What the groups are compared by is worked out once for each.
        std::vector<std::pair<size_t, bool>> by;  // the place in `marks`, and whether from high to low
        std::vector<std::vector<Scalar>> marks(out.size());
        for (const double s : sorts) {
            const auto c = static_cast<uint32_t>(std::abs(s)) - 1;
            if (c < fields.cols && (c < from || c >= to)) continue;
            by.emplace_back(by.size(), s < 0);
            for (size_t i = 0; i < out.size(); ++i) marks[i].push_back(c < fields.cols ? fields.at(out[i].rows[0], c) : totals.of(out[i].rows, c - fields.cols, whole));
        }
        std::vector<size_t> places(out.size());
        for (size_t i = 0; i < places.size(); ++i) places[i] = i;
        std::stable_sort(places.begin(), places.end(), [&](size_t a, size_t b) {
            for (const auto& [i, down] : by)
                if (const int d = order(marks[a][i], marks[b][i])) return down ? d > 0 : d < 0;
            return false;
        });
        std::vector<Line> arranged;
        for (const size_t i : places) arranged.push_back(std::move(out[i]));
        return arranged;
    }
    void walk(const Rows& rows, uint32_t level, const std::vector<Scalar>& above, const Rows& whole, std::vector<Line>& out) const {
        for (Line& l : split(rows, level, table ? fields.cols : level + 1, whole)) {
            l.keys = above;
            for (uint32_t c = level; c < (table ? fields.cols : level + 1); ++c) l.keys.push_back(fields.at(l.rows[0], c));
            l.depth = l.keys.size();
            if (l.depth == fields.cols) {
                out.push_back(std::move(l));
                continue;
            }
            const bool total = static_cast<int>(l.depth) < std::abs(depth);
            if (total && depth < 0) out.push_back(l);
            walk(l.rows, level + 1, l.keys, whole, out);
            if (total && depth > 0) out.push_back(std::move(l));
        }
    }
    std::vector<Line> lines(const Rows& rows) const {
        std::vector<Line> out;
        const Line all{{}, 0, rows};
        if (depth < 0) out.push_back(all);
        walk(rows, 0, {}, rows, out);
        if (depth > 0) out.push_back(all);
        return out;
    }
    // What stands for the field `c` of a line.
    Scalar label(const Line& l, uint32_t c) const {
        if (!l.depth) return Scalar::text(c ? "" : std::abs(depth) > 1 ? "Grand Total" : "Total");
        if (c >= l.depth || l.keys[c].kind == CellKind::Empty) return Scalar::text("");
        return l.keys[c];
    }
};

// Which rows count and what their first one says.
struct Source {
    bool headed = false, shown = false, made = false;  // made: names are given to the fields
    Rows rows;
};

// `how`: 0 no headers, 1 there are but they are not shown, 2 none but some are made, 3
// there are and they are shown; left out, it is told from the values.
Scalar sourceOf(Calc& calc, const Grid& values, Args a, size_t how, size_t filter, bool several, Source& out) {
    if (given(a, how)) {
        const double h = numArg(a, how);
        if (h != 0 && h != 1 && h != 2 && h != 3) return Scalar::error(kValue);
        out.headed = h == 1 || h == 3;
        out.shown = h >= 2;
        out.made = h == 2;
    } else {
        out.headed = values.rows > 1 && values.at(0, 0).kind == CellKind::String && values.at(1, 0).kind == CellKind::Number;
        out.shown = out.headed && several;
    }
    const uint32_t first = out.headed ? 1 : 0;
    std::shared_ptr<const Grid> keep;
    uint32_t skip = 0;
    if (given(a, filter)) {
        keep = calc.grid(a[filter]);
        if (keep->cols != 1 || (keep->rows != values.rows && keep->rows != values.rows - first)) return Scalar::error(kValue);
        skip = values.rows - keep->rows;
    }
    for (uint32_t r = first; r < values.rows; ++r) {
        if (keep) {
            const Scalar t = toTruth(keep->at(r - skip, 0), calc.book.date1904);
            if (t.isError()) return t;
            if (t.num == 0) continue;
        }
        out.rows.push_back(r);
    }
    return out.rows.empty() ? Scalar::error(CellError::Calc) : Scalar{};
}
Scalar nameOf(const Source& s, const Grid& g, uint32_t c, const char* what) {
    if (s.made) return Scalar::text(std::string(what) + " " + std::to_string(c + 1));
    const Scalar& v = g.at(0, c);
    return v.kind == CellKind::Empty ? Scalar::text("") : v;
}
// A sort order: a column's number or several. False for what is neither.
bool sortsOf(Calc& calc, Args a, size_t i, std::vector<double>& out) {
    if (!given(a, i)) return true;
    const auto g = calc.grid(a[i]);
    for (const Scalar& s : g->cells) {
        const Scalar n = toNumber(s, calc.book.date1904);
        if (n.isError()) return false;
        out.push_back(n.num);
    }
    return true;
}
const Lambda* functionAt(Args a, size_t i) { return a[i].kind == Operand::Kind::Function ? a[i].lambda.get() : nullptr; }
int depthOf(Args a, size_t i) { return static_cast<int>(std::clamp(std::trunc(numArg(a, i, 1)), -1000.0, 1000.0)); }

Operand groupBy(Calc& calc, Args a) {  // (fields, values, function, headers, totals, sort, filter, relation)
    const Lambda* f = functionAt(a, 2);
    const auto fields = calc.grid(a[0]), values = calc.grid(a[1]);
    if (!f || fields->rows != values->rows || !fields->cols || !values->cols) return kValue;
    Source from;
    if (const Scalar bad = sourceOf(calc, *values, a, 3, 6, fields->cols > 1, from); bad.isError()) return bad;
    const Totals totals(calc, *f, *values);
    Side side{*fields, totals, {}, depthOf(a, 4), numArg(a, 7) == 1};
    if (!sortsOf(calc, a, 5, side.sorts) || !side.valid()) return kValue;
    const std::vector<Line> lines = side.lines(from.rows);
    const uint32_t top = from.shown ? 1 : 0;
    if ((lines.size() + top) * (fields->cols + values->cols) > kMaxCells || lines.size() + top > kMaxRows) return CellError::Num;
    Grid out(static_cast<uint32_t>(lines.size()) + top, fields->cols + values->cols);
    if (top) {
        for (uint32_t c = 0; c < fields->cols; ++c) out.at(0, c) = nameOf(from, *fields, c, "Row Field");
        for (uint32_t c = 0; c < values->cols; ++c) out.at(0, fields->cols + c) = nameOf(from, *values, c, "Value");
    }
    for (uint32_t r = 0; r < lines.size(); ++r) {
        for (uint32_t c = 0; c < fields->cols; ++c) out.at(top + r, c) = side.label(lines[r], c);
        for (uint32_t c = 0; c < values->cols; ++c) out.at(top + r, fields->cols + c) = totals.of(lines[r].rows, c, from.rows);
    }
    return out;
}

// Rows in both, which are kept in the order of `a`.
Rows shared(const Rows& a, const std::vector<uint8_t>& inB) {
    Rows out;
    for (const uint32_t r : a)
        if (inB[r]) out.push_back(r);
    return out;
}

// (row fields, column fields, values, function, headers, row totals, row sort, column totals, column sort, filter, relative to)
Operand pivotBy(Calc& calc, Args a) {
    const Lambda* f = functionAt(a, 3);
    const auto down = calc.grid(a[0]), across = calc.grid(a[1]), values = calc.grid(a[2]);
    if (!f || down->rows != values->rows || across->rows != values->rows || !down->cols || !across->cols || !values->cols) return kValue;
    Source from;
    if (const Scalar bad = sourceOf(calc, *values, a, 4, 9, down->cols > 1 || across->cols > 1, from); bad.isError()) return bad;
    const Totals totals(calc, *f, *values);
    Side rows{*down, totals, {}, depthOf(a, 5), false}, columns{*across, totals, {}, depthOf(a, 7), false};
    if (!sortsOf(calc, a, 6, rows.sorts) || !sortsOf(calc, a, 8, columns.sorts) || !rows.valid() || !columns.valid()) return kValue;
    // What a part is one of: 0 its column, 1 its row, 2 all, 3 the column above its own, 4 the row above.
    const double relative = numArg(a, 10);
    if (relative != 0 && relative != 1 && relative != 2 && relative != 3 && relative != 4) return kValue;
    const std::vector<Line> r = rows.lines(from.rows), c = columns.lines(from.rows);
    const uint32_t many = values->cols, top = across->cols + (from.shown ? 1 : 0), left = down->cols;
    const uint64_t high = r.size() + top, wide = left + uint64_t{c.size()} * many;
    if (high * wide > kMaxCells || high > kMaxRows || wide > kMaxCols) return CellError::Num;
    Grid out(static_cast<uint32_t>(high), static_cast<uint32_t>(wide));
    for (Scalar& s : out.cells) s = Scalar::text("");
    if (from.shown) {
        for (uint32_t i = 0; i < left; ++i) out.at(across->cols, i) = nameOf(from, *down, i, "Row Field");
        for (uint32_t i = 0; i < c.size() * many; ++i) out.at(across->cols, left + i) = nameOf(from, *values, i % many, "Value");
    }
    for (uint32_t i = 0; i < r.size(); ++i)
        for (uint32_t k = 0; k < left; ++k) out.at(top + i, k) = rows.label(r[i], k);
    // The rows of a line one level up.
    const auto above = [&](const Line& l, const Grid& fields) {
        Rows o;
        for (const uint32_t x : from.rows) {
            bool in = true;
            for (size_t k = 0; in && k + 1 < l.depth; ++k) in = order(fields.at(x, static_cast<uint32_t>(k)), l.keys[k]) == 0;
            if (in) o.push_back(x);
        }
        return o;
    };
    std::vector<uint8_t> in(values->rows), wider(values->rows);
    for (uint32_t k = 0; k < c.size(); ++k) {
        for (uint32_t i = 0; i < across->cols; ++i)
            for (uint32_t v = 0; v < many; ++v) out.at(i, left + k * many + v) = columns.label(c[k], i);
        std::fill(in.begin(), in.end(), uint8_t{0});
        for (const uint32_t x : c[k].rows) in[x] = 1;
        if (totals.relative && relative == 3) {
            std::fill(wider.begin(), wider.end(), uint8_t{0});
            for (const uint32_t x : above(c[k], *across)) wider[x] = 1;
        }
        for (uint32_t i = 0; i < r.size(); ++i) {
            const Rows part = shared(r[i].rows, in);
            if (part.empty()) continue;
            Rows whole;
            if (totals.relative) {
                if (relative == 0) whole = c[k].rows;
                else if (relative == 1) whole = r[i].rows;
                else if (relative == 2) whole = from.rows;
                else if (relative == 3) whole = shared(r[i].rows, wider);
                else whole = shared(above(r[i], *down), in);
            }
            for (uint32_t v = 0; v < many; ++v) out.at(top + i, left + k * many + v) = totals.of(part, v, whole);
        }
    }
    return out;
}

const FunctionEntry kGroups[] = {
    {"GROUPBY", {"aaannaan", 3, 8, true}, groupBy},
    {"PIVOTBY", {"aaaannanaan", 4, 11, true}, pivotBy},
};

}  // namespace

std::span<const FunctionEntry> groupFunctions() { return kGroups; }

}  // namespace bro::office
