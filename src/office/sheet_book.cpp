#include "office/sheet_book.h"

#include "office/formula.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace bro::office {

namespace {

constexpr const char* kErrorTexts[] = {"#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?",
                                       "#NUM!",  "#N/A",    "#SPILL!", "#CALC!"};
constexpr uint64_t kMaxArrayCells = 4'000'000;

bool isDigit(char c) { return c >= '0' && c <= '9'; }

size_t lowerIndex(const std::vector<Cell>& cells, uint32_t c) {
    if (cells.empty() || cells.back().col < c) return cells.size();
    // Rows are mostly full, so the cell is mostly where counting puts it.
    const uint32_t first = cells.front().col;
    if (c >= first && c - first < cells.size() && cells[c - first].col == c) return c - first;
    return static_cast<size_t>(
        std::lower_bound(cells.begin(), cells.end(), c, [](const Cell& a, uint32_t col) { return a.col < col; }) -
        cells.begin());
}

}  // namespace

const char* cellErrorText(CellError e) { return kErrorTexts[static_cast<size_t>(e)]; }

bool parseCellError(std::string_view text, CellError& out) {
    for (size_t i = 0; i < std::size(kErrorTexts); ++i)
        if (text == kErrorTexts[i]) {
            out = static_cast<CellError>(i);
            return true;
        }
    return false;
}

const Cell* Sheet::find(uint32_t r, uint32_t c) const {
    if (r >= rows.size()) return nullptr;
    const auto& cells = rows[r].cells;
    const size_t i = lowerIndex(cells, c);
    return i < cells.size() && cells[i].col == c ? &cells[i] : nullptr;
}

Cell& Sheet::at(uint32_t r, uint32_t c) {
    if (r >= rows.size()) rows.resize(size_t{r} + 1);
    auto& cells = rows[r].cells;
    const size_t i = lowerIndex(cells, c);
    if (i < cells.size() && cells[i].col == c) return cells[i];
    Cell fresh;
    fresh.col = static_cast<uint16_t>(c);
    fresh.style = rows[r].styled ? rows[r].style : c < colStyles.size() ? colStyles[c] : 0;
    return *cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(i), fresh);
}

void Sheet::erase(uint32_t r, uint32_t c) {
    if (r >= rows.size()) return;
    auto& cells = rows[r].cells;
    const size_t i = lowerIndex(cells, c);
    if (i < cells.size() && cells[i].col == c) cells.erase(cells.begin() + static_cast<std::ptrdiff_t>(i));
}

bool Sheet::used(Area& out) const {
    bool any = false;
    for (uint32_t r = 0; r < rows.size(); ++r) {
        const auto& cells = rows[r].cells;
        const auto holds = [](const Cell& c) { return c.kind != CellKind::Empty || c.formula != 0; };
        const auto first = std::find_if(cells.begin(), cells.end(), holds);
        if (first == cells.end()) continue;
        const auto last = std::find_if(cells.rbegin(), cells.rend(), holds);
        if (!any) out = {0, r, first->col, r, last->col};
        any = true;
        out.r1 = r;
        out.c0 = std::min<uint32_t>(out.c0, first->col);
        out.c1 = std::max<uint32_t>(out.c1, last->col);
    }
    return any;
}

uint32_t Book::intern(std::string_view text) {
    if (const auto it = textIds_.find(text); it != textIds_.end()) return it->second;
    const auto id = static_cast<uint32_t>(texts_.size());
    texts_.emplace_back(text);
    textIds_.emplace(texts_.back(), id);
    return id;
}

uint32_t Book::internRich(std::string_view text, std::string_view inner) {
    if (const auto it = richIds_.find(inner); it != richIds_.end()) return it->second;
    const auto id = static_cast<uint32_t>(texts_.size());
    texts_.emplace_back(text);
    const auto at = rich_.emplace(id, std::string(inner)).first;
    richIds_.emplace(at->second, id);
    return id;
}

int32_t Book::sheetIndex(std::string_view name) const {
    const std::string want = foldCase(name);
    for (size_t i = 0; i < sheets.size(); ++i)
        if (foldCase(sheets[i]->name) == want) return static_cast<int32_t>(i);
    return -1;
}

const TableRef* Book::table(std::string_view name) const {
    const std::string want = foldCase(name);
    for (const TableRef& t : tables)
        if (foldCase(t.name) == want) return &t;
    return nullptr;
}

void Book::dropFormula(Sheet& sheet, Cell& cell) {
    const uint32_t id = cell.formula;
    if (!id) return;
    Formula& f = sheet.formulas[id - 1];
    cell.formula = 0;
    f.live = false;
    if (!f.array && !f.spills) return;
    for (uint32_t r = f.area.r0; r <= f.area.r1 && r < sheet.rows.size(); ++r) {
        auto& cells = sheet.rows[r].cells;
        for (size_t i = lowerIndex(cells, f.area.c0); i < cells.size() && cells[i].col <= f.area.c1; ++i) {
            if (cells[i].formula != id) continue;
            cells[i].formula = 0;
            cells[i].kind = CellKind::Empty;
        }
    }
}

Cell& Book::fresh(uint32_t s, uint32_t r, uint32_t c) {
    Sheet& sheet = *sheets[s];
    Cell& cell = sheet.at(r, c);
    dropFormula(sheet, cell);
    return cell;
}

void Book::setNumber(uint32_t s, uint32_t r, uint32_t c, double v) {
    Cell& cell = fresh(s, r, c);
    cell.kind = CellKind::Number;
    cell.num = v;
}
void Book::setText(uint32_t s, uint32_t r, uint32_t c, std::string_view v) {
    const uint32_t id = intern(v);
    Cell& cell = fresh(s, r, c);
    cell.kind = CellKind::String;
    cell.str = id;
}
void Book::setBool(uint32_t s, uint32_t r, uint32_t c, bool v) {
    Cell& cell = fresh(s, r, c);
    cell.kind = CellKind::Bool;
    cell.num = v ? 1 : 0;
}
void Book::setError(uint32_t s, uint32_t r, uint32_t c, CellError v) {
    Cell& cell = fresh(s, r, c);
    cell.kind = CellKind::Error;
    cell.num = static_cast<double>(v);
    cell.str = 0;
}
void Book::setEmpty(uint32_t s, uint32_t r, uint32_t c) {
    if (sheets[s]->find(r, c)) fresh(s, r, c).kind = CellKind::Empty;
}

// Whether it calls a LAMBDA one of the book's names stands for, which may
// answer several cells.
static bool callsName(const Book& book, const Expr& e) {
    if (e.kind == Expr::Kind::Call && !e.text.empty() && !functionInfo(e.text)) {
        const std::string want = foldCase(e.text);
        for (const DefinedName& n : book.names)
            if (foldCase(n.name) == want) return true;
    }
    return std::any_of(e.args.begin(), e.args.end(), [&](const std::shared_ptr<const Expr>& a) { return callsName(book, *a); });
}

std::string Book::setFormula(uint32_t s, uint32_t r, uint32_t c, std::string_view text, const Area* area) {
    std::string err;
    auto expr = parseFormula(text, err);
    if (!expr) return err;
    if (area && (uint64_t{area->r1 - area->r0} + 1) * (uint64_t{area->c1 - area->c0} + 1) > kMaxArrayCells)
        return "the formula fills too many cells";
    Sheet& sheet = *sheets[s];
    // A plain formula replaced over and over keeps its slot.
    uint32_t id = 0;
    if (const Cell* was = sheet.find(r, c); was && was->formula) {
        const Formula& f = sheet.formulas[was->formula - 1];
        if (!f.array && !f.spills) id = was->formula;
    }
    fresh(s, r, c).kind = CellKind::Empty;
    if (!id) {
        sheet.formulas.emplace_back();
        id = static_cast<uint32_t>(sheet.formulas.size());
    }
    Formula f;
    f.text = std::string(text);
    f.row = r;
    f.col = c;
    f.area = area ? *area : Area{s, r, c, r, c};
    f.array = area != nullptr;
    f.spills = !area && (formulaNeedsArray(*expr) || (!names.empty() && callsName(*this, *expr)));
    f.expr = std::move(expr);
    if (area) {
        for (uint32_t y = area->r0; y <= area->r1; ++y)
            for (uint32_t x = area->c0; x <= area->c1; ++x) {
                Cell& cell = fresh(s, y, x);
                cell.kind = CellKind::Empty;
                cell.formula = id;
            }
    } else {
        sheet.at(r, c).formula = id;
    }
    sheet.formulas[id - 1] = std::move(f);
    return {};
}

// ---- names ---------------------------------------------------------------------

std::string foldCase(std::string_view s) {
    std::string out(s);
    for (size_t i = 0; i < out.size(); ++i) {
        const auto b = static_cast<uint8_t>(out[i]);
        if (b >= 'A' && b <= 'Z') {
            out[i] = static_cast<char>(b + 32);
        } else if ((b & 0xE0) == 0xC0 && i + 1 < out.size()) {
            uint32_t cp = (uint32_t{b & 0x1Fu} << 6) | (static_cast<uint8_t>(out[i + 1]) & 0x3Fu);
            if ((cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) || (cp >= 0x391 && cp <= 0x3A9) || (cp >= 0x410 && cp <= 0x42F))
                cp += 32;
            else if (cp >= 0x400 && cp <= 0x40F)
                cp += 80;
            out[i] = static_cast<char>(0xC0u | (cp >> 6));
            out[i + 1] = static_cast<char>(0x80u | (cp & 0x3Fu));
            ++i;
        }
    }
    return out;
}

std::string columnName(uint32_t col) {
    std::string out;
    for (uint32_t n = col + 1; n > 0; n = (n - 1) / 26) out.insert(out.begin(), static_cast<char>('A' + (n - 1) % 26));
    return out;
}

namespace {

// Letters and digits of one corner; what is absent is left at UINT32_MAX.
bool readCorner(std::string_view s, uint32_t& row, uint32_t& col) {
    row = col = UINT32_MAX;
    size_t p = 0;
    if (p < s.size() && s[p] == '$') ++p;
    uint32_t c = 0;
    const size_t letters = p;
    while (p < s.size() && ((s[p] >= 'A' && s[p] <= 'Z') || (s[p] >= 'a' && s[p] <= 'z')) && p - letters < 4)
        c = c * 26 + static_cast<uint32_t>((s[p++] & 0x5F) - 'A' + 1);
    if (p > letters) {
        if (c > kMaxCols) return false;
        col = c - 1;
        if (p < s.size() && s[p] == '$') ++p;
    }
    if (p == s.size()) return col != UINT32_MAX && s.back() != '$';
    uint32_t r = 0;
    const size_t digits = p;
    while (p < s.size() && isDigit(s[p]) && p - digits < 8) r = r * 10 + static_cast<uint32_t>(s[p++] - '0');
    if (p != s.size() || r == 0 || r > kMaxRows) return false;
    row = r - 1;
    return true;
}

}  // namespace

bool parseCell(std::string_view ref, uint32_t& row, uint32_t& col) {
    uint32_t r, c;
    if (!readCorner(ref, r, c) || r == UINT32_MAX || c == UINT32_MAX) return false;
    row = r;
    col = c;
    return true;
}

bool parseArea(std::string_view ref, Area& out) {
    const size_t colon = ref.find(':');
    uint32_t r0, c0, r1, c1;
    if (!readCorner(ref.substr(0, colon), r0, c0)) return false;
    if (colon == std::string_view::npos) {
        if (r0 == UINT32_MAX || c0 == UINT32_MAX) return false;
        r1 = r0;
        c1 = c0;
    } else if (!readCorner(ref.substr(colon + 1), r1, c1) || (r0 == UINT32_MAX) != (r1 == UINT32_MAX) ||
               (c0 == UINT32_MAX) != (c1 == UINT32_MAX)) {
        return false;
    }
    if (r0 == UINT32_MAX) {
        r0 = 0;
        r1 = kMaxRows - 1;
    }
    if (c0 == UINT32_MAX) {
        c0 = 0;
        c1 = kMaxCols - 1;
    }
    out.r0 = std::min(r0, r1);
    out.r1 = std::max(r0, r1);
    out.c0 = std::min(c0, c1);
    out.c1 = std::max(c0, c1);
    return true;
}

std::string cellName(uint32_t row, uint32_t col) { return columnName(col) + std::to_string(row + 1); }

std::string areaName(const Area& a) {
    return a.single() ? cellName(a.r0, a.c0) : cellName(a.r0, a.c0) + ":" + cellName(a.r1, a.c1);
}

void appendNumber(std::string& out, double v) {
    char buf[40];
    if (v == 0) v = 0;  // no minus sign
    const auto r = std::to_chars(buf, buf + sizeof buf, v);
    out.append(buf, r.ptr);
}

bool parseIsoDate(std::string_view s, bool date1904, double& serial) {
    size_t p = 0;
    const auto digits = [&](size_t n, int& v) {
        if (p + n > s.size()) return false;
        v = 0;
        for (size_t i = 0; i < n; ++i) {
            if (!isDigit(s[p + i])) return false;
            v = v * 10 + (s[p + i] - '0');
        }
        p += n;
        return true;
    };
    const auto skip = [&](char c) { return p < s.size() && s[p] == c && ++p; };
    double days = 0;
    const bool dated = s.size() >= 10 && s[4] == '-';
    if (dated) {
        static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int y, m, d;
        if (!digits(4, y) || !skip('-') || !digits(2, m) || !skip('-') || !digits(2, d)) return false;
        const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        if (m < 1 || m > 12 || d < 1 || d > kDays[m - 1] + (m == 2 && leap ? 1 : 0)) return false;
        days = dateToSerial(y, m, d, date1904);
        if (days < 0) return false;
        if (p == s.size()) {
            serial = days;
            return true;
        }
        if (!skip('T') && !skip(' ')) return false;
    }
    int h, mi, sec = 0;
    if (!digits(2, h) || !skip(':') || !digits(2, mi)) return false;
    double part = 0;
    if (skip(':')) {
        if (!digits(2, sec)) return false;
        if (skip('.')) {
            double unit = 0.1;
            const size_t from = p;
            for (; p < s.size() && isDigit(s[p]); ++p, unit /= 10) part += unit * (s[p] - '0');
            if (p == from) return false;
        }
    }
    if (h > 23 || mi > 59 || sec > 59) return false;
    double seconds = h * 3600.0 + mi * 60.0 + sec + part;
    if (dated && p < s.size() && !skip('Z')) {
        const double sign = s[p] == '-' ? 1 : s[p] == '+' ? -1 : 0;
        int oh, om = 0;
        if (sign == 0 || (++p, !digits(2, oh))) return false;
        skip(':');
        if (p < s.size() && !digits(2, om)) return false;
        seconds += sign * (oh * 3600.0 + om * 60.0);
    }
    if (p != s.size()) return false;
    serial = days + seconds / 86400.0;
    return serial >= 0;
}

}  // namespace bro::office
