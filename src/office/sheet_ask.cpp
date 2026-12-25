#include "office/sheet_ask.h"

#include <algorithm>

namespace bro::office {

BookAsker::BookAsker(Book& book, double now) : shared_(book, none_) {
    shared_.now = now;
    for (const auto& s : book.sheets) shared_.state.emplace_back(s->formulas.size(), CalcState::Done);
    for (uint32_t s = static_cast<uint32_t>(book.sheets.size()); s-- > 0;) shared_.sheets[foldCase(book.sheets[s]->name)] = s;
    for (DefinedName& n : book.names) {
        if (!n.expr) {
            std::string err;
            n.expr = parseFormula(n.text, err);
            if (!n.expr) {
                auto bad = std::make_shared<Expr>();
                bad->kind = Expr::Kind::Error;
                bad->error = CellError::Name;
                for (const Token& t : formulaTokens(n.text))
                    if (t.external) bad->text = n.text;
                n.expr = bad;
            }
        }
        shared_.names[foldCase(n.name)].push_back(&n);
    }
    calc_ = std::make_unique<Calc>(shared_, true);  // after `now`, which it copies
}

Operand BookAsker::ask(const std::shared_ptr<const Expr>& e, uint32_t s, uint32_t r, uint32_t c) {
    Formula f;
    f.expr = e;
    f.row = r;
    f.col = c;
    f.area = {s, r, c, r, c};
    f.spills = true;  // over whole ranges, as formulas in conditional formats are too
    Operand out;
    if (!calc_->work(s, f, out)) return CellError::Name;
    return out;
}

bool BookAsker::holds(const std::shared_ptr<const Expr>& e, uint32_t s, uint32_t r, uint32_t c) {
    const Scalar v = toTruth(calc_->single(ask(e, s, r, c)), shared_.book.date1904);
    return !v.isError() && v.num != 0;
}

namespace {

template <typename F>
void eachCell(const Book& book, std::span<const Area> areas, F&& f) {
    for (const Area& a : areas) {
        const Sheet& on = *book.sheets[a.sheet];
        for (uint32_t r = a.r0; r <= a.r1 && r < on.rows.size(); ++r) {
            const auto& cells = on.rows[r].cells;
            auto it = std::lower_bound(cells.begin(), cells.end(), a.c0, [](const Cell& c, uint32_t col) { return c.col < col; });
            for (; it != cells.end() && it->col <= a.c1; ++it) f(*it);
        }
    }
}

}  // namespace

std::vector<double> sortedNumbers(const Book& book, std::span<const Area> areas) {
    std::vector<double> out;
    eachCell(book, areas, [&](const Cell& c) {
        if (c.kind == CellKind::Number) out.push_back(c.num);
    });
    std::sort(out.begin(), out.end());
    return out;
}

std::string valueKey(const Book& book, const Cell* cell) {
    if (!cell || cell->kind == CellKind::Empty) return {};
    if (cell->kind == CellKind::String) return book.text(cell->str).empty() ? std::string() : "s" + foldCase(book.text(cell->str));
    std::string out(1, cell->kind == CellKind::Number ? 'n' : cell->kind == CellKind::Bool ? 'b' : 'e');
    appendNumber(out, cell->num);
    return out;
}

std::vector<std::string> repeatedKeys(const Book& book, std::span<const Area> areas) {
    std::unordered_map<std::string, uint32_t> seen;
    std::vector<std::string> out;
    eachCell(book, areas, [&](const Cell& c) {
        std::string key = valueKey(book, &c);
        if (key.empty()) return;
        uint32_t& n = seen[key];
        if (++n == 2) out.push_back(std::move(key));
    });
    return out;
}

FormulaFault formulaFault(std::string_view text) {
    FormulaFault out;
    parseFormula(text, out.why, &out.at);
    return out;
}

}  // namespace bro::office
