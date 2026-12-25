// The functions that take a LAMBDA, those that reshape arrays, and the newer
// functions of text.

#include "office/calc.h"

#include <algorithm>
#include <regex>

namespace bro::office {

namespace {

using Args = std::span<Operand>;
constexpr CellError kValue = CellError::Value;
constexpr uint64_t kMaxCells = 4'000'000;

const Lambda* lambdaAt(Args a, size_t i) { return i < a.size() && a[i].kind == Operand::Kind::Function ? a[i].lambda.get() : nullptr; }

Operand map(Calc& calc, Args a) {
    const Lambda* f = lambdaAt(a, a.size() - 1);
    if (!f) return kValue;
    std::vector<std::shared_ptr<const Grid>> in;
    uint32_t rows = 1, cols = 1;
    for (const Operand& o : a.first(a.size() - 1)) {
        in.push_back(calc.grid(o));
        rows = std::max(rows, in.back()->rows);
        cols = std::max(cols, in.back()->cols);
    }
    Grid out(rows, cols);
    std::vector<Operand> args(in.size());
    for (uint32_t r = 0; r < rows; ++r)
        for (uint32_t c = 0; c < cols; ++c) {
            for (size_t i = 0; i < in.size(); ++i) args[i] = r < in[i]->rows && c < in[i]->cols ? in[i]->at(r, c) : Scalar::error(CellError::NA);
            out.at(r, c) = calc.invokeOne(*f, args);
        }
    return out;
}

// REDUCE's and SCAN's (start, array, LAMBDA(so far, item)).
template <bool Steps>
Operand reduce(Calc& calc, Args a) {
    const Lambda* f = lambdaAt(a, a.size() - 1);
    if (!f) return kValue;
    const bool start = a.size() > 2 && !a[0].missing();
    const auto g = calc.grid(a[a.size() - 2]);
    Operand now = start ? a[0] : Operand(g->cells.empty() ? Scalar{} : g->cells[0]);
    if (now.kind == Operand::Kind::Refs) now = calc.grid(now);
    Grid out(Steps ? g->rows : 1, Steps ? g->cols : 1);
    for (size_t i = 0; i < g->cells.size(); ++i) {
        if (i || start) {
            const Operand args[] = {now, Operand(g->cells[i])};
            now = Steps ? Operand(calc.invokeOne(*f, args)) : calc.invoke(*f, args);
            if (now.kind == Operand::Kind::Refs) now = calc.grid(now);
        }
        if (Steps) out.cells[i] = calc.single(now);
    }
    return Steps ? Operand(std::move(out)) : now;
}

template <bool Rows>
Operand byLine(Calc& calc, Args a) {
    const Lambda* f = lambdaAt(a, 1);
    if (!f) return kValue;
    const auto g = calc.grid(a[0]);
    const uint32_t n = Rows ? g->rows : g->cols, m = Rows ? g->cols : g->rows;
    Grid out(Rows ? n : 1, Rows ? 1 : n);
    for (uint32_t i = 0; i < n; ++i) {
        Grid line(Rows ? 1 : m, Rows ? m : 1);
        for (uint32_t k = 0; k < m; ++k) line.cells[k] = Rows ? g->at(i, k) : g->at(k, i);
        const Operand args[] = {Operand(std::move(line))};
        out.cells[i] = calc.invokeOne(*f, args);
    }
    return out;
}

Operand makeArray(Calc& calc, Args a) {
    const Lambda* f = lambdaAt(a, 2);
    const double r = std::trunc(numArg(a, 0)), c = std::trunc(numArg(a, 1));
    if (!f || r < 1 || c < 1 || r * c > static_cast<double>(kMaxCells)) return kValue;
    Grid out(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
    for (uint32_t y = 0; y < out.rows; ++y)
        for (uint32_t x = 0; x < out.cols; ++x) {
            const Operand args[] = {Operand(y + 1.0), Operand(x + 1.0)};
            out.at(y, x) = calc.invokeOne(*f, args);
        }
    return out;
}

// ---- shapes --------------------------------------------------------------------

Operand line(std::vector<Scalar> items, bool down) {
    if (items.empty()) return CellError::Calc;
    if (items.size() > (down ? kMaxRows : kMaxCols)) return CellError::Num;
    const auto n = static_cast<uint32_t>(items.size());
    Grid g(down ? n : 1, down ? 1 : n);
    g.cells = std::move(items);
    for (Scalar& s : g.cells)
        if (s.kind == CellKind::Empty) s = Scalar::number(0);
    return g;
}

template <bool Down>
Operand flatten(Calc& calc, Args a) {  // (array, passed over: 1 blanks, 2 errors, 3 both, by column)
    const auto g = calc.grid(a[0]);
    const double skip = numArg(a, 1);
    const bool byColumn = numArg(a, 2) != 0;
    std::vector<Scalar> items;
    const auto take = [&](const Scalar& s) {
        if ((s.kind == CellKind::Empty && (skip == 1 || skip == 3)) || (s.isError() && skip >= 2)) return;
        items.push_back(s);
    };
    if (byColumn)
        for (uint32_t c = 0; c < g->cols; ++c)
            for (uint32_t r = 0; r < g->rows; ++r) take(g->at(r, c));
    else
        for (const Scalar& s : g->cells) take(s);
    return line(std::move(items), Down);
}

template <bool Rows>
Operand wrap(Calc& calc, Args a) {  // (row or column, how many to a line, filler)
    const auto g = calc.grid(a[0]);
    const double by = std::trunc(numArg(a, 1));
    if (g->rows != 1 && g->cols != 1) return kValue;
    if (by < 1) return CellError::Num;
    const auto n = static_cast<uint32_t>(g->cells.size()), wide = static_cast<uint32_t>(std::min<double>(by, n)), lines = (n + wide - 1) / wide;
    Grid out(Rows ? lines : wide, Rows ? wide : lines);
    const Scalar filler = given(a, 2) ? calc.single(a[2]) : Scalar::error(CellError::NA);
    for (uint32_t i = 0; i < lines * wide; ++i) (Rows ? out.at(i / wide, i % wide) : out.at(i % wide, i / wide)) = i < n ? g->cells[i] : filler;
    return out;
}

Operand expand(Calc& calc, Args a) {  // (array, rows, columns, filler)
    const auto g = calc.grid(a[0]);
    const double r = std::trunc(numArg(a, 1, g->rows)), c = std::trunc(numArg(a, 2, g->cols));
    if (r < g->rows || c < g->cols) return kValue;
    if (r * c > static_cast<double>(kMaxCells)) return CellError::Num;
    const Scalar filler = given(a, 3) ? calc.single(a[3]) : Scalar::error(CellError::NA);
    Grid out(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
    for (uint32_t y = 0; y < out.rows; ++y)
        for (uint32_t x = 0; x < out.cols; ++x) out.at(y, x) = y < g->rows && x < g->cols ? g->at(y, x) : filler;
    return out;
}

Operand trimRange(Calc& calc, Args a) {  // (range, rows, columns): 1 leading, 2 trailing, 3 both
    const auto g = calc.grid(a[0]);
    const int rows = static_cast<int>(numArg(a, 1, 3)), cols = static_cast<int>(numArg(a, 2, 3));
    uint32_t r0 = 0, r1 = g->rows, c0 = 0, c1 = g->cols;
    const auto blankRow = [&](uint32_t r) {
        for (uint32_t c = 0; c < g->cols; ++c)
            if (g->at(r, c).kind != CellKind::Empty) return false;
        return true;
    };
    const auto blankCol = [&](uint32_t c) {
        for (uint32_t r = 0; r < g->rows; ++r)
            if (g->at(r, c).kind != CellKind::Empty) return false;
        return true;
    };
    while ((rows & 1) && r0 < r1 && blankRow(r0)) ++r0;
    while ((rows & 2) && r1 > r0 && blankRow(r1 - 1)) --r1;
    while ((cols & 1) && c0 < c1 && blankCol(c0)) ++c0;
    while ((cols & 2) && c1 > c0 && blankCol(c1 - 1)) --c1;
    if (r0 == r1 || c0 == c1) return CellError::Ref;
    if (a[0].kind == Operand::Kind::Refs) {
        const Area& o = a[0].refs[0];
        return Area{o.sheet, o.r0 + r0, o.c0 + c0, o.r0 + r1 - 1, o.c0 + c1 - 1};
    }
    Grid out(r1 - r0, c1 - c0);
    for (uint32_t r = 0; r < out.rows; ++r)
        for (uint32_t c = 0; c < out.cols; ++c) out.at(r, c) = g->at(r0 + r, c0 + c);
    return out;
}

// ---- text ----------------------------------------------------------------------

std::string valueText(const Scalar& s, bool strict) {
    if (!strict || s.kind != CellKind::String) return toText(s);
    std::string out = "\"";
    for (const char c : s.str) {
        out += c;
        if (c == '"') out += c;
    }
    return out + '"';
}

Operand arrayToText(Calc& calc, Args a) {
    const auto g = calc.grid(a[0]);
    const bool strict = numArg(a, 1) == 1;
    std::string out = strict ? "{" : "";
    for (uint32_t r = 0; r < g->rows; ++r)
        for (uint32_t c = 0; c < g->cols; ++c) {
            if (c) out += strict ? "," : ", ";
            else if (r) out += strict ? ";" : ", ";
            out += valueText(g->at(r, c), strict);
        }
    return Scalar::text(out + (strict ? "}" : ""));
}

bool pattern(Args a, size_t at, size_t caseAt, std::regex& out) {
    try {
        auto how = std::regex::ECMAScript;
        if (numArg(a, caseAt) != 0) how |= std::regex::icase;
        out = std::regex(textArg(a, at), how);
        return true;
    } catch (const std::regex_error&) {
        return false;
    }
}
// The matcher recurses by the length of the text in some standard libraries.
constexpr size_t kMaxMatched = 8192;

Operand regexTest(Calc&, Args a) {
    std::regex p;
    const std::string s = textArg(a, 0);
    if (s.size() > kMaxMatched || !pattern(a, 1, 2, p)) return kValue;
    return Scalar::boolean(std::regex_search(s, p));
}
Operand regexExtract(Calc&, Args a) {  // (text, pattern, 0 the first, 1 all, 2 the first's groups, case)
    std::regex p;
    const std::string s = textArg(a, 0);
    if (s.size() > kMaxMatched || !pattern(a, 1, 3, p)) return kValue;
    const double what = numArg(a, 2);
    std::vector<Scalar> found;
    if (what == 1) {
        for (auto it = std::sregex_iterator(s.begin(), s.end(), p); it != std::sregex_iterator(); ++it) found.push_back(Scalar::text(it->str()));
    } else {
        std::smatch m;
        if (std::regex_search(s, m, p))
            for (size_t i = what == 2 ? 1 : 0; i < (what == 2 ? m.size() : 1); ++i) found.push_back(Scalar::text(m[i].str()));
    }
    if (found.empty()) return CellError::NA;
    if (found.size() == 1) return found[0];
    return line(std::move(found), what == 1);
}
Operand regexReplace(Calc&, Args a) {  // (text, pattern, by, which: 0 all, case)
    std::regex p;
    const std::string s = textArg(a, 0), by = textArg(a, 2);
    if (s.size() > kMaxMatched || !pattern(a, 1, 4, p)) return kValue;
    double which = std::trunc(numArg(a, 3));
    if (which == 0) return Scalar::text(std::regex_replace(s, p, by));
    std::vector<std::smatch> all(std::sregex_iterator(s.begin(), s.end(), p), std::sregex_iterator{});
    if (which < 0) which += static_cast<double>(all.size()) + 1;
    if (which < 1 || which > static_cast<double>(all.size())) return Scalar::text(s);
    const std::smatch& m = all[static_cast<size_t>(which) - 1];
    return Scalar::text(s.substr(0, static_cast<size_t>(m.position())) + m.format(by) + s.substr(static_cast<size_t>(m.position() + m.length())));
}

Operand encodeUrl(Calc&, Args a) {
    std::string out;
    for (const char c : textArg(a, 0)) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || std::string_view("-_.~").find(c) != std::string_view::npos) {
            out += c;
            continue;
        }
        const auto b = static_cast<uint8_t>(c);
        out += '%';
        out += "0123456789ABCDEF"[b >> 4];
        out += "0123456789ABCDEF"[b & 15];
    }
    return Scalar::text(std::move(out));
}

// Full-width letters to the plain ones, and back.
template <bool Narrow>
Operand width(Calc&, Args a) {
    const std::string s = textArg(a, 0);
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const auto b = static_cast<uint8_t>(s[i]);
        if (Narrow && b >= 0xE3 && i + 2 < s.size()) {
            const uint32_t cp = ((b & 0x0Fu) << 12) | ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) | (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
            if (b < 0xF0 && ((cp >= 0xFF01 && cp <= 0xFF5E) || cp == 0x3000)) {
                out += cp == 0x3000 ? ' ' : static_cast<char>(cp - 0xFEE0);
                i += 2;
                continue;
            }
        }
        if (!Narrow && b >= 0x20 && b < 0x7F) {
            const uint32_t cp = b == 0x20 ? 0x3000 : b + 0xFEE0u;
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
            continue;
        }
        out += s[i];
    }
    return Scalar::text(std::move(out));
}

// Those that count bytes count characters where the language has no two-byte
// ones, so they are the plain functions.
template <char Which>
Operand asPlain(Calc& calc, Args a) {
    constexpr const char* name = Which == 'n' ? "LEN" : Which == 'l' ? "LEFT" : Which == 'r' ? "RIGHT" : Which == 'm' ? "MID" : Which == 'f' ? "FIND" : Which == 's' ? "SEARCH" : "REPLACE";
    return findFunction(name)->body(calc, a);
}

const FunctionEntry kArrays[] = {
    {"MAP", {"a", 2, 255, true}, map},
    {"REDUCE", {"a", 2, 3, true}, reduce<false>},
    {"SCAN", {"a", 2, 3, true}, reduce<true>},
    {"BYROW", {"a", 2, 2, true}, byLine<true>},
    {"BYCOL", {"a", 2, 2, true}, byLine<false>},
    {"MAKEARRAY", {"nna", 3, 3, true}, makeArray},
    {"TOCOL", {"ann", 1, 3, true}, flatten<true>},
    {"TOROW", {"ann", 1, 3, true}, flatten<false>},
    {"WRAPROWS", {"ana", 2, 3, true}, wrap<true>},
    {"WRAPCOLS", {"ana", 2, 3, true}, wrap<false>},
    {"EXPAND", {"anna", 2, 4, true}, expand},
    {"TRIMRANGE", {"rnn", 1, 3, true}, trimRange},
    {"SINGLE", {"r", 1, 1, false}, [](Calc& c, Args a) -> Operand { return c.single(a[0]); }},
    {"AREAS", {"r", 1, 1, false}, [](Calc&, Args a) -> Operand {
         return a[0].kind != Operand::Kind::Refs ? Operand(kValue) : Operand(static_cast<double>(a[0].refs.size()));
     }},
    {"ARRAYTOTEXT", {"an", 1, 2, false}, arrayToText},
    {"VALUETOTEXT", {"en", 1, 2, false}, [](Calc&, Args a) -> Operand { return Scalar::text(valueText(a[0].one, numArg(a, 1) == 1)); }},
    {"REGEXTEST", {"ttn", 2, 3, false}, regexTest},
    {"REGEXEXTRACT", {"ttnn", 2, 4, true}, regexExtract},
    {"REGEXREPLACE", {"tttnn", 3, 5, false}, regexReplace},
    {"ENCODEURL", {"t", 1, 1, false}, encodeUrl},
    {"ASC", {"t", 1, 1, false}, width<true>},
    {"DBCS", {"t", 1, 1, false}, width<false>},
    {"JIS", {"t", 1, 1, false}, width<false>},
    {"LENB", {"t", 1, 1, false}, asPlain<'n'>},
    {"LEFTB", {"tn", 1, 2, false}, asPlain<'l'>},
    {"RIGHTB", {"tn", 1, 2, false}, asPlain<'r'>},
    {"MIDB", {"tnn", 3, 3, false}, asPlain<'m'>},
    {"FINDB", {"ttn", 2, 3, false}, asPlain<'f'>},
    {"SEARCHB", {"ttn", 2, 3, false}, asPlain<'s'>},
    {"REPLACEB", {"tnnt", 4, 4, false}, asPlain<'p'>},
};

}  // namespace

std::span<const FunctionEntry> arrayFunctions() { return kArrays; }

}  // namespace bro::office
