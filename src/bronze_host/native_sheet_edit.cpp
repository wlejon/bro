// What js/office_sheet_edit.js and js/office_sheet_shown.js do to a workbook as a
// whole: rows and columns put in and taken out, its earlier states, formulas that
// are in no cell, and what conditional formats go by.

#include "bronze_host/native_sheet_book.h"
#include "office/formula.h"
#include "office/sheet_ask.h"

#include "embed/embed_clone.h"

#include <algorithm>

namespace bro::bronze_host {

using namespace bro::office;

namespace {

// (rows, insert, at, count, from, to), from argument `i` on.
Shift shiftAt(std::span<const Value> a, size_t i, uint32_t sheet) {
    Shift s;
    s.sheet = sheet;
    s.rows = boolAt(a, i);
    s.insert = boolAt(a, i + 1);
    const auto number = [&](size_t k) { return static_cast<uint32_t>(std::clamp(numAt(a, i + k), 0.0, double{kMaxRows})); };
    s.at = number(2);
    s.count = number(3);
    s.from = number(4);
    s.to = std::min(number(5), (s.rows ? kMaxCols : kMaxRows) - 1);
    return s;
}

std::string textAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    return ev::isString(v) ? ev::toUtf8(v) : std::string();
}

std::string formulaAt(std::span<const Value> a, size_t i) {
    std::string text = textAt(a, i);
    if (!text.empty() && text[0] == '=') text.erase(0, 1);
    return text;
}

// Ranges as [r0, c0, r1, c1, r0, ...].
std::vector<Area> areasAt(std::span<const Value> a, size_t i, uint32_t sheet) {
    std::vector<Area> out;
    const Value list = argAt(a, i);
    if (!ev::isArray(list)) return out;
    const uint32_t n = ev::clone::arrayLength(list);
    const auto at = [&](uint32_t k) {
        const Value v = ev::clone::arrayElement(list, k);
        return ev::isNumber(v) ? static_cast<uint32_t>(std::clamp(ev::toDouble(v), 0.0, double{kMaxRows - 1})) : 0u;
    };
    for (uint32_t k = 0; k + 3 < n; k += 4) out.push_back({sheet, at(k), at(k + 1), at(k + 2), at(k + 3)});
    return out;
}

Value shift(Value self, std::span<const Value> a) {  // (sheet, rows, insert, at, count, from, to, only ask); why not, or null
    HostBook& b = bookOf(self);
    const Shift s = shiftAt(a, 1, sheetAt(b, a));
    const std::string why = shiftProblem(b.book, s);
    if (!why.empty()) return ev::fromUtf8(why);
    if (!boolAt(a, 7)) shiftCells(b.book, s);
    return ev::null();
}

Value dropTable(Value self, std::span<const Value> a) {  // (table, its columns that go, or null for all of it)
    HostBook& b = bookOf(self);
    const Value list = argAt(a, 1);
    std::vector<std::string> columns;
    if (ev::isArray(list))
        for (uint32_t i = 0; i < ev::clone::arrayLength(list); ++i) columns.push_back(ev::toUtf8(ev::clone::arrayElement(list, i)));
    dropTableReferences(b.book, textAt(a, 0), ev::isArray(list) ? &columns : nullptr);
    return ev::undefined();
}

bool spills(const Book& book) {
    return std::any_of(book.sheets.begin(), book.sheets.end(), [](const auto& s) {
        return std::any_of(s->formulas.begin(), s->formulas.end(), [](const Formula& f) { return f.live && f.spills; });
    });
}

Value rewind(Value self, std::span<const Value> a) {
    HostBook& b = bookOf(self);
    const bool before = spills(b.book);
    if (!b.history.rewind(b.book, static_cast<uint32_t>(std::max(0.0, numAt(a, 0))))) return ev::throwRangeError("rewind: there is no such mark");
    // Which cells a result fills is not among what the engine looks for changes in.
    if (before || spills(b.book)) b.engine.reset();
    return ev::undefined();
}

std::shared_ptr<const Expr> parsed(const std::string& text) {
    std::string err;
    auto e = parseFormula(text, err);
    if (!e) ev::throwError("'=" + text + "' is not a formula: " + err);
    return e;
}

double wallClock(const HostBook& b, std::span<const Value> a, size_t i) { return serialOfMs(numAt(a, i), b.book.date1904); }

Value evaluate(Value self, std::span<const Value> a) {  // (sheet, row, col, formula, now); after calc
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a), r = rowAt(a, 1), c = colAt(a, 2);
    const auto e = parsed(formulaAt(a, 3));
    std::string missing;
    Operand v;
    {
        BookAsker asker(b.book, wallClock(b, a, 4));
        v = asker.ask(e, s, r, c);
        for (const std::string& f : asker.unsupported()) missing += (missing.empty() ? "" : ", ") + f;
    }
    if (!missing.empty()) return ev::throwError(missing + " is not calculated here");
    if (v.kind == Operand::Kind::One) return scalarValue(v.one);
    if (v.kind != Operand::Kind::Many || !v.many) return ev::null();
    const Grid& g = *v.many;
    if (g.rows == 1 && g.cols == 1) return scalarValue(g.at(0, 0));
    return hostArrayOf(g.rows, [&](size_t y) {
        return hostArrayOf(g.cols, [&](size_t x) { return scalarValue(g.at(static_cast<uint32_t>(y), static_cast<uint32_t>(x))); });
    });
}

// (sheet, r0, c0, r1, c1, formula, row, col, now): for each cell of the range
// whether the formula holds there, given as for the cell at (row, col).
Value holds(Value self, std::span<const Value> a) {
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a);
    const Area area = areaAt(a, 1, s);
    const std::string text = formulaAt(a, 5);
    const uint32_t row = rowAt(a, 6), col = colAt(a, 7);
    if ((uint64_t{area.r1 - area.r0} + 1) * (uint64_t{area.c1 - area.c0} + 1) > 4'000'000) return ev::throwRangeError("the range is too large");
    std::vector<uint8_t> out;
    {
        BookAsker asker(b.book, wallClock(b, a, 8));
        for (uint32_t r = area.r0; r <= area.r1; ++r)
            for (uint32_t c = area.c0; c <= area.c1; ++c) {
                std::string err;
                const auto e = parseFormula(moveFormula(text, int64_t{r} - row, int64_t{c} - col), err);
                out.push_back(e && asker.holds(e, s, r, c) ? 1 : 0);
            }
    }
    return officeUint8(out);
}

Value numbers(Value self, std::span<const Value> a) {  // (sheet, ranges): the bytes of doubles, in order
    const HostBook& b = bookOf(self);
    const std::vector<double> v = sortedNumbers(b.book, areasAt(a, 1, sheetAt(b, a)));
    return officeUint8(reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof(double));
}

Value keys(Value self, std::span<const Value> a) {  // (sheet, r0, c0, r1, c1): by row, one list
    const HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a);
    const Area area = areaAt(a, 1, s);
    const uint32_t cols = area.c1 - area.c0 + 1;
    return hostArrayOf(size_t{area.r1 - area.r0 + 1} * cols, [&](size_t i) {
        return ev::fromUtf8(valueKey(b.book, b.book.sheets[s]->find(area.r0 + static_cast<uint32_t>(i / cols), area.c0 + static_cast<uint32_t>(i % cols))));
    });
}

Value repeated(Value self, std::span<const Value> a) {  // (sheet, ranges)
    const HostBook& b = bookOf(self);
    const std::vector<std::string> v = repeatedKeys(b.book, areasAt(a, 1, sheetAt(b, a)));
    return hostArrayOf(v.size(), [&](size_t i) { return ev::fromUtf8(v[i]); });
}

// How many UTF-16 units the first `bytes` of a UTF-8 text are.
size_t unitsIn(const std::string& text, size_t bytes) {
    size_t n = 0;
    for (size_t i = 0; i < bytes && i < text.size(); ++i) {
        const auto c = static_cast<uint8_t>(text[i]);
        if ((c & 0xC0) != 0x80) n += c >= 0xF0 ? 2 : 1;
    }
    return n;
}

}  // namespace

void decorateSheetEdits(ObjectBuilder& p) {
    p.def("shift", 8, shift);
    p.def("dropTable", 2, dropTable);
    p.def("mark", 0, [](Value self, std::span<const Value>) -> Value {
        HostBook& b = bookOf(self);
        return ev::fromDouble(b.history.mark(b.book));
    });
    p.def("rewind", 1, rewind);
    p.def("evaluate", 5, evaluate);
    p.def("holds", 9, holds);
    p.def("numbers", 2, numbers);
    p.def("keys", 5, keys);
    p.def("repeated", 2, repeated);
}

void installSheetEdits(ObjectBuilder& office) {
    // (text, changed sheet, whether the text is on it, rows, insert, at, count, from, to)
    office.def("shiftReferences", 9, [](Value, std::span<const Value> a) -> Value {
        return ev::fromUtf8(shiftReferences(textAt(a, 0), shiftAt(a, 3, 0), textAt(a, 1), boolAt(a, 2)));
    });
    office.def("renameReferences", 3, [](Value, std::span<const Value> a) -> Value {  // (text, from, to), '' for a sheet that went
        return ev::fromUtf8(renameFormulaSheet(textAt(a, 0), textAt(a, 1), textAt(a, 2)));
    });
    office.def("moveFormula", 3, [](Value, std::span<const Value> a) -> Value {  // (text, rows, columns)
        return ev::fromUtf8(moveFormula(textAt(a, 0), i64At(a, 1), i64At(a, 2)));
    });
    // What is wrong with a formula's text and where in it, its '=' counted; or null.
    office.def("formulaFault", 1, [](Value, std::span<const Value> a) -> Value {
        const std::string whole = textAt(a, 0), text = formulaAt(a, 0);
        const FormulaFault f = formulaFault(text);
        if (f.why.empty()) return ev::null();
        ObjectBuilder o;
        o.set("why", f.why);
        o.set("at", static_cast<double>(unitsIn(text, f.at) + (whole.size() - text.size())));
        return o.get();
    });
}

}  // namespace bro::bronze_host
