// The cells behind bro.sheet (src/office/sheet_book.h) as js/office_sheet.js
// uses them: sheets, rows and columns by number from 0, formats by their place in
// the workbook's list. Values: a number, a string, a boolean, a Date, null for an
// empty cell, `{ error }`; to write, also `{ formula }` and `{ text }`.

#include "bronze_host/native_sheet_book.h"
#include "office/formula.h"
#include "office/xml.h"

#include "embed/embed_clone.h"

#include <brotable/api.h>
#include <brotable/table.h>

#include <algorithm>
#include <cmath>

namespace bro::bronze_host {

using namespace bro::office;

namespace {

HostClass g_bookClass;

uint32_t whole(std::span<const Value> a, size_t i, uint32_t below, const char* what) {
    const double d = numAt(a, i);
    if (!(d >= 0 && d < below)) ev::throwRangeError(std::string(what) + " is out of a sheet's range");
    return static_cast<uint32_t>(d);
}

double msOfSerial(double serial, bool date1904) {
    const double days = date1904 ? serial - 24107 : serial - (serial >= 60 ? 25569 : 25568);
    return std::round(days * 86400000.0);
}

}  // namespace

HostBook& bookOf(Value self) {
    auto* b = static_cast<HostBook*>(g_bookClass.unwrap(self));
    if (!b) ev::throwTypeError("this is not a workbook");
    return *b;
}

uint32_t sheetAt(const HostBook& b, std::span<const Value> a) {
    const double d = numAt(a, 0);
    if (!(d >= 0 && d < static_cast<double>(b.book.sheets.size()))) ev::throwRangeError("there is no such sheet");
    return static_cast<uint32_t>(d);
}
uint32_t rowAt(std::span<const Value> a, size_t i) { return whole(a, i, kMaxRows, "the row"); }
uint32_t colAt(std::span<const Value> a, size_t i) { return whole(a, i, kMaxCols, "the column"); }
Area areaAt(std::span<const Value> a, size_t i, uint32_t sheet) {
    const Area area{sheet, rowAt(a, i), colAt(a, i + 1), rowAt(a, i + 2), colAt(a, i + 3)};
    if (area.r1 < area.r0 || area.c1 < area.c0) ev::throwRangeError("the range ends before it begins");
    return area;
}

double serialOfMs(double ms, bool date1904) {
    const double days = ms / 86400000.0;
    if (date1904) return days + 24107;
    const double serial = days + 25568;  // before March 1900 there is no 29 February to count
    return serial >= 60 ? serial + 1 : serial;
}

Value cellValue(const HostBook& b, const Cell* c) {
    if (!c) return ev::null();
    switch (c->kind) {
        case CellKind::Empty: return ev::null();
        case CellKind::Number:
            if (c->style < b.book.dateStyles.size() && b.book.dateStyles[c->style] == 1 && c->num >= 0)
                return officeDate(msOfSerial(c->num, b.book.date1904));
            return ev::fromDouble(c->num);
        case CellKind::String: return ev::fromUtf8(b.book.text(c->str));
        case CellKind::Bool: return ev::fromBool(c->num != 0);
        case CellKind::Error: {
            ObjectBuilder e;
            e.set("error", cellErrorText(static_cast<CellError>(static_cast<int>(c->num))));
            return e.get();
        }
    }
    return ev::null();
}

namespace {

void setText(HostBook& b, uint32_t s, uint32_t r, uint32_t c, const std::string& text) {
    if (text.size() > 32767) {
        const auto chars = std::count_if(text.begin(), text.end(), [](char ch) { return (static_cast<uint8_t>(ch) & 0xC0) != 0x80; });
        if (chars > 32767) ev::throwRangeError(cellName(r, c) + ": a cell holds at most 32767 characters");
    }
    b.book.setText(s, r, c, text);
}

void setFormula(HostBook& b, uint32_t s, uint32_t r, uint32_t c, std::string_view text, const Area* area) {
    if (!text.empty() && text[0] == '=') text.remove_prefix(1);
    const std::string err = b.book.setFormula(s, r, c, text, area);
    if (!err.empty()) ev::throwError(cellName(r, c) + ": '=" + std::string(text) + "' is not a formula: " + err);
}

// Writes one value. True when a date went into a cell whose own format is not a
// date's: the module puts one on top of it.
bool setValue(HostBook& b, uint32_t s, uint32_t r, uint32_t c, Value v, bool formulas) {
    Book& book = b.book;
    if (ev::isNumber(v)) {
        const double d = ev::toDouble(v);
        if (std::isfinite(d)) book.setNumber(s, r, c, d);
        else book.setError(s, r, c, CellError::Num);
    } else if (ev::isString(v)) {
        const std::string text = ev::toUtf8(v);
        if (formulas && text.size() > 1 && text[0] == '=') setFormula(b, s, r, c, text, nullptr);
        else setText(b, s, r, c, text);
    } else if (ev::isBool(v)) {
        book.setBool(s, r, c, ev::toBool(v));
    } else if (ev::isNull(v) || ev::isUndefined(v)) {
        book.setEmpty(s, r, c);
    } else if (ev::isBigInt(v)) {
        const std::string digits = ev::toUtf8(v);
        if (digits.size() <= 15) book.setNumber(s, r, c, static_cast<double>(ev::toInt64(v)));
        else setText(b, s, r, c, digits);
    } else if (ev::isObject(v)) {
        double ms = 0;
        if (officeDateMs(v, ms)) {
            const double serial = serialOfMs(ms, book.date1904);
            if (serial < 0) ev::throwRangeError(cellName(r, c) + ": a sheet has no dates before " + (book.date1904 ? "1904" : "1900"));
            book.setNumber(s, r, c, serial);
            Cell& cell = book.sheets[s]->at(r, c);
            if (book.isDate(cell.style)) return false;
            if (cell.style != 0) return true;
            cell.style = serial == std::floor(serial) ? b.dateStyle : b.dateTimeStyle;
            return false;
        }
        if (const Value f = ev::getProperty(v, "formula"); ev::isString(f)) {
            Area area{s, r, c, r, c};
            const Value over = ev::getProperty(v, "range");
            if (ev::isString(over)) {
                if (!parseArea(ev::toUtf8(over), area) || area.r0 != r || area.c0 != c)
                    ev::throwTypeError(cellName(r, c) + ": an array formula's range begins at its own cell");
                area.sheet = s;
            }
            setFormula(b, s, r, c, ev::toUtf8(f), ev::isString(over) ? &area : nullptr);
        } else if (const Value t = ev::getProperty(v, "text"); ev::isString(t)) {
            setText(b, s, r, c, ev::toUtf8(t));
        } else if (const Value e = ev::getProperty(v, "error"); ev::isString(e)) {
            CellError error;
            if (!parseCellError(ev::toUtf8(e), error)) ev::throwTypeError(cellName(r, c) + ": '" + ev::toUtf8(e) + "' is not an error");
            book.setError(s, r, c, error);
        } else {
            ev::throwTypeError(cellName(r, c) + ": a cell holds a number, a string, a boolean, a Date, { formula }, { text } or { error }");
        }
    } else {
        ev::throwTypeError(cellName(r, c) + ": this kind of value does not go in a cell");
    }
    return false;
}

Value setRows(Value self, std::span<const Value> a) {  // (sheet, row, col, rows, formulas)
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a), r0 = rowAt(a, 1), c0 = colAt(a, 2);
    const Value rows = argAt(a, 3);
    const bool formulas = boolAt(a, 4);
    if (!ev::isArray(rows)) return ev::throwTypeError("rows are an array of arrays");
    const uint32_t n = ev::clone::arrayLength(rows);
    if (uint64_t{r0} + n > kMaxRows) return ev::throwRangeError("there are more rows than a sheet holds");
    Value restyle = ev::makeArray(0);
    uint32_t restyled = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const Value row = ev::clone::arrayElement(rows, i);
        if (ev::isUndefined(row) || ev::isNull(row)) continue;
        if (!ev::isArray(row)) return ev::throwTypeError("row " + std::to_string(i) + " is not an array");
        const uint32_t m = ev::clone::arrayLength(row);
        if (uint64_t{c0} + m > kMaxCols) return ev::throwRangeError("row " + std::to_string(i) + " is wider than a sheet");
        for (uint32_t k = 0; k < m; ++k)
            if (setValue(b, s, r0 + i, c0 + k, ev::clone::arrayElement(row, k), formulas)) {
                restyle = ev::setElement(restyle, restyled++, ev::fromDouble(r0 + i));
                restyle = ev::setElement(restyle, restyled++, ev::fromDouble(c0 + k));
            }
    }
    return restyled ? restyle : ev::null();
}

Value getRows(Value self, std::span<const Value> a) {  // (sheet, r0, c0, r1, c1)
    const HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a);
    const Area area = areaAt(a, 1, s);
    const uint32_t rows = area.r1 - area.r0 + 1, cols = area.c1 - area.c0 + 1;
    const Sheet& sheet = *b.book.sheets[s];
    Value out = ev::clone::newArray(rows);
    for (uint32_t r = 0; r < rows; ++r) {
        Value row = ev::clone::newArray(cols);
        for (uint32_t c = 0; c < cols; ++c) row = ev::clone::arrayPut(row, c, cellValue(b, sheet.find(area.r0 + r, area.c0 + c)));
        out = ev::clone::arrayPut(out, r, row);
    }
    return out;
}

// ---- tables (docs/table-api.js) ------------------------------------------------

// One type for a column: f64 for numbers, and for dates as milliseconds since
// 1970; bool; else string.
Value toTable(Value self, std::span<const Value> a) {  // (sheet, r0, c0, r1, c1, header)
    const HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a);
    const Area area = areaAt(a, 1, s);
    const Sheet& sheet = *b.book.sheets[s];
    const bool header = boolAt(a, 5);
    const uint32_t first = area.r0 + (header ? 1 : 0);
    std::vector<brotable::ColumnDef> columns;
    const auto textOf = [&](const Cell& c) {
        if (c.kind == CellKind::String) return b.book.text(c.str);
        if (c.kind == CellKind::Bool) return std::string(c.num != 0 ? "TRUE" : "FALSE");
        if (c.kind == CellKind::Error) return std::string(cellErrorText(static_cast<CellError>(static_cast<int>(c.num))));
        std::string out;
        appendNumber(out, c.num);
        return out;
    };
    std::vector<uint8_t> dates;
    for (uint32_t c = area.c0; c <= area.c1; ++c) {
        bool numbers = true, bools = true, any = false, dated = true;
        for (uint32_t r = first; r <= area.r1 && r < sheet.rows.size(); ++r) {
            const Cell* cell = sheet.find(r, c);
            if (!cell || cell->kind == CellKind::Empty || cell->kind == CellKind::Error) continue;
            any = true;
            numbers = numbers && cell->kind == CellKind::Number;
            bools = bools && cell->kind == CellKind::Bool;
            dated = dated && cell->kind == CellKind::Number && b.book.isDate(cell->style) && b.book.dateStyles[cell->style] == 1;
        }
        const Cell* name = header ? sheet.find(area.r0, c) : nullptr;
        std::string title = name && name->kind != CellKind::Empty ? textOf(*name) : columnName(c);
        const std::string base = title;
        for (int k = 2; std::any_of(columns.begin(), columns.end(), [&](const auto& d) { return d.name == title; }); ++k)
            title = base + "_" + std::to_string(k);
        columns.push_back({title, any && numbers ? brotable::ColType::F64 : any && bools ? brotable::ColType::Bool : brotable::ColType::String});
        dates.push_back(any && dated ? 1 : 0);
    }
    auto table = std::make_shared<brotable::Table>(columns);
    std::vector<brotable::ScalarValue> row(columns.size());
    for (uint32_t r = first; r <= area.r1; ++r) {
        for (size_t i = 0; i < columns.size(); ++i) {
            const Cell* cell = sheet.find(r, area.c0 + static_cast<uint32_t>(i));
            using brotable::ScalarValue;
            if (!cell || cell->kind == CellKind::Empty || (cell->kind == CellKind::Error && columns[i].type != brotable::ColType::String))
                row[i] = ScalarValue::makeNull();
            else if (columns[i].type == brotable::ColType::F64)
                row[i] = ScalarValue::makeF64(dates[i] ? msOfSerial(cell->num, b.book.date1904) : cell->num);
            else if (columns[i].type == brotable::ColType::Bool)
                row[i] = ScalarValue::makeBool(cell->num != 0);
            else
                row[i] = ScalarValue::makeString(textOf(*cell));
        }
        table->appendRow(row);
    }
    return brotable::api::wrapTable(std::move(table));
}

Value fromTable(Value self, std::span<const Value> a) {  // (sheet, row, col, table, header, date columns)
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a), r0 = rowAt(a, 1), c0 = colAt(a, 2);
    const auto snap = brotable::api::snapshotOrTableOf(argAt(a, 3));
    if (!snap) return ev::throwTypeError("a bro.table Table or TableSnapshot is needed");
    const bool header = boolAt(a, 4);
    const size_t cols = snap->columnCount();
    if (r0 + snap->rowCount() + (header ? 1 : 0) > kMaxRows || c0 + cols > kMaxCols)
        return ev::throwRangeError("the table is larger than a sheet");
    std::vector<uint8_t> dates(cols, 0);
    if (const Value list = argAt(a, 5); ev::isArray(list))
        for (uint32_t i = 0; i < ev::clone::arrayLength(list); ++i) {
            const int k = brotable::api::resolveColumnArg(snap->schema, ev::clone::arrayElement(list, i));
            if (k < 0) return ev::throwError("the table has no column '" + ev::toUtf8(ev::clone::arrayElement(list, i)) + "'");
            dates[static_cast<size_t>(k)] = 1;
        }
    uint32_t r = r0;
    if (header) {
        for (size_t c = 0; c < cols; ++c) setText(b, s, r, c0 + static_cast<uint32_t>(c), snap->schema.columns[c].name);
        ++r;
    }
    for (const auto& chunk : snap->chunks)
        for (uint32_t i = 0; i < chunk.rowCount; ++i) {
            if (!chunk.isAlive(i)) continue;
            for (size_t c = 0; c < cols; ++c) {
                const auto col = c0 + static_cast<uint32_t>(c);
                const brotable::ColumnChunk& from = *chunk.columns[c];
                if (from.isNull(i)) {
                    b.book.setEmpty(s, r, col);
                    continue;
                }
                const brotable::ScalarValue v = from.readCell(i, snap->dict.get());
                double n = 0;
                switch (v.type) {
                    case brotable::ColType::String:
                    case brotable::ColType::Dict: setText(b, s, r, col, v.str); continue;
                    case brotable::ColType::Bool: b.book.setBool(s, r, col, v.u64 != 0); continue;
                    case brotable::ColType::I32:
                    case brotable::ColType::I64: n = static_cast<double>(v.i64); break;
                    case brotable::ColType::U32:
                    case brotable::ColType::U64: n = static_cast<double>(v.u64); break;
                    default: n = v.f64; break;
                }
                if (!std::isfinite(n)) {
                    b.book.setEmpty(s, r, col);
                    continue;
                }
                if (!dates[c]) {
                    b.book.setNumber(s, r, col, n);
                    continue;
                }
                const double serial = serialOfMs(n, b.book.date1904);
                b.book.setNumber(s, r, col, serial);
                b.book.sheets[s]->at(r, col).style = serial == std::floor(serial) ? b.dateStyle : b.dateTimeStyle;
            }
            ++r;
        }
    return ev::fromDouble(r - r0);
}

// ---- the workbook around the cells -----------------------------------------------

void forgetParsed(Book& book) {
    for (const auto& s : book.sheets)
        for (Formula& f : s->formulas) f.expr.reset(), f.broken = false;
    for (DefinedName& n : book.names) n.expr.reset();
}

// References to a sheet that is renamed, or gone (`to` empty).
void renameReferences(Book& book, const std::string& from, const std::string& to) {
    for (const auto& s : book.sheets)
        for (Formula& f : s->formulas)
            if (f.live && f.text.find('!') != std::string::npos) f.text = renameFormulaSheet(f.text, from, to);
    for (DefinedName& n : book.names) n.text = renameFormulaSheet(n.text, from, to);
    forgetParsed(book);
}

std::string textProp(Value o, const char* key) {
    const Value v = ev::getProperty(o, key);
    return ev::isString(v) ? ev::toUtf8(v) : std::string();
}

Value setNames(Value self, std::span<const Value> a) {  // [{ name, text, sheet }]
    Book& book = bookOf(self).book;
    const Value list = argAt(a, 0);
    book.names.clear();
    for (uint32_t i = 0; ev::isArray(list) && i < ev::clone::arrayLength(list); ++i) {
        const Value o = ev::clone::arrayElement(list, i);
        DefinedName n;
        n.name = textProp(o, "name");
        n.text = textProp(o, "text");
        const Value on = ev::getProperty(o, "sheet");
        n.sheet = ev::isNumber(on) ? static_cast<int32_t>(ev::toDouble(on)) : -1;
        book.names.push_back(std::move(n));
    }
    return ev::undefined();
}

Value getNames(Value self, std::span<const Value>) {
    const Book& book = bookOf(self).book;
    return hostArrayOf(book.names.size(), [&](size_t i) {
        ObjectBuilder o;
        o.set("name", book.names[i].name);
        o.set("text", book.names[i].text);
        o.set("sheet", book.names[i].sheet);
        return o.get();
    });
}

Value setTables(Value self, std::span<const Value> a) {  // [{ name, sheet, ref, header, totals, columns }]
    Book& book = bookOf(self).book;
    const Value list = argAt(a, 0);
    std::vector<TableRef> tables;
    for (uint32_t i = 0; ev::isArray(list) && i < ev::clone::arrayLength(list); ++i) {
        const Value o = ev::clone::arrayElement(list, i);
        TableRef t;
        t.name = textProp(o, "name");
        if (!parseArea(textProp(o, "ref"), t.area)) return ev::throwTypeError("table '" + t.name + "' has no range");
        t.area.sheet = static_cast<uint32_t>(ev::toDouble(ev::getProperty(o, "sheet")));
        if (t.area.sheet >= book.sheets.size()) return ev::throwRangeError("table '" + t.name + "' is on no sheet");
        t.header = ev::toBool(ev::getProperty(o, "header"));
        t.totals = ev::toBool(ev::getProperty(o, "totals"));
        const Value columns = ev::getProperty(o, "columns");
        for (uint32_t k = 0; ev::isArray(columns) && k < ev::clone::arrayLength(columns); ++k)
            t.columns.push_back(ev::toUtf8(ev::clone::arrayElement(columns, k)));
        tables.push_back(std::move(t));
    }
    book.tables = std::move(tables);
    return ev::undefined();
}

Value setDateStyles(Value self, std::span<const Value> a) {  // (kinds by format, date, date and time, 1904)
    HostBook& b = bookOf(self);
    std::vector<uint8_t> kinds;
    if (!officeBytes(argAt(a, 0), kinds)) return ev::throwTypeError("the kinds of the formats are bytes");
    b.book.dateStyles = std::move(kinds);
    b.dateStyle = static_cast<uint32_t>(numAt(a, 1));
    b.dateTimeStyle = static_cast<uint32_t>(numAt(a, 2));
    b.book.date1904 = boolAt(a, 3);
    return ev::undefined();
}

Value removeSheet(Value self, std::span<const Value> a) {
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a);
    const std::string name = b.book.sheets[s]->name;
    b.book.sheets.erase(b.book.sheets.begin() + s);
    b.book.tables.clear();  // the module sets them again, by the sheets' new places
    for (uint32_t i = s; i < b.book.sheets.size(); ++i)
        for (Formula& f : b.book.sheets[i]->formulas) f.area.sheet = i;
    std::erase_if(b.book.names, [&](const DefinedName& n) { return n.sheet == static_cast<int32_t>(s); });
    for (DefinedName& n : b.book.names)
        if (n.sheet > static_cast<int32_t>(s)) --n.sheet;
    renameReferences(b.book, name, {});
    return ev::undefined();
}

Value setStyle(Value self, std::span<const Value> a) {  // (sheet, r0, c0, r1, c1, format)
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a);
    const Area area = areaAt(a, 1, s);
    const auto style = static_cast<uint32_t>(std::max(0.0, numAt(a, 5)));
    Sheet& sheet = *b.book.sheets[s];
    if ((uint64_t{area.r1 - area.r0} + 1) * (uint64_t{area.c1 - area.c0} + 1) > 4'000'000)
        return ev::throwRangeError("the range is too large to format cell by cell; format its columns or rows");
    for (uint32_t r = area.r0; r <= area.r1; ++r)
        for (uint32_t c = area.c0; c <= area.c1; ++c) sheet.at(r, c).style = style;
    return ev::undefined();
}

Value setRowInfo(Value self, std::span<const Value> a) {  // (sheet, row, { height, hidden, style, outline, collapsed })
    HostBook& b = bookOf(self);
    Sheet& sheet = *b.book.sheets[sheetAt(b, a)];
    const uint32_t r = rowAt(a, 1);
    const Value o = argAt(a, 2);
    if (!ev::isObject(o)) return ev::throwTypeError("a row's settings are an object");
    if (r >= sheet.rows.size()) sheet.rows.resize(size_t{r} + 1);
    Row& row = sheet.rows[r];
    if (const Value v = ev::getProperty(o, "height"); ev::isNumber(v)) row.height = std::clamp(ev::toDouble(v), 0.0, 409.5);
    else if (ev::isNull(v)) row.height = -1;
    if (const Value v = ev::getProperty(o, "hidden"); !ev::isUndefined(v)) row.hidden = ev::toBool(v);
    if (const Value v = ev::getProperty(o, "collapsed"); !ev::isUndefined(v)) row.collapsed = ev::toBool(v);
    if (const Value v = ev::getProperty(o, "outline"); ev::isNumber(v))
        row.outline = static_cast<uint8_t>(std::clamp(ev::toDouble(v), 0.0, 7.0));
    if (const Value v = ev::getProperty(o, "style"); ev::isNumber(v)) {
        row.style = static_cast<uint32_t>(std::max(0.0, ev::toDouble(v)));
        row.styled = row.style != 0;
    }
    return ev::undefined();
}

Value rowInfo(Value self, std::span<const Value> a) {
    const HostBook& b = bookOf(self);
    const Sheet& sheet = *b.book.sheets[sheetAt(b, a)];
    const uint32_t r = rowAt(a, 1);
    const Row none{};
    const Row& row = r < sheet.rows.size() ? sheet.rows[r] : none;
    ObjectBuilder o;
    o.set("height", row.height < 0 ? ev::null() : ev::fromDouble(row.height));
    o.set("hidden", row.hidden);
    o.set("collapsed", row.collapsed);
    o.set("outline", uint32_t{row.outline});
    o.set("style", row.style);
    return o.get();
}

Value stringList(const std::vector<std::string>& v) {
    return hostArrayOf(v.size(), [&](size_t i) { return ev::fromUtf8(v[i]); });
}

// (now, in milliseconds as the clock on the wall has it, { all, iterate, iterations, change })
Value calc(Value self, std::span<const Value> a) {
    HostBook& b = bookOf(self);
    CalcOptions options;
    options.now = serialOfMs(numAt(a, 0), b.book.date1904);
    if (const Value o = argAt(a, 1); ev::isObject(o)) {
        options.all = ev::toBool(ev::getProperty(o, "all"));
        options.iterate = ev::toBool(ev::getProperty(o, "iterate"));
        if (const Value v = ev::getProperty(o, "iterations"); ev::isNumber(v))
            options.iterations = static_cast<uint32_t>(std::clamp(ev::toDouble(v), 1.0, 32767.0));
        if (const Value v = ev::getProperty(o, "change"); ev::isNumber(v)) options.change = ev::toDouble(v);
    }
    const CalcReport r = b.engine.run(b.book, options);
    ObjectBuilder o;
    o.set("worked", static_cast<double>(b.engine.worked()));
    o.set("formulas", r.formulas);
    o.set("errors", r.errors);
    o.set("unsupported", stringList(r.unsupported));
    o.set("kept", stringList(r.kept));
    o.set("circular", stringList(r.circular));
    return o.get();
}

}  // namespace

Value scalarValue(const Scalar& s) {
    switch (s.kind) {
        case CellKind::Empty: return ev::null();
        case CellKind::Number: return ev::fromDouble(s.num);
        case CellKind::String: return ev::fromUtf8(s.str);
        case CellKind::Bool: return ev::fromBool(s.num != 0);
        case CellKind::Error: break;
    }
    ObjectBuilder e;
    e.set("error", cellErrorText(s.why()));
    return e.get();
}

namespace {

// A step's value: one, or the first rows of several.
Value operandValue(const HostBook& b, const Operand& v) {
    constexpr uint32_t kRows = 20, kCols = 20;
    if (v.kind == Operand::Kind::One) return scalarValue(v.one);
    if (v.kind == Operand::Kind::Many) {
        const Grid& g = *v.many;
        return hostArrayOf(std::min(g.rows, kRows), [&](size_t r) {
            return hostArrayOf(std::min(g.cols, kCols), [&](size_t c) { return scalarValue(g.at(static_cast<uint32_t>(r), static_cast<uint32_t>(c))); });
        });
    }
    if (v.kind != Operand::Kind::Refs || v.refs.empty()) return ev::null();
    const Area& a = v.refs[0];
    const Sheet& on = *b.book.sheets[a.sheet];
    if (a.single()) return cellValue(b, on.find(a.r0, a.c0));
    return hostArrayOf(std::min(a.r1 - a.r0 + 1, kRows), [&](size_t r) {
        return hostArrayOf(std::min(a.c1 - a.c0 + 1, kCols), [&](size_t c) {
            return cellValue(b, on.find(a.r0 + static_cast<uint32_t>(r), a.c0 + static_cast<uint32_t>(c)));
        });
    });
}

Value explained(const HostBook& b, const Explained& e) {
    ObjectBuilder o;
    if (!e.text.empty()) o.set("text", e.text);
    if (!e.at.empty()) o.set("at", e.at);
    if (!e.formula.empty()) o.set("formula", e.formula);
    o.set("value", operandValue(b, e.value));
    if (!e.note.empty()) o.set("note", e.note);
    if (!e.parts.empty()) o.set("steps", hostArrayOf(e.parts.size(), [&](size_t i) { return explained(b, e.parts[i]); }));
    return o.get();
}

Value explain(Value self, std::span<const Value> a) {  // (sheet, row, col), after calc
    HostBook& b = bookOf(self);
    const uint32_t s = sheetAt(b, a), r = rowAt(a, 1), c = colAt(a, 2);
    return explained(b, b.engine.explain(b.book, s, r, c));
}

Value check(Value self, std::span<const Value>) {  // after calc
    const HostBook& b = bookOf(self);
    const std::vector<Finding> found = checkBook(b.book);
    return hostArrayOf(found.size(), [&](size_t i) {
        const Finding& f = found[i];
        ObjectBuilder o;
        o.set("kind", f.kind);
        o.set("sheet", b.book.sheets[f.sheet]->name);
        o.set("range", areaName(f.area));
        o.set("message", f.message);
        return o.get();
    });
}

CsvOptions csvOptions(const HostBook& b, Value o) {
    CsvOptions c;
    c.dateStyle = b.dateStyle;
    c.dateTimeStyle = b.dateTimeStyle;
    if (!ev::isObject(o)) return c;
    if (const Value v = ev::getProperty(o, "delimiter"); ev::isString(v)) {
        const std::string d = ev::toUtf8(v);
        if (d.size() != 1 || d == "\"" || d == "\n" || d == "\r") ev::throwTypeError("a CSV's delimiter is one character");
        c.delimiter = d[0];
    }
    if (const Value v = ev::getProperty(o, "types"); !ev::isUndefined(v)) c.types = ev::toBool(v);
    c.excelSafe = ev::toBool(ev::getProperty(o, "safe"));
    return c;
}

void decorateBook(ObjectBuilder& p) {
    p.def("addSheet", 1, [](Value self, std::span<const Value> a) -> Value {
        HostBook& b = bookOf(self);
        auto sheet = std::make_unique<Sheet>();
        sheet->name = ev::toUtf8(argAt(a, 0));
        b.book.sheets.push_back(std::move(sheet));
        return ev::fromDouble(static_cast<double>(b.book.sheets.size() - 1));
    });
    p.def("removeSheet", 1, removeSheet);
    p.def("renameSheet", 2, [](Value self, std::span<const Value> a) -> Value {
        HostBook& b = bookOf(self);
        Sheet& s = *b.book.sheets[sheetAt(b, a)];
        const std::string from = s.name, to = ev::toUtf8(argAt(a, 1));
        s.name = to;
        renameReferences(b.book, from, to);
        return ev::undefined();
    });
    p.def("setNames", 1, setNames);
    p.def("getNames", 0, getNames);
    p.def("setTables", 1, setTables);
    p.def("setDateStyles", 4, setDateStyles);
    p.def("set", 5, [](Value self, std::span<const Value> a) -> Value {  // (sheet, row, col, value, formulas)
        HostBook& b = bookOf(self);
        const uint32_t s = sheetAt(b, a);
        return ev::fromBool(setValue(b, s, rowAt(a, 1), colAt(a, 2), argAt(a, 3), boolAt(a, 4)));
    });
    p.def("get", 3, [](Value self, std::span<const Value> a) -> Value {
        const HostBook& b = bookOf(self);
        return cellValue(b, b.book.sheets[sheetAt(b, a)]->find(rowAt(a, 1), colAt(a, 2)));
    });
    p.def("setRows", 5, setRows);
    p.def("getRows", 5, getRows);
    p.def("formula", 3, [](Value self, std::span<const Value> a) -> Value {
        const HostBook& b = bookOf(self);
        const Sheet& s = *b.book.sheets[sheetAt(b, a)];
        const uint32_t r = rowAt(a, 1), c = colAt(a, 2);
        const Cell* cell = s.find(r, c);
        if (!cell || !cell->formula) return ev::null();
        const Formula& f = s.formulas[cell->formula - 1];
        return f.row == r && f.col == c ? ev::fromUtf8("=" + f.text) : ev::null();
    });
    p.def("raw", 3, [](Value self, std::span<const Value> a) -> Value {  // the number under a date
        const HostBook& b = bookOf(self);
        const Cell* c = b.book.sheets[sheetAt(b, a)]->find(rowAt(a, 1), colAt(a, 2));
        return c && c->kind == CellKind::Number ? ev::fromDouble(c->num) : ev::null();
    });
    p.def("text", 4, [](Value self, std::span<const Value> a) -> Value {  // (sheet, row, col, number format)
        const HostBook& b = bookOf(self);
        const Cell* c = b.book.sheets[sheetAt(b, a)]->find(rowAt(a, 1), colAt(a, 2));
        const std::string code = ev::isString(argAt(a, 3)) ? ev::toUtf8(a[3]) : std::string();
        if (!c || c->kind == CellKind::Empty) return ev::fromUtf8("");
        if (c->kind == CellKind::String) return ev::fromUtf8(code.empty() ? b.book.text(c->str) : formatText(b.book.text(c->str), code));
        if (c->kind == CellKind::Bool) return ev::fromUtf8(c->num != 0 ? "TRUE" : "FALSE");
        if (c->kind == CellKind::Error) return ev::fromUtf8(cellErrorText(static_cast<CellError>(static_cast<int>(c->num))));
        return ev::fromUtf8(formatNumber(c->num, code, b.book.date1904));
    });
    p.def("style", 3, [](Value self, std::span<const Value> a) -> Value {
        const HostBook& b = bookOf(self);
        const Sheet& s = *b.book.sheets[sheetAt(b, a)];
        const uint32_t r = rowAt(a, 1), col = colAt(a, 2);
        if (const Cell* c = s.find(r, col)) return ev::fromDouble(c->style);
        if (r < s.rows.size() && s.rows[r].styled) return ev::fromDouble(s.rows[r].style);
        return ev::fromDouble(col < s.colStyles.size() ? s.colStyles[col] : 0);
    });
    p.def("setColumnStyle", 3, [](Value self, std::span<const Value> a) -> Value {  // (sheet, col, format)
        HostBook& b = bookOf(self);
        Sheet& s = *b.book.sheets[sheetAt(b, a)];
        const uint32_t col = colAt(a, 1);
        if (col >= s.colStyles.size()) s.colStyles.resize(size_t{col} + 1);
        s.colStyles[col] = static_cast<uint32_t>(std::max(0.0, numAt(a, 2)));
        return ev::undefined();
    });
    p.def("setStyle", 6, setStyle);
    p.def("clear", 5, [](Value self, std::span<const Value> a) -> Value {
        HostBook& b = bookOf(self);
        const uint32_t s = sheetAt(b, a);
        const Area area = areaAt(a, 1, s);
        Sheet& sheet = *b.book.sheets[s];
        for (uint32_t r = area.r0; r <= area.r1 && r < sheet.rows.size(); ++r) {
            auto& cells = sheet.rows[r].cells;
            for (size_t i = 0; i < cells.size(); ++i)
                if (area.holds(r, cells[i].col)) b.book.dropFormula(sheet, cells[i]);
            std::erase_if(cells, [&](const Cell& c) { return area.holds(r, c.col); });
        }
        return ev::undefined();
    });
    p.def("used", 1, [](Value self, std::span<const Value> a) -> Value {
        const HostBook& b = bookOf(self);
        Area u;
        if (!b.book.sheets[sheetAt(b, a)]->used(u)) return ev::null();
        ArrayBuilder out;
        for (const uint32_t v : {u.r0, u.c0, u.r1, u.c1}) out.push(v);
        return out.get();
    });
    p.def("setRow", 3, setRowInfo);
    p.def("row", 2, rowInfo);
    p.def("calc", 2, calc);
    p.def("explain", 3, explain);
    p.def("check", 0, check);
    p.def("toTable", 6, toTable);
    p.def("fromTable", 6, fromTable);
    p.def("csvIn", 3, [](Value self, std::span<const Value> a) -> Value {
        HostBook& b = bookOf(self);
        const uint32_t s = sheetAt(b, a);
        std::vector<uint8_t> bytes;
        if (!officeBytes(argAt(a, 1), bytes)) return ev::throwTypeError("CSV is a string or bytes");
        const std::string text = xmlText(std::move(bytes));  // a byte order mark says which UTF
        std::string err;
        if (!readCsv(b.book, s, text, csvOptions(b, argAt(a, 2)), err)) return ev::throwError("CSV: " + err);
        return ev::undefined();
    });
    p.def("csvOut", 6, [](Value self, std::span<const Value> a) -> Value {  // (sheet, r0, c0, r1, c1, options)
        const HostBook& b = bookOf(self);
        const uint32_t s = sheetAt(b, a);
        return ev::fromUtf8(writeCsv(b.book, s, areaAt(a, 1, s), csvOptions(b, argAt(a, 5))));
    });
    p.def("readSharedStrings", 1, [](Value self, std::span<const Value> a) -> Value {
        HostBook& b = bookOf(self);
        std::vector<uint8_t> bytes;
        officeBytes(argAt(a, 0), bytes);
        std::string err;
        b.ids.clear();
        if (!readSharedStrings(b.book, xmlText(std::move(bytes)), b.ids, err)) return ev::throwError("sharedStrings.xml is damaged: " + err);
        return ev::undefined();
    });
    p.def("readSheet", 2, [](Value self, std::span<const Value> a) -> Value {  // answers the part without its cells
        HostBook& b = bookOf(self);
        const uint32_t s = sheetAt(b, a);
        std::vector<uint8_t> bytes;
        officeBytes(argAt(a, 1), bytes);
        std::string rest, err;
        if (!readSheet(b.book, s, xmlText(std::move(bytes)), b.ids, rest, err))
            return ev::throwError("sheet '" + b.book.sheets[s]->name + "' is damaged: " + err);
        return ev::fromUtf8(rest);
    });
    p.def("setLinks", 1, [](Value self, std::span<const Value> a) -> Value {  // how many other workbooks it names
        bookOf(self).book.links = static_cast<uint32_t>(std::clamp(numAt(a, 0), 0.0, 65535.0));
        return ev::undefined();
    });
    p.def("beginWrite", 1, [](Value self, std::span<const Value> a) -> Value {  // (the metadata of a formula that spills)
        HostBook& b = bookOf(self);
        b.writer = std::make_unique<SheetWriter>(b.book);
        if (ev::isNumber(argAt(a, 0))) b.writer->dynamic = static_cast<uint32_t>(std::max(0.0, numAt(a, 0)));
        return ev::undefined();
    });
    p.def("spilled", 0, [](Value self, std::span<const Value>) -> Value {  // whether one was written, before the strings are
        const HostBook& b = bookOf(self);
        return ev::fromBool(b.writer && b.writer->spilled);
    });
    p.def("sheetPart", 3, [](Value self, std::span<const Value> a) -> Value {  // (sheet, before, after)
        HostBook& b = bookOf(self);
        const uint32_t s = sheetAt(b, a);
        if (!b.writer) return ev::throwError("beginWrite comes first");
        std::string out = ev::toUtf8(argAt(a, 1));
        b.writer->sheetData(s, out);
        out += ev::toUtf8(argAt(a, 2));
        return officeUint8(out);
    });
    p.def("sharedStringsPart", 0, [](Value self, std::span<const Value>) -> Value {
        HostBook& b = bookOf(self);
        const Value out = b.writer && b.writer->textCount() ? officeUint8(b.writer->sharedStrings()) : ev::null();
        b.writer.reset();
        return out;
    });
    p.def("formulaFits", 1, [](Value self, std::span<const Value> a) -> Value {
        return ev::fromBool(formulaFits(bookOf(self).book, ev::toUtf8(argAt(a, 0))));
    });
    decorateSheetEdits(p);
}

}  // namespace

void installSheetBook(ObjectBuilder& office) {
    g_bookClass.install(
        "SheetBook", 0, [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("SheetBook: use bro.sheet"); },
        decorateBook, false);
    office.def("createBook", 0, [](Value, std::span<const Value>) -> Value {
        return g_bookClass.createInstance(std::make_unique<HostBook>());
    });
    office.def("formulaToFile", 1, [](Value, std::span<const Value> a) -> Value {
        return ev::fromUtf8(formulaToFile(ev::toUtf8(argAt(a, 0)), nullptr));
    });
    office.def("formulaFromFile", 1, [](Value, std::span<const Value> a) -> Value {
        return ev::fromUtf8(formulaFromFile(ev::toUtf8(argAt(a, 0))));
    });
    office.def("dateKind", 1, [](Value, std::span<const Value> a) -> Value {
        return ev::fromDouble(formatDateKind(ev::toUtf8(argAt(a, 0))));
    });
    office.def("format", 3, [](Value, std::span<const Value> a) -> Value {  // (number or Date, format, 1904)
        double v = 0;
        const bool y4 = boolAt(a, 2);
        if (ev::isObject(argAt(a, 0))) {
            if (!officeDateMs(a[0], v)) return ev::throwTypeError("format: a number or a Date is needed");
            v = serialOfMs(v, y4);
        } else {
            v = numAt(a, 0);
        }
        return ev::fromUtf8(formatNumber(v, ev::toUtf8(argAt(a, 1)), y4));
    });
    installSheetEdits(office);
}

}  // namespace bro::bronze_host
