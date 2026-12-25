#pragma once

// What the functions of a formula are written against: operands, and the
// calculation that reads cells for them (calc_eval.cpp). The order formulas are
// worked out in, and which of them need it, is calc_engine.h's.

#include "office/formula.h"

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::office {

/// One value. An error's CellError is in `num`, as in a Cell.
struct Scalar {
    CellKind kind = CellKind::Empty;
    double num = 0;
    std::string str;

    static Scalar number(double v) {
        if (!std::isfinite(v)) return error(CellError::Num);
        return {CellKind::Number, v, {}};
    }
    static Scalar text(std::string s) { return {CellKind::String, 0, std::move(s)}; }
    static Scalar boolean(bool b) { return {CellKind::Bool, b ? 1.0 : 0.0, {}}; }
    static Scalar error(CellError e) { return {CellKind::Error, static_cast<double>(e), {}}; }
    bool isError() const { return kind == CellKind::Error; }
    CellError why() const { return static_cast<CellError>(static_cast<int>(num)); }
};

struct Grid {
    uint32_t rows = 0, cols = 0;
    std::vector<Scalar> cells;  // by row

    Grid() = default;
    Grid(uint32_t r, uint32_t c) : rows(r), cols(c), cells(size_t{r} * c) {}
    Scalar& at(uint32_t r, uint32_t c) { return cells[size_t{r} * cols + c]; }
    const Scalar& at(uint32_t r, uint32_t c) const { return cells[size_t{r} * cols + c]; }
};

struct Lambda;

struct Operand {
    enum class Kind : uint8_t { One, Many, Refs, Missing, Function };
    Kind kind = Kind::One;
    Scalar one;
    std::shared_ptr<const Grid> many;
    std::vector<Area> refs;  // several for a union, and for a reference over several sheets
    std::shared_ptr<const Lambda> lambda;

    Operand() = default;
    Operand(Scalar s) : one(std::move(s)) {}
    Operand(double v) : one(Scalar::number(v)) {}
    Operand(CellError e) : one(Scalar::error(e)) {}
    Operand(Grid g) : kind(Kind::Many), many(std::make_shared<const Grid>(std::move(g))) {}
    Operand(std::shared_ptr<const Grid> g) : kind(Kind::Many), many(std::move(g)) {}
    Operand(Area a) : kind(Kind::Refs), refs{a} {}
    Operand(std::shared_ptr<const Lambda> f) : kind(Kind::Function), lambda(std::move(f)) {}

    bool missing() const { return kind == Kind::Missing; }
    bool isError() const { return kind == Kind::One && one.isError(); }
};

struct FunctionEntry;

/// What LAMBDA makes: names for its arguments, a body, and what the names
/// around it stood for. Or a function given by its name alone: BYROW(A1:C9, SUM).
struct Lambda {
    std::vector<std::string> params;  // folded
    size_t least = 0;                 // those after it are in [brackets] and may be left out
    std::shared_ptr<const Expr> body;
    std::vector<std::pair<std::string, Operand>> scope;
    const FunctionEntry* builtin = nullptr;
};

/// A cell or an array's item as Calc::each hands it over.
struct Item {
    CellKind kind = CellKind::Empty;
    double num = 0;
    std::string_view str;
    uint32_t row = 0, col = 0;  // within its area or array
    bool ref = false;
};

/// Where each value of a row or column is, for exact lookups.
struct CalcIndex {
    std::mutex lock;
    bool ready = false;
    std::unordered_map<std::string, uint32_t> places;
};

class CalcEngine;

/// How a formula stands in one run.
enum class CalcState : uint8_t { New, Waiting, Running, Done };

/// What all the threads of a run read. Only `index` changes while they do.
struct CalcShared {
    CalcShared(Book& b, CalcEngine& e) : book(b), engine(e) {}
    Book& book;
    CalcEngine& engine;
    double now = 0;
    bool iterate = false;  // a circle takes the value its cell last had, not 0
    std::vector<std::vector<CalcState>> state;  // by sheet, by place in Sheet::formulas
    std::unordered_map<std::string, std::vector<const DefinedName*>> names;  // by folded name
    std::unordered_map<std::string, uint32_t> sheets;                        // by folded name
    std::mutex indexLock;
    std::map<std::array<uint32_t, 5>, std::shared_ptr<CalcIndex>> index;
};

/// A step of how a value came to be (calc_audit.cpp).
struct Explained {
    std::string text;     // this part of the formula
    std::string at;       // the cell or range it is, if it is one
    std::string formula;  // of that cell
    std::string note;
    Operand value;
    std::vector<Explained> parts;
};

class Calc {
public:
    /// `alone`: no other thread is calculating, so a formula that is met before
    /// its turn is worked out there and then.
    Calc(CalcShared& shared, bool alone);

    Book& book;
    const double now;
    uint32_t sheet = 0, row = 0, col = 0;  // the formula being worked out

    /// Works a formula out. False when its cell has to keep the value it had:
    /// it calls something that is not calculated here.
    bool work(uint32_t s, const Formula& f, Operand& out);

    Operand eval(const Expr& e, bool arrays);
    Scalar cell(uint32_t s, uint32_t r, uint32_t c);
    /// The one value an operand is here: a range's in the formula's own row or
    /// column, an array's first.
    Scalar single(const Operand& o);
    /// All of it as an array; a range is cut off after the sheet's last row.
    std::shared_ptr<const Grid> grid(const Operand& o);
    void shape(const Operand& o, uint32_t& rows, uint32_t& cols) const;
    /// Every cell that is not empty, row by row; `f` answers false to stop.
    template <typename F>
    void each(const Operand& o, F&& f);
    /// The row (or, across, the column) of `area` whose value is exactly `want`,
    /// by an index kept while the calculation runs; -1 for none.
    int64_t indexed(const Area& area, const Scalar& want);
    /// A formula's text as a reference (INDIRECT).
    Operand reference(std::string_view text);
    Area clip(const Area& a) const;
    /// Calls what LAMBDA made. An argument may be missing where it is optional.
    Operand invoke(const Lambda& f, std::span<const Operand> args);
    /// As invoke, but one value: #CALC! for an array.
    Scalar invokeOne(const Lambda& f, std::span<const Operand> args);

    /// The ranges `e` names where it stands, as far as they can be told without
    /// calculating; `dynamic` when not all can, `always` when it is to be worked
    /// out in every run.
    void collect(const Expr& e, uint32_t s, uint32_t r, uint32_t c, std::vector<Area>& out, bool& dynamic, bool& always);
    /// `e` explained as it is worked out in the cell set by `sheet`, `row`, `col`.
    Explained explain(const Expr& e, bool arrays, int depth);

    bool escaped = false;  // it met a formula that is not worked out, on a thread that may not do it
    std::unordered_set<std::string> unsupported;
    std::unordered_set<uint64_t> circular;  // (sheet << 32 | formula)

private:
    /// Works a cell's formula out if it is not yet; false in a circle.
    bool refresh(uint32_t s, uint32_t formula);
    Operand call(const Expr& e, bool arrays);
    Operand special(const Expr& e, bool arrays);
    Operand binary(const Expr& e, bool arrays);
    Operand combine(Expr::Op op, const Operand& a, const Operand& b, bool arrays);
    Operand run(const FunctionEntry& f, std::vector<Operand>& args, bool arrays);
    Operand named(const Expr& e, bool arrays);
    Operand structured(const Expr& e, uint32_t s, uint32_t r, uint32_t c) const;
    const Expr* nameExpr(const Expr& e, uint32_t s) const;
    int32_t sheetNamed(const std::string& name) const;
    bool areaOf(const Expr& e, uint32_t s, uint32_t r, uint32_t c, Area& out) const;
    /// A reference over the sheets from one to another ('Jan:Mar'!A1).
    bool areasOf(const Expr& e, std::vector<Area>& out) const;
    bool wide(const Operand& o) const;  // more than one value

    friend class CalcEngine;
    CalcShared& shared_;
    const bool alone_;
    std::vector<std::pair<std::string, Operand>> let_;
    std::vector<const Expr*> inNames_;  // names being collected, so one that uses itself ends
    bool kept_ = false;
    int depth_ = 0;
};

using FunctionBody = Operand (*)(Calc& calc, std::span<Operand> args);
struct FunctionEntry {
    const char* name;
    FunctionInfo info;
    FunctionBody body;
};
const FunctionEntry* findFunction(std::string_view name);
std::span<const FunctionEntry> mathFunctions();         // formula_functions.cpp
std::span<const FunctionEntry> scalarFunctions();       // formula_scalar.cpp
std::span<const FunctionEntry> financeFunctions();      // formula_finance.cpp
std::span<const FunctionEntry> textDateFunctions();     // formula_text.cpp
std::span<const FunctionEntry> lookupFunctions();       // formula_lookup.cpp
std::span<const FunctionEntry> distributionFunctions(); // calc_distributions.cpp
std::span<const FunctionEntry> statisticFunctions();    // calc_statistics.cpp
std::span<const FunctionEntry> engineeringFunctions();  // calc_engineering.cpp
std::span<const FunctionEntry> bondFunctions();         // calc_bonds.cpp
std::span<const FunctionEntry> matrixFunctions();       // calc_math.cpp
std::span<const FunctionEntry> arrayFunctions();        // calc_arrays.cpp
std::span<const FunctionEntry> groupFunctions();        // calc_group.cpp
std::span<const FunctionEntry> oddBondFunctions();      // calc_odd.cpp

// ---- coercions (formula_functions.cpp) ---------------------------------------------

/// A text as the number it spells ("12%", "1,234.5", "$3", "2024-01-31"), if any.
bool textToNumber(std::string_view text, bool date1904, double& out);
/// As arithmetic takes a value: a number, or an error.
Scalar toNumber(const Scalar& s, bool date1904);
std::string toText(const Scalar& s);
/// As a condition takes a value: a boolean, or an error.
Scalar toTruth(const Scalar& s, bool date1904);
/// -1, 0 or 1: numbers before texts before booleans, texts without case.
int compareScalars(const Scalar& a, const Scalar& b);
inline Scalar scalarOf(const Item& i) { return {i.kind, i.num, std::string(i.str)}; }

// An argument already coerced to its letter in FunctionInfo::params.
inline double numArg(std::span<Operand> a, size_t i, double otherwise = 0) {
    return i < a.size() && !a[i].missing() ? a[i].one.num : otherwise;
}
inline std::string textArg(std::span<Operand> a, size_t i, std::string otherwise = {}) {
    return i < a.size() && !a[i].missing() ? a[i].one.str : std::move(otherwise);
}
inline bool given(std::span<Operand> a, size_t i) { return i < a.size() && !a[i].missing(); }

/// What a criterion such as ">=10", "<>", "a*" or 5 accepts.
class Criterion {
public:
    Criterion(const Scalar& s, bool date1904);
    bool operator()(CellKind kind, double num, std::string_view str) const;
    bool acceptsEmpty() const { return (*this)(CellKind::Empty, 0, {}); }

private:
    enum class Op : uint8_t { Eq, Ne, Lt, Le, Gt, Ge };
    Op op_ = Op::Eq;
    Scalar want_;
    bool wild_ = false;
};
/// `*` any run, `?` any character, `~` before one of them itself. Both folded.
bool wildcardMatch(std::string_view pattern, std::string_view text);

/// The numbers of `args` as SUM takes them: texts and booleans in cells passed
/// over. Answers the first error, or an empty value.
Scalar numbersOf(Calc& calc, std::span<Operand> args, std::vector<double>& out);
/// A tree as a formula's text again.
std::string formulaText(const Expr& e);

template <typename F>
void Calc::each(const Operand& o, F&& f) {
    if (o.kind == Operand::Kind::Missing || o.kind == Operand::Kind::Function) return;
    if (o.kind == Operand::Kind::One) {
        if (o.one.kind != CellKind::Empty) f(Item{o.one.kind, o.one.num, o.one.str, 0, 0, false});
        return;
    }
    if (o.kind == Operand::Kind::Many) {
        for (uint32_t r = 0; r < o.many->rows; ++r)
            for (uint32_t c = 0; c < o.many->cols; ++c) {
                const Scalar& s = o.many->at(r, c);
                if (s.kind != CellKind::Empty && !f(Item{s.kind, s.num, s.str, r, c, false})) return;
            }
        return;
    }
    for (const Area& a : o.refs) {
        // By place, not iterator: working a formula out may add cells.
        for (uint32_t r = a.r0; r <= a.r1 && r < book.sheets[a.sheet]->rows.size(); ++r) {
            const auto from = [&](uint32_t c) {
                const auto& cells = book.sheets[a.sheet]->rows[r].cells;
                size_t lo = 0, hi = cells.size();
                while (lo < hi) {
                    const size_t mid = (lo + hi) / 2;
                    if (cells[mid].col < c) lo = mid + 1;
                    else hi = mid;
                }
                return lo;
            };
            for (size_t i = a.c0 ? from(a.c0) : 0; i < book.sheets[a.sheet]->rows[r].cells.size(); ++i) {
                const Cell* c = &book.sheets[a.sheet]->rows[r].cells[i];
                const uint32_t at = c->col;
                if (at > a.c1) break;
                double num = 0;
                CellKind kind;
                if (c->formula && !refresh(a.sheet, c->formula)) {
                    kind = CellKind::Number;  // a circle: 0 until it is broken
                } else {
                    if (c->formula) {
                        i = from(at);
                        c = &book.sheets[a.sheet]->rows[r].cells[i];
                    }
                    kind = c->kind;
                    num = c->num;
                }
                if (kind == CellKind::Empty) continue;
                if (!f(Item{kind, num, kind == CellKind::String ? std::string_view(book.text(c->str)) : std::string_view(),
                            r - a.r0, at - a.c0, true}))
                    return;
            }
        }
    }
}

}  // namespace bro::office
