// How a value came to be, and what in a workbook looks like a mistake.

#include "office/calc_engine.h"

#include <algorithm>

namespace bro::office {

namespace {

using Kind = Expr::Kind;
using Op = Expr::Op;

const char* operatorText(Op op) {
    switch (op) {
        case Op::Add: return "+";
        case Op::Sub: return "-";
        case Op::Mul: return "*";
        case Op::Div: return "/";
        case Op::Pow: return "^";
        case Op::Join: return "&";
        case Op::Eq: return "=";
        case Op::Ne: return "<>";
        case Op::Lt: return "<";
        case Op::Le: return "<=";
        case Op::Gt: return ">";
        case Op::Ge: return ">=";
        case Op::Range: return ":";
        case Op::Meet: return " ";
        case Op::Union: return ",";
        case Op::At: return "@";
    }
    return "?";
}

int level(const Expr& e) {
    if (e.kind != Kind::Binary) return 9;
    switch (e.op) {
        case Op::Eq: case Op::Ne: case Op::Lt: case Op::Le: case Op::Gt: case Op::Ge: return 1;
        case Op::Join: return 2;
        case Op::Add: case Op::Sub: return 3;
        case Op::Mul: case Op::Div: return 4;
        case Op::Pow: return 5;
        default: return 8;
    }
}

std::string textLiteral(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        out += c;
        if (c == '"') out += c;
    }
    return out + '"';
}

std::string areaText(const Area& a) {
    if (a.r0 == 0 && a.r1 == kMaxRows - 1) return columnName(a.c0) + ":" + columnName(a.c1);
    if (a.c0 == 0 && a.c1 == kMaxCols - 1) return std::to_string(a.r0 + 1) + ":" + std::to_string(a.r1 + 1);
    return areaName(a);
}

}  // namespace

std::string formulaText(const Expr& e) {
    const std::string sheet = e.onSheet ? quoteSheet(e.sheet) + "!" : std::string();
    const auto list = [&](size_t from) {
        std::string s;
        for (size_t i = from; i < e.args.size(); ++i) s += (i > from ? "," : "") + formulaText(*e.args[i]);
        return s;
    };
    switch (e.kind) {
        case Kind::Number: return toText(Scalar::number(e.num));
        case Kind::Text: return textLiteral(e.text);
        case Kind::Bool: return e.num != 0 ? "TRUE" : "FALSE";
        case Kind::Error: return cellErrorText(e.error);
        case Kind::Missing: return {};
        case Kind::Ref: return sheet + areaText(e.area);
        case Kind::Name: return sheet + e.text;
        case Kind::Struct: return e.text + "[" + e.columns + "]";
        case Kind::Percent: return formulaText(*e.args[0]) + "%";
        case Kind::Unary: {
            const bool wrap = e.args[0]->kind == Kind::Binary && level(*e.args[0]) < 8;
            return operatorText(e.op) + (wrap ? "(" + formulaText(*e.args[0]) + ")" : formulaText(*e.args[0]));
        }
        case Kind::Binary: {
            const int here = level(e);
            const auto side = [&](const Expr& s, bool right) {
                const std::string t = formulaText(s);
                return level(s) < here || (right && level(s) == here && s.kind == Kind::Binary) ? "(" + t + ")" : t;
            };
            const std::string s = side(*e.args[0], false) + operatorText(e.op) + side(*e.args[1], true);
            return e.op == Op::Union ? "(" + s + ")" : s;
        }
        case Kind::Call:
            if (e.text.empty()) return formulaText(*e.args[0]) + "(" + list(1) + ")";
            if (e.text == "ANCHORARRAY" && e.args.size() == 1) return formulaText(*e.args[0]) + "#";
            return e.text + "(" + list(0) + ")";
        case Kind::Array: {
            std::string s = "{";
            for (size_t i = 0; i < e.args.size(); ++i) s += (i == 0 ? "" : i % e.arrayCols ? "," : ";") + formulaText(*e.args[i]);
            return s + "}";
        }
    }
    return {};
}

// ---- how a value came to be --------------------------------------------------------

Explained Calc::explain(const Expr& e, bool arrays, int depth) {
    Explained out;
    out.text = formulaText(e);
    const auto refer = [&](const Operand& o) {
        if (o.kind != Operand::Kind::Refs || o.refs.empty()) return;
        const Area& a = o.refs[0];
        out.at = quoteSheet(book.sheets[a.sheet]->name) + "!" + areaText(a);
        if (o.refs.size() > 1) out.at += " and " + std::to_string(o.refs.size() - 1) + " more";
        if (!a.single() || o.refs.size() > 1) return;
        const Cell* c = book.sheets[a.sheet]->find(a.r0, a.c0);
        if (c && c->formula) out.formula = "=" + book.sheets[a.sheet]->formulas[c->formula - 1].text;
        if (!c || c->kind == CellKind::Empty) out.note = "the cell is empty";
    };
    const auto part = [&](const Expr& a) {
        if (depth <= 0 || a.kind == Kind::Missing || a.kind == Kind::Number || a.kind == Kind::Text || a.kind == Kind::Bool || a.kind == Kind::Array) return;
        out.parts.push_back(explain(a, arrays, depth - 1));
    };
    if (e.kind == Kind::Ref || e.kind == Kind::Struct) {
        out.value = eval(e, arrays);
        refer(out.value);
        return out;
    }
    if (e.kind == Kind::Name) {
        out.value = eval(e, arrays);
        refer(out.value);
        if (const Expr* n = nameExpr(e, sheet); n && n->kind != Kind::Ref && n->kind != Kind::Struct) part(*n);
        return out;
    }
    const std::string_view f = e.kind == Kind::Call ? std::string_view(e.text) : std::string_view();
    const auto note = [&](const Operand& test) {
        const Scalar k = toTruth(single(test), book.date1904);
        return k;
    };
    if (f == "LET" && e.args.size() >= 3 && e.args.size() % 2 == 1) {
        const size_t had = let_.size();
        for (size_t i = 0; i + 1 < e.args.size(); i += 2) {
            part(*e.args[i + 1]);
            if (!out.parts.empty() && depth > 0) out.parts.back().note = "this is " + e.args[i]->text;
            let_.emplace_back(foldCase(e.args[i]->text), eval(*e.args[i + 1], arrays));
        }
        part(*e.args.back());
        out.value = eval(*e.args.back(), arrays);
        let_.resize(had);
        return out;
    }
    if (f == "IF" && e.args.size() >= 2) {
        const Operand test = eval(*e.args[0], arrays);
        part(*e.args[0]);
        if (!wide(test)) {  // the way it did not take is not shown
            const Scalar k = note(test);
            const size_t took = k.num != 0 ? 1 : 2;
            if (!k.isError()) {
                out.note = took == 1 ? "the condition holds" : "the condition does not hold";
                if (took < e.args.size()) part(*e.args[took]);
            }
        } else {
            for (size_t i = 1; i < e.args.size(); ++i) part(*e.args[i]);
        }
    } else if (f == "IFS") {
        for (size_t i = 0; i + 1 < e.args.size(); i += 2) {
            const Scalar k = note(eval(*e.args[i], arrays));
            part(*e.args[i]);
            if (!k.isError() && k.num == 0) continue;
            part(*e.args[i + 1]);
            out.note = "condition " + std::to_string(i / 2 + 1) + " holds";
            break;
        }
    } else if (f == "IFERROR" || f == "IFNA") {
        part(*e.args[0]);
        const Scalar k = single(eval(*e.args[0], arrays));
        if (e.args.size() > 1 && k.isError() && (f == "IFERROR" || k.why() == CellError::NA)) {
            out.note = std::string("the first came out as ") + cellErrorText(k.why());
            part(*e.args[1]);
        }
    } else if (f != "LAMBDA") {
        for (const auto& a : e.args)
            if (a->kind != Kind::Call || a->text != "LAMBDA") part(*a);
    }
    out.value = eval(e, arrays);
    refer(out.value);
    return out;
}

Explained CalcEngine::explain(Book& book, uint32_t s, uint32_t r, uint32_t c) {
    Explained out;
    const Cell* cell = book.sheets[s]->find(r, c);
    out.at = quoteSheet(book.sheets[s]->name) + "!" + cellName(r, c);
    if (!shared_ || !cell || !cell->formula) {
        if (!cell || cell->kind == CellKind::Empty) out.note = "the cell is empty";
        else {
            out.note = "the value was typed in, not calculated";
            Scalar v{cell->kind, cell->num, {}};
            if (cell->kind == CellKind::String) v.str = book.text(cell->str);
            out.value = v;
        }
        return out;
    }
    const Formula f = book.sheets[s]->formulas[cell->formula - 1];
    Calc calc(*shared_, true);
    calc.sheet = s;
    calc.row = f.row;
    calc.col = f.col;
    if (!f.expr) {
        out.note = "the formula is not one that can be read";
        out.formula = "=" + f.text;
        return out;
    }
    const std::string at = out.at;
    out = calc.explain(*f.expr, f.array || f.spills, 12);
    out.at = at;
    out.formula = "=" + f.text;
    if (f.row != r || f.col != c) out.note = "it is one of the cells filled from " + cellName(f.row, f.col);
    // What the cell holds, which is one of a formula's values when it has many.
    Scalar v{cell->kind, cell->num, {}};
    if (cell->kind == CellKind::String) v.str = book.text(cell->str);
    out.value = v;
    return out;
}

// ---- what looks like a mistake -------------------------------------------------------

namespace {

// A formula as it is from where it stands: the same in each cell it is filled into.
std::string pattern(const Formula& f) {
    std::string out;
    for (const Token& t : formulaTokens(f.text)) {
        if (t.kind == Token::Kind::End || t.kind == Token::Kind::Bad) break;
        if (t.kind != Token::Kind::Ref) {
            out += f.text.substr(t.from, t.to - t.from);
            out += '\x1f';
            continue;
        }
        out += t.sheet;
        out += '!';
        const auto corner = [&](uint32_t r, uint32_t c, bool ar, bool ac) {
            out += (ar ? "R" : "r") + std::to_string(ar ? int64_t{r} : int64_t{r} - f.row);
            out += (ac ? "C" : "c") + std::to_string(ac ? int64_t{c} : int64_t{c} - f.col);
        };
        const bool rows = t.refKind != Token::RefKind::Columns, cols = t.refKind != Token::RefKind::Rows;
        corner(rows ? t.r0 : 0, cols ? t.c0 : 0, t.absR0 || !rows, t.absC0 || !cols);
        if (t.refKind != Token::RefKind::Cell) corner(rows ? t.r1 : 0, cols ? t.c1 : 0, t.absR1 || !rows, t.absC1 || !cols);
        out += '\x1f';
    }
    return out;
}

void references(const Expr& e, const std::string& inside, std::vector<std::pair<const Expr*, std::string>>& out) {
    if (e.kind == Kind::Ref) out.emplace_back(&e, inside);
    for (const auto& a : e.args) references(*a, e.kind == Kind::Call ? e.text : inside, out);
}

bool numeric(std::string_view s) {
    double v;
    if (s.empty() || !textToNumber(s, false, v)) return false;
    // 007 is a code, and 1-2 or 3/4/2024 is read by who writes it.
    const bool digits = std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || std::string_view("+-., $%eE").find(c) != std::string_view::npos; });
    return digits && !(s.size() > 1 && s[0] == '0' && s[1] >= '0' && s[1] <= '9');
}

}  // namespace

std::vector<Finding> checkBook(const Book& book) {
    std::vector<Finding> out;
    const auto say = [&](const char* kind, const Area& a, std::string message) {
        // Runs down a column are one finding.
        for (size_t i = out.size(); i-- > 0 && out.size() - i <= 64;) {
            Finding& f = out[i];
            if (f.kind != kind || f.sheet != a.sheet || f.message != message || f.area.c0 != a.c0 || f.area.c1 != a.c1) continue;
            if (f.area.r1 + 1 != a.r0) continue;
            f.area.r1 = a.r1;
            return;
        }
        out.push_back({kind, a.sheet, a, std::move(message)});
    };
    for (uint32_t s = 0; s < book.sheets.size(); ++s) {
        const Sheet& on = *book.sheets[s];
        std::vector<std::string> patterns(on.formulas.size());
        for (size_t i = 0; i < patterns.size(); ++i)
            if (on.formulas[i].live) patterns[i] = pattern(on.formulas[i]);
        const std::string none;
        const auto patternAt = [&](int64_t r, int64_t c) -> const std::string& {
            if (r < 0 || c < 0 || r >= kMaxRows || c >= kMaxCols) return none;
            const Cell* k = on.find(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
            if (!k || !k->formula) return none;
            const Formula& f = on.formulas[k->formula - 1];
            return f.array || f.spills ? none : patterns[k->formula - 1];
        };
        const auto numberAt = [&](int64_t r, int64_t c) {
            if (r < 0 || c < 0 || r >= kMaxRows || c >= kMaxCols) return false;
            const Cell* k = on.find(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
            return k && k->kind == CellKind::Number && !k->formula;
        };
        for (uint32_t r = 0; r < on.rows.size(); ++r)
            for (const Cell& c : on.rows[r].cells) {
                const Area here{s, r, c.col, r, c.col};
                // What both neighbours down the column, or along the row, agree on.
                const auto agreed = [&]() -> const std::string& {
                    const std::string &up = patternAt(int64_t{r} - 1, c.col), &down = patternAt(int64_t{r} + 1, c.col);
                    if (!up.empty() && up == down) return up;
                    const std::string &left = patternAt(r, int64_t{c.col} - 1), &right = patternAt(r, int64_t{c.col} + 1);
                    return !left.empty() && left == right ? left : none;
                };
                if (!c.formula) {
                    if (c.kind == CellKind::String && numeric(book.text(c.str))) say("text", here, "a number is stored as text, so sums pass over it");
                    else if (c.kind == CellKind::Number && !agreed().empty()) say("constant", here, "a number was typed over a formula: its neighbours calculate");
                    continue;
                }
                const Formula& f = on.formulas[c.formula - 1];
                if (f.row != r || f.col != c.col || !f.expr) continue;
                const std::string& like = agreed();
                if (!f.array && !f.spills && !like.empty() && like != patterns[c.formula - 1])
                    say("pattern", here, "the formula differs from its neighbours, which agree with each other");
                std::vector<std::pair<const Expr*, std::string>> refs;
                references(*f.expr, {}, refs);
                bool below = false;  // an error that came from elsewhere
                for (const auto& [e, inside] : refs) {
                    const int32_t at = e->onSheet ? book.sheetIndex(e->sheet) : static_cast<int32_t>(s);
                    if (at < 0) continue;
                    const Sheet& to = *book.sheets[static_cast<size_t>(at)];
                    const Area& a = e->area;
                    const std::string name = (e->onSheet ? quoteSheet(e->sheet) + "!" : std::string()) + areaText(a);
                    if (a.single()) {
                        const Cell* k = to.find(a.r0, a.c0);
                        const bool asks = inside == "ISBLANK" || inside == "COUNTBLANK" || inside == "COUNTA" || inside == "ROW" || inside == "COLUMN" || inside == "OFFSET";
                        if ((!k || k->kind == CellKind::Empty) && !asks) say("empty", here, "it refers to " + name + ", which is empty");
                        below = below || (k && k->kind == CellKind::Error);
                        continue;
                    }
                    bool hidden = false;
                    for (uint32_t y = a.r0; y <= a.r1 && y < to.rows.size(); ++y)
                        for (const Cell& k : to.rows[y].cells) {
                            if (k.col < a.c0 || k.col > a.c1) continue;
                            below = below || k.kind == CellKind::Error;
                            hidden = hidden || (to.rows[y].hidden && k.kind == CellKind::Number);
                        }
                    const bool sums = inside == "SUM" || inside == "AVERAGE" || inside == "COUNT" || inside == "MIN" || inside == "MAX";
                    if (hidden && sums) say("hidden", here, inside + " of " + name + " counts rows that are hidden");
                    if (!sums || at != static_cast<int32_t>(s)) continue;
                    // SUM(B2:B9) in B11 with a number in B10; or one just above, under no header.
                    if (a.c0 == a.c1 && a.c0 == c.col && a.r1 + 1 < r && numberAt(int64_t{a.r1} + 1, a.c0))
                        say("short", here, inside + " of " + name + " stops before " + cellName(a.r1 + 1, a.c0) + ", which has a number too");
                    else if (a.r0 == a.r1 && a.r0 == r && a.c1 + 1 < c.col && numberAt(a.r0, int64_t{a.c1} + 1))
                        say("short", here, inside + " of " + name + " stops before " + cellName(a.r0, a.c1 + 1) + ", which has a number too");
                }
                if (c.kind == CellKind::Error && !below)
                    say("error", here, std::string("the formula comes out as ") + cellErrorText(static_cast<CellError>(static_cast<int>(c.num))));
            }
    }
    return out;
}

}  // namespace bro::office
