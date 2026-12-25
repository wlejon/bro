#include "office/sheet_edit.h"

#include "office/formula.h"

#include <algorithm>
#include <cstring>

namespace bro::office {

// ---- where things go -------------------------------------------------------------

bool shiftSpan(const Shift& s, uint32_t& a, uint32_t& b) {
    const uint32_t limit = s.limit(), n = s.count;
    if (a == 0 && b == limit - 1) return true;  // whole columns stay whole
    if (b < s.at) return true;
    if (s.insert) {
        if (a >= s.at) {
            if (a >= limit - n) return false;
            a += n;
        }
        b = b >= limit - n ? limit - 1 : b + n;
        return true;
    }
    const uint32_t end = s.at + n;
    if (a >= s.at && b < end) return false;
    if (a >= end) a -= n;
    else if (a >= s.at) a = s.at;
    b = b >= end ? b - n : s.at - 1;
    return true;
}

namespace {

enum class Fate : uint8_t { Stays, Moves, Cut, Gone };

Fate fateOf(const Shift& s, const Area& a) {
    const uint32_t lo = s.rows ? a.c0 : a.r0, hi = s.rows ? a.c1 : a.r1;
    const uint32_t x = s.rows ? a.r0 : a.c0, y = s.rows ? a.r1 : a.c1;
    if (hi < s.from || lo > s.to || y < s.at) return Fate::Stays;
    if (lo < s.from || hi > s.to) return Fate::Cut;
    if (s.insert) return x >= s.at ? Fate::Moves : Fate::Cut;
    const uint32_t end = s.at + s.count;
    if (x >= end) return Fate::Moves;
    return x >= s.at && y < end ? Fate::Gone : Fate::Cut;
}

// The cells a formula fills: its own alone, unless it fills several.
Area filled(const Formula& f, uint32_t sheet) {
    if (f.array || f.spills) return f.area;
    return {sheet, f.row, f.col, f.row, f.col};
}

size_t firstFrom(const std::vector<Cell>& cells, uint32_t col) {
    return static_cast<size_t>(
        std::lower_bound(cells.begin(), cells.end(), col, [](const Cell& c, uint32_t at) { return c.col < at; }) - cells.begin());
}

bool holds(const Cell& c) { return c.kind != CellKind::Empty || c.formula != 0; }

Cell blank(uint32_t col, uint32_t style) {
    Cell c;
    c.col = static_cast<uint16_t>(col);
    c.style = style;
    return c;
}

// A result that would come apart goes back to its own cell, to be worked out anew.
void collapse(Sheet& on, Formula& f, uint32_t id) {
    for (uint32_t r = f.area.r0; r <= f.area.r1 && r < on.rows.size(); ++r)
        for (Cell& c : on.rows[r].cells) {
            if (c.formula != id) continue;
            c.kind = CellKind::Empty;
            if (r != f.row || c.col != f.col) c.formula = 0;
        }
    f.area.r0 = f.area.r1 = f.row;
    f.area.c0 = f.area.c1 = f.col;
}

void moveFormulas(Sheet& on, const Shift& s) {
    for (size_t i = 0; i < on.formulas.size(); ++i) {
        Formula& f = on.formulas[i];
        if (!f.live) continue;
        if (f.spills && !f.area.single() && fateOf(s, f.area) == Fate::Cut) collapse(on, f, static_cast<uint32_t>(i + 1));
        const Fate fate = fateOf(s, filled(f, s.sheet));
        if (fate == Fate::Gone) f.live = false;
        if (fate != Fate::Moves) continue;
        const auto step = [&](uint32_t& v) { v = s.insert ? v + s.count : v - s.count; };
        if (s.rows) step(f.row), step(f.area.r0), step(f.area.r1);
        else step(f.col), step(f.area.c0), step(f.area.c1);
    }
}

// ---- rows --------------------------------------------------------------------------

void moveWholeRows(Sheet& on, const Shift& s) {
    const auto size = static_cast<uint32_t>(on.rows.size());
    if (s.at >= size) return;
    const auto at = on.rows.begin() + static_cast<std::ptrdiff_t>(s.at);
    if (!s.insert) {
        on.rows.erase(at, on.rows.begin() + static_cast<std::ptrdiff_t>(std::min(size, s.at + s.count)));
        return;
    }
    Row fresh;
    if (s.at > 0) {
        const Row& above = on.rows[s.at - 1];
        fresh.height = above.height;
        fresh.style = above.style;
        fresh.styled = above.styled;
        for (const Cell& c : above.cells) fresh.cells.push_back(blank(c.col, c.style));
    }
    if (size > kMaxRows - s.count) on.rows.resize(kMaxRows - s.count);  // nothing is in those
    if (s.at >= on.rows.size()) return;
    on.rows.insert(on.rows.begin() + static_cast<std::ptrdiff_t>(s.at), s.count, fresh);
}

std::vector<Cell> take(Row& row, const Shift& s) {
    const size_t a = firstFrom(row.cells, s.from), b = firstFrom(row.cells, s.to + 1);
    const auto from = row.cells.begin() + static_cast<std::ptrdiff_t>(a), to = row.cells.begin() + static_cast<std::ptrdiff_t>(b);
    std::vector<Cell> out(from, to);
    row.cells.erase(from, to);
    return out;
}

void put(Sheet& on, uint32_t r, const std::vector<Cell>& cells) {
    if (cells.empty() || r >= kMaxRows) return;
    if (r >= on.rows.size()) on.rows.resize(size_t{r} + 1);
    auto& to = on.rows[r].cells;
    to.insert(to.begin() + static_cast<std::ptrdiff_t>(firstFrom(to, cells.front().col)), cells.begin(), cells.end());
}

void moveDown(Sheet& on, const Shift& s) {
    for (auto r = static_cast<uint32_t>(on.rows.size()); r-- > s.at;) put(on, r + s.count, take(on.rows[r], s));
    if (s.at == 0 || s.at > on.rows.size()) return;
    std::vector<Cell> like;
    for (const Cell& c : on.rows[s.at - 1].cells)
        if (c.col >= s.from && c.col <= s.to && c.style) like.push_back(blank(c.col, c.style));
    for (uint32_t i = 0; i < s.count; ++i) put(on, s.at + i, like);
}

void moveUp(Sheet& on, const Shift& s) {
    const auto size = static_cast<uint32_t>(on.rows.size());
    for (uint32_t r = s.at; r < size; ++r) {
        const std::vector<Cell> cells = take(on.rows[r], s);
        if (r >= s.at + s.count) put(on, r - s.count, cells);
    }
}

// ---- columns -------------------------------------------------------------------------

void moveColumns(Sheet& on, const Shift& s) {
    for (uint32_t r = s.from; r <= s.to && r < on.rows.size(); ++r) {
        auto& cells = on.rows[r].cells;
        const size_t i = firstFrom(cells, s.at);
        if (!s.insert) {
            const size_t end = firstFrom(cells, s.at + s.count);
            cells.erase(cells.begin() + static_cast<std::ptrdiff_t>(i), cells.begin() + static_cast<std::ptrdiff_t>(end));
            for (size_t k = i; k < cells.size(); ++k) cells[k].col = static_cast<uint16_t>(cells[k].col - s.count);
            continue;
        }
        while (cells.size() > i && cells.back().col >= kMaxCols - s.count) cells.pop_back();
        for (size_t k = i; k < cells.size(); ++k) cells[k].col = static_cast<uint16_t>(cells[k].col + s.count);
        if (i == 0 || cells[i - 1].col + 1u != s.at || !cells[i - 1].style) continue;
        const uint32_t style = cells[i - 1].style;
        std::vector<Cell> like;
        for (uint32_t k = 0; k < s.count; ++k) like.push_back(blank(s.at + k, style));
        cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(i), like.begin(), like.end());
    }
    if (!s.whole() || s.at >= on.colStyles.size()) return;
    const auto at = on.colStyles.begin() + static_cast<std::ptrdiff_t>(s.at);
    if (s.insert) {
        const uint32_t like = s.at > 0 ? on.colStyles[s.at - 1] : 0;
        on.colStyles.insert(at, s.count, like);
        if (on.colStyles.size() > kMaxCols) on.colStyles.resize(kMaxCols);
    } else {
        const size_t end = std::min<size_t>(on.colStyles.size(), size_t{s.at} + s.count);
        on.colStyles.erase(at, on.colStyles.begin() + static_cast<std::ptrdiff_t>(end));
    }
}

// Gives a formula another text, to be parsed when it is needed.
void retext(Formula& f, std::string text) {
    f.text = std::move(text);
    f.expr.reset();
    f.broken = false;
}

}  // namespace

// ---- references ----------------------------------------------------------------------

std::string shiftReferences(std::string_view text, const Shift& s, std::string_view name, bool own) {
    const std::string want = foldCase(name);
    std::string out;
    size_t done = 0;
    for (const Token& t : formulaTokens(text)) {
        if (t.kind == Token::Kind::Bad || t.kind == Token::Kind::End) break;
        if (t.kind != Token::Kind::Ref || (t.onSheet ? foldCase(t.sheet) != want : !own)) continue;
        // Corners in order, each with the `$` it had.
        uint32_t r0 = t.r0, r1 = t.r1, c0 = t.c0, c1 = t.c1;
        bool ar0 = t.absR0, ar1 = t.absR1, ac0 = t.absC0, ac1 = t.absC1;
        if (r0 > r1) std::swap(r0, r1), std::swap(ar0, ar1);
        if (c0 > c1) std::swap(c0, c1), std::swap(ac0, ac1);
        if ((s.rows ? c0 : r0) < s.from || (s.rows ? c1 : r1) > s.to) continue;
        uint32_t &a = s.rows ? r0 : c0, &b = s.rows ? r1 : c1;
        const uint32_t hadA = a, hadB = b;
        const bool lives = shiftSpan(s, a, b);
        if (lives && a == hadA && b == hadB) continue;
        out.append(text.substr(done, t.bodyFrom - done));
        done = t.to;
        if (!lives) {
            out += "#REF!";
            continue;
        }
        const bool hasRow = t.refKind != Token::RefKind::Columns, hasCol = t.refKind != Token::RefKind::Rows;
        const auto corner = [&](uint32_t r, uint32_t c, bool ar, bool ac) {
            if (hasCol) out += (ac ? "$" : "") + columnName(c);
            if (hasRow) out += (ar ? "$" : "") + std::to_string(r + 1);
        };
        corner(r0, c0, ar0, ac0);
        if (t.refKind == Token::RefKind::Cell) continue;
        out += ':';
        corner(r1, c1, ar1, ac1);
    }
    out.append(text.substr(done));
    return out;
}

std::string shiftProblem(const Book& book, const Shift& s) {
    const Sheet& on = *book.sheets[s.sheet];
    const char* what = s.rows ? "rows" : "columns";
    if (s.count == 0 || s.at >= s.limit() || s.count > s.limit() - s.at) return std::string("a sheet has not that many ") + what;
    if (s.insert) {
        const uint32_t last = s.limit() - s.count;  // from here on they would be pushed off
        for (uint32_t r = s.rows ? std::max(last, s.at) : s.from; r < on.rows.size() && (s.rows || r <= s.to); ++r)
            for (const Cell& c : on.rows[r].cells) {
                const bool lost = s.rows ? c.col >= s.from && c.col <= s.to : c.col >= last && c.col >= s.at;
                if (lost && holds(c)) return cellName(r, c.col) + " would be pushed off the end of the sheet";
            }
    }
    for (const Formula& f : on.formulas)
        if (f.live && f.array && fateOf(s, f.area) == Fate::Cut)
            return "the array formula in " + areaName(f.area) + " cannot be taken apart";
    return {};
}

void shiftCells(Book& book, const Shift& s) {
    Sheet& on = *book.sheets[s.sheet];
    moveFormulas(on, s);
    if (!s.rows) moveColumns(on, s);
    else if (s.whole()) moveWholeRows(on, s);
    else if (s.insert) moveDown(on, s);
    else moveUp(on, s);
    for (size_t i = 0; i < book.sheets.size(); ++i)
        for (Formula& f : book.sheets[i]->formulas) {
            if (!f.live || (i != s.sheet && f.text.find('!') == std::string::npos)) continue;
            std::string now = shiftReferences(f.text, s, on.name, i == s.sheet);
            if (now != f.text) retext(f, std::move(now));
        }
    for (DefinedName& n : book.names) {
        std::string now = shiftReferences(n.text, s, on.name, n.sheet == static_cast<int32_t>(s.sheet));
        if (now == n.text) continue;
        n.text = std::move(now);
        n.expr.reset();
    }
}

namespace {

// The columns a structured reference names, folded: Sales[[#Totals],[Price]:[Count]].
std::vector<std::string> namedColumns(std::string_view spec) {
    std::vector<std::string> out;
    const auto part = [&](std::string_view s) {
        std::string plain;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\'' && i + 1 < s.size()) ++i;
            plain += s[i];
        }
        if (!s.empty() && s[0] != '#') out.push_back(foldCase(plain));
    };
    while (!spec.empty() && (spec.front() == ' ' || spec.front() == '@')) spec.remove_prefix(1);
    if (spec.empty() || spec.front() != '[') {
        part(spec);
        return out;
    }
    for (size_t i = 0; i < spec.size(); ++i) {
        if (spec[i] != '[') continue;
        size_t end = i + 1;
        while (end < spec.size() && spec[end] != ']') end += spec[end] == '\'' ? 2 : 1;
        part(spec.substr(i + 1, std::min(end, spec.size()) - i - 1));
        i = end;
    }
    return out;
}

}  // namespace

void dropTableReferences(Book& book, std::string_view table, const std::vector<std::string>* columns) {
    const TableRef* const at = book.table(table);
    const std::string want = foldCase(table);
    std::vector<std::string> gone;
    if (columns)
        for (const std::string& c : *columns) gone.push_back(foldCase(c));
    const auto rewritten = [&](const std::string& text, bool inside) {
        std::string out;
        size_t done = 0;
        for (const Token& t : formulaTokens(text)) {
            if (t.kind == Token::Kind::Bad || t.kind == Token::Kind::End) break;
            bool lost = false;
            if (t.kind == Token::Kind::Struct && (t.text.empty() ? inside : foldCase(t.text) == want)) {
                lost = !columns;
                if (columns)
                    for (const std::string& c : namedColumns(t.sheet)) lost = lost || std::find(gone.begin(), gone.end(), c) != gone.end();
            } else if (t.kind == Token::Kind::Name && !columns && !t.onSheet) {
                lost = foldCase(t.text) == want;
            }
            if (!lost) continue;
            out.append(text, done, t.from - done);
            out += "#REF!";
            done = t.to;
        }
        out.append(text, done, std::string::npos);
        return out;
    };
    for (size_t i = 0; i < book.sheets.size(); ++i)
        for (Formula& f : book.sheets[i]->formulas) {
            if (!f.live) continue;
            const bool inside = at && at->area.sheet == i && at->area.holds(f.row, f.col);
            std::string now = rewritten(f.text, inside);
            if (now != f.text) retext(f, std::move(now));
        }
    for (DefinedName& n : book.names) {
        std::string now = rewritten(n.text, false);
        if (now == n.text) continue;
        n.text = std::move(now);
        n.expr.reset();
    }
}

// ---- states of a book ------------------------------------------------------------------

namespace {

constexpr size_t kLeastRows = 16, kMostRows = 256;  // kept in one piece
constexpr size_t kFormulasTogether = 64;

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

uint64_t bitsOf(const Cell& c) {
    if (c.kind == CellKind::Empty) return 0;
    if (c.kind == CellKind::String) return c.str;
    uint64_t v;
    std::memcpy(&v, &c.num, sizeof v);
    return c.kind == CellKind::Error ? v ^ c.str : v;
}

bool sameCell(const Cell& a, const Cell& b) {
    return a.col == b.col && a.kind == b.kind && a.style == b.style && a.formula == b.formula && bitsOf(a) == bitsOf(b);
}

uint64_t hashOf(const Row& r) {
    uint64_t h = mix(r.cells.size() + 1, r.style * 16 + (r.styled ? 1 : 0) + (r.hidden ? 2 : 0) + (r.collapsed ? 4 : 0));
    h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(r.height * 64)) * 8 + r.outline);
    for (const Cell& c : r.cells) {
        h = mix(h, bitsOf(c));
        h = mix(h, (uint64_t{c.formula} << 32) ^ (uint64_t{c.style} << 20) ^ (uint64_t{c.col} << 3) ^ static_cast<uint64_t>(c.kind));
    }
    return h;
}

bool sameFormula(const Formula& a, const Formula& b) {
    return a.row == b.row && a.col == b.col && a.live == b.live && a.array == b.array && a.spills == b.spills && a.broken == b.broken &&
           a.area == b.area && a.text == b.text;
}

}  // namespace

// Rows from..to in one piece, the same as one there is already where they are.
std::shared_ptr<const BookHistory::Rows> BookHistory::keep(const Sheet& sheet, size_t from, size_t to, uint64_t hash) {
    const auto same = [&](const Rows& k) {
        if (k.heads.size() != to - from) return false;
        const Cell* c = k.cells.data();
        for (size_t i = from; i < to; ++i) {
            const Row& r = sheet.rows[i];
            const RowHead& h = k.heads[i - from];
            if (h.cells != r.cells.size() || h.height != r.height || h.style != r.style || h.outline != r.outline ||
                h.styled != r.styled || h.hidden != r.hidden || h.collapsed != r.collapsed)
                return false;
            for (const Cell& x : r.cells)
                if (!sameCell(x, *c++)) return false;
        }
        return true;
    };
    const auto [first, last] = kept_.equal_range(hash);
    for (auto it = first; it != last; ++it)
        if (same(*it->second)) return it->second;
    auto k = std::make_shared<Rows>();
    size_t cells = 0;
    for (size_t i = from; i < to; ++i) cells += sheet.rows[i].cells.size();
    k->heads.reserve(to - from);
    k->cells.reserve(cells);
    for (size_t i = from; i < to; ++i) {
        const Row& r = sheet.rows[i];
        k->heads.push_back({r.height, r.style, static_cast<uint32_t>(r.cells.size()), r.outline, r.styled, r.hidden, r.collapsed});
        k->cells.insert(k->cells.end(), r.cells.begin(), r.cells.end());
    }
    kept_.emplace(hash, k);
    return k;
}

uint32_t BookHistory::mark(const Book& book) {
    State now;
    now.names = book.names;
    now.tables = book.tables;
    now.date1904 = book.date1904;
    const State* const before = states_.empty() ? nullptr : &states_.back();
    for (size_t s = 0; s < book.sheets.size(); ++s) {
        const Sheet& sheet = *book.sheets[s];
        SheetState state;
        state.name = sheet.name;
        state.colStyles = sheet.colStyles;
        // A piece ends where the rows themselves say, so rows that only moved
        // fall into the pieces they were in.
        uint64_t hash = 0;
        size_t from = 0;
        for (size_t r = 0; r < sheet.rows.size(); ++r) {
            const uint64_t h = hashOf(sheet.rows[r]);
            hash = mix(hash, h);
            const size_t n = r + 1 - from;
            if (r + 1 < sheet.rows.size() && n < kMostRows && (n < kLeastRows || (h >> 40) % 64 != 0)) continue;
            state.rows.push_back(keep(sheet, from, r + 1, hash));
            from = r + 1;
            hash = 0;
        }
        for (size_t i = 0; i < sheet.formulas.size(); i += kFormulasTogether) {
            const size_t end = std::min(sheet.formulas.size(), i + kFormulasTogether), k = i / kFormulasTogether;
            const auto a = sheet.formulas.begin() + static_cast<std::ptrdiff_t>(i), b = sheet.formulas.begin() + static_cast<std::ptrdiff_t>(end);
            std::shared_ptr<const Formulas> piece;
            if (before && s < before->sheets.size() && k < before->sheets[s].formulas.size()) {
                const auto& had = before->sheets[s].formulas[k];
                if (std::equal(a, b, had->begin(), had->end(), sameFormula)) piece = had;
            }
            if (!piece) piece = std::make_shared<const Formulas>(a, b);
            state.formulas.push_back(std::move(piece));
        }
        now.sheets.push_back(std::move(state));
    }
    states_.push_back(std::move(now));
    return static_cast<uint32_t>(states_.size() - 1);
}

bool BookHistory::rewind(Book& book, uint32_t mark) {
    if (mark >= states_.size()) return false;
    const State& to = states_[mark];
    book.names = to.names;
    book.tables = to.tables;
    book.date1904 = to.date1904;
    book.sheets.resize(to.sheets.size());
    for (size_t s = 0; s < to.sheets.size(); ++s) {
        const SheetState& from = to.sheets[s];
        if (!book.sheets[s]) book.sheets[s] = std::make_unique<Sheet>();
        Sheet& sheet = *book.sheets[s];
        sheet.name = from.name;
        sheet.colStyles = from.colStyles;
        size_t rows = 0, formulas = 0;
        for (const auto& k : from.rows) rows += k->heads.size();
        for (const auto& k : from.formulas) formulas += k->size();
        sheet.rows.resize(rows);
        size_t r = 0;
        for (const auto& k : from.rows) {
            const Cell* c = k->cells.data();
            for (const RowHead& h : k->heads) {
                Row& row = sheet.rows[r++];
                row.height = h.height;
                row.style = h.style;
                row.outline = h.outline;
                row.styled = h.styled;
                row.hidden = h.hidden;
                row.collapsed = h.collapsed;
                row.cells.assign(c, c + h.cells);
                c += h.cells;
            }
        }
        sheet.formulas.resize(formulas);
        size_t i = 0;
        for (const auto& k : from.formulas)
            for (const Formula& f : *k) {
                Formula& now = sheet.formulas[i++];
                if (now.expr && sameFormula(now, f)) continue;
                now = f;
            }
    }
    return true;
}

}  // namespace bro::office
