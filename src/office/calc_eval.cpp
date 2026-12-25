// The evaluation of a formula's tree. A formula that calls something not
// calculated here keeps the value its cell had.

#include "office/calc_engine.h"

#include <algorithm>
#include <cstring>

namespace bro::office {

namespace {

constexpr int kMaxDepth = 400;       // of eval within eval
constexpr int kMaxThreadDepth = 150; // on a thread, whose stack may be small
constexpr int kNestCost = 12;        // a formula worked out inside another
constexpr uint64_t kMaxGrid = 8'000'000;

using Kind = Operand::Kind;
using Op = Expr::Op;

bool isSpecial(std::string_view f) {
    static constexpr std::string_view kSpecial[] = {"IF",  "IFS",    "SWITCH",    "IFERROR",     "IFNA",
                                                    "CHOOSE", "LET", "LAMBDA", "ISOMITTED", "ANCHORARRAY"};
    return std::find(std::begin(kSpecial), std::end(kSpecial), f) != std::end(kSpecial);
}

// Those whose answer can change though nothing they name has.
bool isAlways(std::string_view f) {
    static constexpr std::string_view kAlways[] = {"NOW",      "TODAY",       "RAND",      "RANDBETWEEN", "RANDARRAY", "OFFSET",
                                                   "INDIRECT", "FORMULATEXT", "ISFORMULA", "SUBTOTAL",    "AGGREGATE", "CELL",
                                                   "INFO",     "ANCHORARRAY"};
    return std::find(std::begin(kAlways), std::end(kAlways), f) != std::end(kAlways);
}

Scalar operate(Op op, const Scalar& a, const Scalar& b, bool date1904) {
    if (a.isError()) return a;
    if (b.isError()) return b;
    switch (op) {
        case Op::Join: return Scalar::text(toText(a) + toText(b));
        case Op::Eq: return Scalar::boolean(compareScalars(a, b) == 0);
        case Op::Ne: return Scalar::boolean(compareScalars(a, b) != 0);
        case Op::Lt: return Scalar::boolean(compareScalars(a, b) < 0);
        case Op::Le: return Scalar::boolean(compareScalars(a, b) <= 0);
        case Op::Gt: return Scalar::boolean(compareScalars(a, b) > 0);
        case Op::Ge: return Scalar::boolean(compareScalars(a, b) >= 0);
        default: break;
    }
    const Scalar x = toNumber(a, date1904), y = toNumber(b, date1904);
    if (x.isError()) return x;
    if (y.isError()) return y;
    double v = 0;
    switch (op) {
        case Op::Add:
        case Op::Sub:
            v = op == Op::Add ? x.num + y.num : x.num - y.num;
            // What is left of 0.1+0.2-0.3 is not shown or compared as a value.
            if (std::fabs(v) < std::fabs(x.num) * 1e-15) v = 0;
            break;
        case Op::Mul: v = x.num * y.num; break;
        case Op::Div:
            if (y.num == 0) return Scalar::error(CellError::Div0);
            v = x.num / y.num;
            break;
        case Op::Pow:
            if (x.num == 0 && y.num == 0) return Scalar::error(CellError::Num);
            if (x.num == 0 && y.num < 0) return Scalar::error(CellError::Div0);
            v = std::pow(x.num, y.num);
            break;
        default: return Scalar::error(CellError::Value);
    }
    return Scalar::number(v);
}

// Item (r, c) of an array spread over a larger one: a single row or column
// repeats, and past any other there is nothing.
Scalar spread(const Grid& g, uint32_t r, uint32_t c) {
    if (g.rows == 1) r = 0;
    if (g.cols == 1) c = 0;
    return r < g.rows && c < g.cols ? g.at(r, c) : Scalar::error(CellError::NA);
}

Scalar coerce(char letter, const Scalar& s, bool date1904) {
    if (s.isError()) return s;
    if (letter == 'n') return toNumber(s, date1904);
    if (letter == 't') return Scalar::text(toText(s));
    if (letter == 'b') return toTruth(s, date1904);
    return s;
}

std::string plainColumn(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\'' && i + 1 < s.size()) ++i;
        out += s[i];
    }
    const size_t a = out.find_first_not_of(' '), b = out.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : out.substr(a, b - a + 1);
}

std::string indexKey(CellKind kind, double num, std::string_view str) {
    if (kind == CellKind::String) return "s" + foldCase(str);
    if (num == 0) num = 0;
    std::string key(1 + sizeof num, kind == CellKind::Number ? 'n' : kind == CellKind::Bool ? 'b' : 'e');
    std::memcpy(key.data() + 1, &num, sizeof num);
    return key;
}

}  // namespace

Scalar toTruth(const Scalar& s, bool date1904) {
    if (s.kind == CellKind::String) {
        const std::string low = foldCase(s.str);
        if (low == "true" || low == "false") return Scalar::boolean(low == "true");
        return Scalar::error(CellError::Value);
    }
    const Scalar n = toNumber(s, date1904);
    return n.isError() ? n : Scalar::boolean(n.num != 0);
}

Calc::Calc(CalcShared& shared, bool alone) : book(shared.book), now(shared.now), shared_(shared), alone_(alone) {}

bool Calc::work(uint32_t s, const Formula& f, Operand& out) {
    if (!f.expr) return false;
    const uint32_t sheetWas = sheet, rowWas = row, colWas = col;
    const bool keptWas = kept_;
    std::vector<std::pair<std::string, Operand>> letWas;
    letWas.swap(let_);
    sheet = s;
    row = f.row;
    col = f.col;
    kept_ = false;
    const bool arrays = f.array || f.spills;
    out = eval(*f.expr, arrays);
    // A range is read here, while this is still the formula being worked out.
    if (arrays) out = grid(out);
    else if (out.kind != Kind::One) out = single(out);
    const bool good = !kept_;
    sheet = sheetWas;
    row = rowWas;
    col = colWas;
    kept_ = keptWas;
    let_.swap(letWas);
    return good;
}

bool Calc::refresh(uint32_t s, uint32_t formula) {
    const CalcState state = shared_.state[s][formula - 1];
    if (state == CalcState::Done) return true;
    if (!alone_) {
        escaped = true;
        return true;
    }
    if (state == CalcState::Running || depth_ > kMaxDepth) {
        circular.insert((uint64_t{s} << 32) | formula);
        return shared_.iterate;
    }
    depth_ += kNestCost;
    const bool good = shared_.engine.ensure(*this, s, formula);
    depth_ -= kNestCost;
    return good;
}

// ---- what a formula names ------------------------------------------------------

int32_t Calc::sheetNamed(const std::string& name) const {
    const auto it = shared_.sheets.find(foldCase(name));
    return it == shared_.sheets.end() ? -1 : static_cast<int32_t>(it->second);
}

bool Calc::areaOf(const Expr& e, uint32_t s, uint32_t r, uint32_t c, Area& out) const {
    if (e.kind == Expr::Kind::Struct) {
        const Operand o = structured(e, s, r, c);
        if (o.kind != Kind::Refs) return false;
        out = o.refs[0];
        return true;
    }
    if (e.kind != Expr::Kind::Ref) return false;
    const int32_t on = e.onSheet ? sheetNamed(e.sheet) : static_cast<int32_t>(s);
    if (on < 0) return false;
    out = e.area;
    out.sheet = static_cast<uint32_t>(on);
    return true;
}

bool Calc::areasOf(const Expr& e, std::vector<Area>& out) const {
    if (e.kind != Expr::Kind::Ref || !e.onSheet) return false;
    const size_t colon = e.sheet.find(':');
    if (colon == std::string::npos) return false;
    const int32_t a = sheetNamed(e.sheet.substr(0, colon)), b = sheetNamed(e.sheet.substr(colon + 1));
    if (a < 0 || b < 0) return false;
    for (int32_t s = std::min(a, b); s <= std::max(a, b); ++s) {
        out.push_back(e.area);
        out.back().sheet = static_cast<uint32_t>(s);
    }
    return true;
}

void Calc::collect(const Expr& e, uint32_t s, uint32_t r, uint32_t c, std::vector<Area>& out, bool& dynamic, bool& always) {
    Area a;
    if (areaOf(e, s, r, c, a)) {
        out.push_back(a);
        return;
    }
    if (areasOf(e, out)) return;
    if (e.kind == Expr::Kind::Name || (e.kind == Expr::Kind::Call && !findFunction(e.text) && !isSpecial(e.text))) {
        if (const Expr* n = nameExpr(e, s)) {
            if (std::find(inNames_.begin(), inNames_.end(), n) == inNames_.end()) {
                inNames_.push_back(n);
                collect(*n, s, r, c, out, dynamic, always);
                inNames_.pop_back();
            }
        } else if (e.kind == Expr::Kind::Name && book.table(e.text)) {
            Expr whole;
            whole.kind = Expr::Kind::Struct;
            whole.text = e.text;
            if (areaOf(whole, s, r, c, a)) out.push_back(a);
        } else if (e.kind == Expr::Kind::Call && !e.text.empty()) {
            always = true;  // not calculated here, which each run reports
        }
    }
    if (e.kind == Expr::Kind::Call) {
        if (e.text == "INDIRECT" || e.text == "OFFSET") dynamic = true;
        if (isAlways(e.text)) always = true;
    }
    if (e.kind == Expr::Kind::Binary && e.op == Op::Range) {
        Area b;
        if (areaOf(*e.args[0], s, r, c, a) && areaOf(*e.args[1], s, r, c, b) && a.sheet == b.sheet) {
            out.push_back({a.sheet, std::min(a.r0, b.r0), std::min(a.c0, b.c0), std::max(a.r1, b.r1), std::max(a.c1, b.c1)});
            return;
        }
        dynamic = always = true;  // INDEX(..):INDEX(..) reads what neither side names
    }
    for (const auto& arg : e.args) collect(*arg, s, r, c, out, dynamic, always);
}

const Expr* Calc::nameExpr(const Expr& e, uint32_t s) const {
    const auto it = shared_.names.find(foldCase(e.text));
    if (it == shared_.names.end()) return nullptr;
    const int32_t on = e.onSheet ? sheetNamed(e.sheet) : static_cast<int32_t>(s);
    const DefinedName* found = nullptr;
    for (const DefinedName* d : it->second) {
        if (d->sheet == on) return d->expr.get();
        if (d->sheet < 0) found = d;
    }
    return found ? found->expr.get() : nullptr;
}

Operand Calc::structured(const Expr& e, uint32_t s, uint32_t r, uint32_t c) const {
    const TableRef* t = nullptr;
    if (!e.text.empty()) {
        t = book.table(e.text);
    } else {
        for (const TableRef& k : book.tables)
            if (k.area.sheet == s && k.area.holds(r, c)) t = &k;
    }
    if (!t) return CellError::Ref;
    bool all = false, data = false, headers = false, totals = false, thisRow = false;
    std::vector<std::string> columns;  // none, one, or the first and the last
    const auto part = [&](std::string_view name) {
        const std::string low = foldCase(plainColumn(name));
        if (low == "#all") all = true;
        else if (low == "#data") data = true;
        else if (low == "#headers") headers = true;
        else if (low == "#totals") totals = true;
        else if (low == "#this row") thisRow = true;
        else columns.push_back(low);
    };
    std::string_view spec = e.columns;
    while (!spec.empty() && spec.front() == ' ') spec.remove_prefix(1);
    if (!spec.empty() && spec.front() == '@') {
        thisRow = true;
        spec.remove_prefix(1);
    }
    if (!spec.empty() && spec.front() == '[') {
        for (size_t i = 0; i < spec.size(); ++i) {
            if (spec[i] != '[') continue;
            size_t end = i + 1;
            while (end < spec.size() && spec[end] != ']') end += spec[end] == '\'' ? 2 : 1;
            part(spec.substr(i + 1, std::min(end, spec.size()) - i - 1));
            i = end;
        }
    } else if (!spec.empty()) {
        part(spec);
    }
    const uint32_t firstData = t->area.r0 + (t->header ? 1 : 0);
    const uint32_t afterData = t->area.r1 + 1 - (t->totals ? 1 : 0);
    Area a = t->area;
    if (thisRow) {
        if (r < firstData || r >= afterData) return CellError::Value;
        a.r0 = a.r1 = r;
    } else if (!all) {
        if (!data && !headers && !totals) data = true;
        if ((headers && !t->header) || (totals && !t->totals)) return CellError::Ref;
        a.r0 = headers ? t->area.r0 : data ? firstData : t->area.r1;
        a.r1 = totals ? t->area.r1 : data ? afterData - 1 : t->area.r0;
        if (a.r1 < a.r0) return CellError::Ref;  // no rows
    }
    if (!columns.empty()) {
        uint32_t found[2] = {};
        const std::string* ends[2] = {&columns.front(), &columns.back()};
        for (int k = 0; k < 2; ++k) {
            const auto it = std::find_if(t->columns.begin(), t->columns.end(),
                                         [&](const std::string& n) { return foldCase(n) == *ends[k]; });
            if (it == t->columns.end()) return CellError::Ref;
            found[k] = static_cast<uint32_t>(it - t->columns.begin());
        }
        a.c0 = t->area.c0 + std::min(found[0], found[1]);
        a.c1 = t->area.c0 + std::max(found[0], found[1]);
    }
    return a;
}

// ---- operands ------------------------------------------------------------------

Scalar Calc::cell(uint32_t s, uint32_t r, uint32_t c) {
    const Cell* at = book.sheets[s]->find(r, c);
    if (!at) return {};
    if (at->formula) {
        if (!refresh(s, at->formula)) return Scalar::number(0);
        at = book.sheets[s]->find(r, c);
        if (!at) return {};
    }
    if (at->kind == CellKind::String) return Scalar::text(book.text(at->str));
    return {at->kind, at->num, {}};
}

Scalar Calc::single(const Operand& o) {
    switch (o.kind) {
        case Kind::One: return o.one;
        case Kind::Missing: return {};
        case Kind::Function: return Scalar::error(CellError::Calc);
        case Kind::Many: return o.many->cells.empty() ? Scalar::error(CellError::Calc) : o.many->cells[0];
        case Kind::Refs: break;
    }
    if (o.refs.size() != 1) return Scalar::error(CellError::Value);
    const Area& a = o.refs[0];
    if (a.single()) return cell(a.sheet, a.r0, a.c0);
    if (a.c0 == a.c1 && row >= a.r0 && row <= a.r1) return cell(a.sheet, row, a.c0);
    if (a.r0 == a.r1 && col >= a.c0 && col <= a.c1) return cell(a.sheet, a.r0, col);
    return Scalar::error(CellError::Value);
}

Area Calc::clip(const Area& a) const {
    Area out = a;
    const auto& rows = book.sheets[a.sheet]->rows;
    const auto used = static_cast<uint32_t>(rows.size());
    out.r1 = std::max(a.r0, std::min(a.r1, used ? used - 1 : 0));
    if (a.c1 == kMaxCols - 1) {
        uint32_t last = a.c0;
        for (uint32_t r = a.r0; r <= out.r1 && r < used; ++r)
            if (!rows[r].cells.empty()) last = std::max<uint32_t>(last, rows[r].cells.back().col);
        out.c1 = last;
    }
    return out;
}

void Calc::shape(const Operand& o, uint32_t& rows, uint32_t& cols) const {
    rows = cols = 1;
    if (o.kind == Kind::Many) {
        rows = o.many->rows;
        cols = o.many->cols;
    } else if (o.kind == Kind::Refs && !o.refs.empty()) {
        rows = o.refs[0].r1 - o.refs[0].r0 + 1;
        cols = o.refs[0].c1 - o.refs[0].c0 + 1;
    }
}

bool Calc::wide(const Operand& o) const {
    uint32_t r, c;
    shape(o, r, c);
    return r != 1 || c != 1;
}

std::shared_ptr<const Grid> Calc::grid(const Operand& o) {
    if (o.kind == Kind::Many) return o.many;
    Grid g(1, 1);
    if (o.kind != Kind::Refs) {
        g.cells[0] = single(o);
    } else if (o.refs.size() != 1) {
        g.cells[0] = Scalar::error(CellError::Value);
    } else {
        const Area a = clip(o.refs[0]);
        const uint64_t rows = uint64_t{a.r1 - a.r0} + 1, cols = uint64_t{a.c1 - a.c0} + 1;
        if (rows * cols > kMaxGrid) {
            g.cells[0] = Scalar::error(CellError::Num);
        } else {
            g = Grid(static_cast<uint32_t>(rows), static_cast<uint32_t>(cols));
            each(Operand(a), [&](const Item& i) {
                g.at(i.row, i.col) = scalarOf(i);
                return true;
            });
        }
    }
    return std::make_shared<const Grid>(std::move(g));
}

Operand Calc::reference(std::string_view text) {
    std::string err;
    const auto e = parseFormula(text, err);
    if (!e || e->kind == Expr::Kind::Call) return CellError::Ref;
    Operand o = eval(*e, false);
    return o.kind == Kind::Refs ? o : Operand(CellError::Ref);
}

int64_t Calc::indexed(const Area& given, const Scalar& want) {
    const Area a = clip(given);
    const bool across = a.r0 == a.r1 && a.c0 != a.c1;
    std::shared_ptr<CalcIndex> at;
    {
        const std::lock_guard<std::mutex> hold(shared_.indexLock);
        std::shared_ptr<CalcIndex>& slot = shared_.index[{a.sheet, a.r0, a.c0, a.r1, a.c1}];
        if (!slot) slot = std::make_shared<CalcIndex>();
        at = slot;
    }
    const std::string key = indexKey(want.kind, want.num, want.str);
    const auto look = [&](const std::unordered_map<std::string, uint32_t>& places) {
        const auto found = places.find(key);
        return found == places.end() ? int64_t{-1} : int64_t{found->second};
    };
    // Alone, building it may come back here for the same range (a circle), so
    // the lock is not held while cells are read.
    std::unique_lock<std::mutex> hold(at->lock);
    if (at->ready) return look(at->places);
    if (alone_) hold.unlock();
    std::unordered_map<std::string, uint32_t> places;
    const size_t circles = circular.size();
    each(Operand(a), [&](const Item& i) {
        places.try_emplace(indexKey(i.kind, i.num, i.str), across ? i.col : i.row);
        return true;
    });
    const int64_t answer = look(places);
    if (alone_) hold.lock();
    if (!escaped && circles == circular.size()) {
        at->places = std::move(places);
        at->ready = true;
    }
    return answer;
}

// ---- evaluation ----------------------------------------------------------------

Operand Calc::eval(const Expr& e, bool arrays) {
    if (depth_ > (alone_ ? kMaxDepth : kMaxThreadDepth)) {
        if (!alone_) escaped = true;
        return CellError::Num;
    }
    struct Deeper {
        int& d;
        explicit Deeper(int& depth) : d(depth) { ++d; }
        ~Deeper() { --d; }
    } deeper(depth_);
    switch (e.kind) {
        case Expr::Kind::Number: return e.num;
        case Expr::Kind::Text: return Scalar::text(e.text);
        case Expr::Kind::Bool: return Scalar::boolean(e.num != 0);
        case Expr::Kind::Error:
            if (!e.text.empty()) kept_ = true;  // a name for something in another workbook
            return e.error;
        case Expr::Kind::Missing: {
            Operand o;
            o.kind = Kind::Missing;
            return o;
        }
        case Expr::Kind::Ref: {
            Area a;
            if (areaOf(e, sheet, row, col, a)) return a;
            Operand o;
            o.kind = Kind::Refs;
            return areasOf(e, o.refs) ? o : Operand(CellError::Ref);
        }
        case Expr::Kind::Struct: return structured(e, sheet, row, col);
        case Expr::Kind::Name: return named(e, arrays);
        case Expr::Kind::Unary: {
            const Operand v = eval(*e.args[0], arrays);
            if (e.op == Op::At) return single(v);
            if (e.op == Op::Add) return v;
            return combine(Op::Mul, v, -1.0, arrays);
        }
        case Expr::Kind::Percent: return combine(Op::Div, eval(*e.args[0], arrays), 100.0, arrays);
        case Expr::Kind::Binary: return binary(e, arrays);
        case Expr::Kind::Call: return isSpecial(e.text) ? special(e, arrays) : call(e, arrays);
        case Expr::Kind::Array: {
            const uint32_t cols = e.arrayCols;
            Grid g(static_cast<uint32_t>(e.args.size()) / cols, cols);
            for (size_t i = 0; i < e.args.size(); ++i) g.cells[i] = eval(*e.args[i], false).one;
            return g;
        }
    }
    return CellError::Value;
}

Operand Calc::named(const Expr& e, bool arrays) {
    if (!e.onSheet) {
        const std::string want = foldCase(e.text);
        for (size_t i = let_.size(); i-- > 0;)
            if (let_[i].first == want) return let_[i].second;
    }
    if (const Expr* n = nameExpr(e, sheet)) return eval(*n, arrays);
    if (book.table(e.text)) {
        Expr whole;
        whole.kind = Expr::Kind::Struct;
        whole.text = e.text;
        return structured(whole, sheet, row, col);
    }
    // A function by its name alone, where one is handed over.
    std::string up = e.text;
    for (char& c : up)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    if (const FunctionEntry* f = findFunction(up)) {
        auto fn = std::make_shared<Lambda>();
        fn->builtin = f;
        return std::shared_ptr<const Lambda>(std::move(fn));
    }
    return CellError::Name;
}

Operand Calc::combine(Op op, const Operand& a, const Operand& b, bool arrays) {
    if (!arrays || (!wide(a) && !wide(b))) return operate(op, single(a), single(b), book.date1904);
    const auto x = grid(a), y = grid(b);
    Grid g(std::max(x->rows, y->rows), std::max(x->cols, y->cols));
    for (uint32_t r = 0; r < g.rows; ++r)
        for (uint32_t c = 0; c < g.cols; ++c) g.at(r, c) = operate(op, spread(*x, r, c), spread(*y, r, c), book.date1904);
    return g;
}

Operand Calc::binary(const Expr& e, bool arrays) {
    if (e.op == Op::Range || e.op == Op::Meet || e.op == Op::Union) {
        const Operand a = eval(*e.args[0], arrays), b = eval(*e.args[1], arrays);
        if (a.isError()) return a;
        if (b.isError()) return b;
        if (a.kind != Kind::Refs || b.kind != Kind::Refs) return CellError::Value;
        if (e.op == Op::Union) {
            Operand o = a;
            o.refs.insert(o.refs.end(), b.refs.begin(), b.refs.end());
            return o;
        }
        const Area x = a.refs[0], y = b.refs[0];
        if (x.sheet != y.sheet) return CellError::Value;
        if (e.op == Op::Range)
            return Area{x.sheet, std::min(x.r0, y.r0), std::min(x.c0, y.c0), std::max(x.r1, y.r1), std::max(x.c1, y.c1)};
        const Area m{x.sheet, std::max(x.r0, y.r0), std::max(x.c0, y.c0), std::min(x.r1, y.r1), std::min(x.c1, y.c1)};
        if (m.r0 > m.r1 || m.c0 > m.c1) return CellError::Null;
        return m;
    }
    // a+b+c+... leans left; it is walked down once and worked out on the way up.
    std::vector<const Expr*> chain;
    const Expr* at = &e;
    while (at->kind == Expr::Kind::Binary && at->op != Op::Range && at->op != Op::Meet && at->op != Op::Union) {
        chain.push_back(at);
        at = at->args[0].get();
    }
    Operand v = eval(*at, arrays);
    while (!chain.empty()) {
        const Operand right = eval(*chain.back()->args[1], arrays);
        v = combine(chain.back()->op, v, right, arrays);
        chain.pop_back();
    }
    return v;
}

// The functions that work out only the arguments they turn out to need.
Operand Calc::special(const Expr& e, bool arrays) {
    const std::string& f = e.text;
    const size_t n = e.args.size();
    const auto truth = [&](const Scalar& s) { return toTruth(s, book.date1904); };
    const auto value = [&](size_t i) {  // an argument left out is 0
        Operand v = eval(*e.args[i], arrays);
        return v.missing() ? Operand(0.0) : v;
    };
    if (f == "IF") {
        if (n < 1 || n > 3) return CellError::Value;
        const Operand test = eval(*e.args[0], arrays);
        if (arrays && wide(test)) {
            const auto t = grid(test);
            const auto yes = grid(n > 1 ? value(1) : Operand(Scalar::boolean(true)));
            const auto no = grid(n > 2 ? value(2) : Operand(Scalar::boolean(false)));
            Grid g(std::max({t->rows, yes->rows, no->rows}), std::max({t->cols, yes->cols, no->cols}));
            for (uint32_t r = 0; r < g.rows; ++r)
                for (uint32_t c = 0; c < g.cols; ++c) {
                    const Scalar k = truth(spread(*t, r, c));
                    g.at(r, c) = k.isError() ? k : spread(k.num != 0 ? *yes : *no, r, c);
                }
            return g;
        }
        const Scalar k = truth(single(test));
        if (k.isError()) return k;
        if (k.num != 0) return n > 1 ? value(1) : Operand(Scalar::boolean(true));
        return n > 2 ? value(2) : Operand(Scalar::boolean(false));
    }
    if (f == "IFERROR" || f == "IFNA") {
        if (n != 2) return CellError::Value;
        const bool any = f == "IFERROR";
        const auto bad = [&](const Scalar& s) { return s.isError() && (any || s.why() == CellError::NA); };
        const Operand v = value(0);
        if (arrays && wide(v)) {
            const auto g = grid(v);
            if (std::none_of(g->cells.begin(), g->cells.end(), bad)) return v;
            const auto other = grid(value(1));
            Grid out = *g;
            for (uint32_t r = 0; r < out.rows; ++r)
                for (uint32_t c = 0; c < out.cols; ++c)
                    if (bad(out.at(r, c))) out.at(r, c) = spread(*other, r, c);
            return out;
        }
        const Scalar one = single(v);
        return bad(one) ? value(1) : Operand(one);
    }
    if (f == "IFS") {
        for (size_t i = 0; i + 1 < n; i += 2) {
            const Operand test = eval(*e.args[i], arrays);
            if (arrays && wide(test)) {  // item by item, as nested IFs
                const auto t = grid(test);
                Grid g(t->rows, t->cols);
                std::vector<std::shared_ptr<const Grid>> tests{t}, values;
                for (size_t k = i; k + 1 < n; k += 2) {
                    if (k > i) tests.push_back(grid(eval(*e.args[k], true)));
                    values.push_back(grid(eval(*e.args[k + 1], true)));
                }
                for (uint32_t r = 0; r < g.rows; ++r)
                    for (uint32_t c = 0; c < g.cols; ++c) {
                        Scalar& at = g.at(r, c) = Scalar::error(CellError::NA);
                        for (size_t k = 0; k < tests.size(); ++k) {
                            const Scalar b = truth(spread(*tests[k], r, c));
                            if (!b.isError() && b.num == 0) continue;
                            at = b.isError() ? b : spread(*values[k], r, c);
                            break;
                        }
                    }
                return g;
            }
            const Scalar k = truth(single(test));
            if (k.isError()) return k;
            if (k.num != 0) return value(i + 1);
        }
        return CellError::NA;
    }
    if (f == "SWITCH") {
        if (n < 3) return CellError::Value;
        const Operand over = eval(*e.args[0], arrays);
        if (arrays && wide(over)) {
            Grid g = *grid(over);
            std::vector<std::shared_ptr<const Grid>> all;
            for (size_t i = 1; i < n; ++i) all.push_back(grid(eval(*e.args[i], true)));
            for (uint32_t r = 0; r < g.rows; ++r)
                for (uint32_t c = 0; c < g.cols; ++c) {
                    Scalar& at = g.at(r, c);
                    if (at.isError()) continue;
                    size_t i = 0;
                    while (i + 1 < all.size() && compareScalars(at, spread(*all[i], r, c)) != 0) i += 2;
                    at = i + 1 < all.size() ? spread(*all[i + 1], r, c) : i < all.size() ? spread(*all[i], r, c) : Scalar::error(CellError::NA);
                }
            return g;
        }
        const Scalar v = single(over);
        if (v.isError()) return v;
        size_t i = 1;
        for (; i + 1 < n; i += 2) {
            const Scalar k = single(eval(*e.args[i], arrays));
            if (k.isError()) return k;
            if (compareScalars(v, k) == 0) return value(i + 1);
        }
        return i < n ? value(i) : Operand(CellError::NA);
    }
    if (f == "CHOOSE") {
        if (n < 2) return CellError::Value;
        const Operand which = eval(*e.args[0], arrays);
        if (arrays && which.kind == Kind::Many && wide(which)) {  // CHOOSE({1,2}, a, b): the ranges side by side
            const auto k = grid(which);
            std::vector<std::shared_ptr<const Grid>> all(n);
            uint32_t rows = k->rows, cols = k->cols;
            for (const Scalar& s : k->cells) {
                const double at = s.kind == CellKind::Number ? std::trunc(s.num) : 0;
                if (at < 1 || at >= static_cast<double>(n)) continue;
                auto& slot = all[static_cast<size_t>(at)];
                if (!slot) slot = grid(eval(*e.args[static_cast<size_t>(at)], true));
                rows = std::max(rows, slot->rows);
                cols = std::max(cols, slot->cols);
            }
            Grid g(rows, cols);
            for (uint32_t r = 0; r < rows; ++r)
                for (uint32_t c = 0; c < cols; ++c) {
                    const Scalar s = toNumber(spread(*k, r, c), book.date1904);
                    const double at = std::trunc(s.num);
                    g.at(r, c) = s.isError() ? s : at < 1 || at >= static_cast<double>(n) ? Scalar::error(CellError::Value) : spread(*all[static_cast<size_t>(at)], r, c);
                }
            return g;
        }
        const Scalar k = toNumber(single(which), book.date1904);
        if (k.isError()) return k;
        if (k.num < 1 || k.num >= static_cast<double>(n)) return CellError::Value;
        return value(static_cast<size_t>(k.num));
    }
    if (f == "ANCHORARRAY") {  // A1#: all that the formula in A1 fills
        if (n != 1) return CellError::Value;
        const Operand at = eval(*e.args[0], arrays);
        if (at.kind != Kind::Refs || at.refs.size() != 1) return CellError::Ref;
        const Area& a = at.refs[0];
        cell(a.sheet, a.r0, a.c0);
        const Cell* c = book.sheets[a.sheet]->find(a.r0, a.c0);
        if (!c || !c->formula) return CellError::Ref;
        const Formula& on = book.sheets[a.sheet]->formulas[c->formula - 1];
        if (on.row != a.r0 || on.col != a.c0 || !(on.spills || on.array)) return CellError::Ref;
        return on.area;
    }
    if (f == "ISOMITTED") {
        if (n != 1) return CellError::Value;
        return Scalar::boolean(eval(*e.args[0], arrays).missing());
    }
    if (f == "LAMBDA") {
        if (n < 1) return CellError::Value;
        auto fn = std::make_shared<Lambda>();
        for (size_t i = 0; i + 1 < n; ++i) {
            const Expr& p = *e.args[i];
            const bool optional = p.kind == Expr::Kind::Struct && p.text.empty();
            if (!optional && (p.kind != Expr::Kind::Name || p.onSheet)) return CellError::Value;
            if (!optional && fn->least == i) fn->least = i + 1;
            fn->params.push_back(foldCase(optional ? p.columns : p.text));
        }
        fn->body = e.args[n - 1];
        fn->scope = let_;
        return std::shared_ptr<const Lambda>(std::move(fn));
    }
    // LET
    if (n < 3 || n % 2 == 0) return CellError::Value;
    const size_t had = let_.size();
    for (size_t i = 0; i + 1 < n; i += 2) {
        if (e.args[i]->kind != Expr::Kind::Name) {
            let_.resize(had);
            return CellError::Name;
        }
        Operand v = eval(*e.args[i + 1], arrays);
        let_.emplace_back(foldCase(e.args[i]->text), std::move(v));
    }
    Operand v = eval(*e.args[n - 1], arrays);
    let_.resize(had);
    return v;
}

Operand Calc::invoke(const Lambda& f, std::span<const Operand> args) {
    if (f.builtin) {
        std::vector<Operand> list(args.begin(), args.end());
        return run(*f.builtin, list, true);
    }
    if (args.size() < f.least || args.size() > f.params.size()) return CellError::Value;
    std::vector<std::pair<std::string, Operand>> scope = f.scope;
    for (size_t i = 0; i < f.params.size(); ++i) {
        Operand v;
        if (i < args.size()) v = args[i];
        else v.kind = Kind::Missing;
        scope.emplace_back(f.params[i], std::move(v));
    }
    scope.swap(let_);
    Operand out = eval(*f.body, true);
    scope.swap(let_);
    return out;
}

Scalar Calc::invokeOne(const Lambda& f, std::span<const Operand> args) {
    const Operand v = invoke(f, args);
    if (v.kind == Kind::Function || wide(v)) return Scalar::error(CellError::Calc);
    const Scalar s = single(v);
    return s.kind == CellKind::Empty ? Scalar::number(0) : s;
}

Operand Calc::call(const Expr& e, bool arrays) {
    const FunctionEntry* f = e.text.empty() ? nullptr : findFunction(e.text);
    if (f) {
        const std::string_view params = f->info.params;
        std::vector<Operand> args(e.args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            const char p = params.empty() ? 's' : params[std::min(i, params.size() - 1)];
            args[i] = eval(*e.args[i], arrays || p == 'a');
        }
        return run(*f, args, arrays);
    }
    // Something LAMBDA made: called where it is, by a name, or by a name LET gave it.
    Operand callee;
    size_t first = 0;
    if (e.text.empty()) {
        callee = eval(*e.args[0], arrays);
        first = 1;
    } else {
        Expr name;
        name.kind = Expr::Kind::Name;
        name.text = e.text;
        callee = named(name, arrays);
        if (callee.isError() && callee.one.why() == CellError::Name) {
            unsupported.insert(e.text);
            kept_ = true;
            return callee;
        }
    }
    if (callee.isError()) return callee;
    if (callee.kind != Kind::Function) return CellError::Ref;
    std::vector<Operand> args;
    for (size_t i = first; i < e.args.size(); ++i) args.push_back(eval(*e.args[i], true));
    return invoke(*callee.lambda, args);
}

Operand Calc::run(const FunctionEntry& f, std::vector<Operand>& args, bool arrays) {
    const size_t n = args.size();
    if (n < f.info.least || (f.info.most != 255 && n > f.info.most)) return CellError::Value;
    const std::string_view params = f.info.params;
    const auto letter = [&](size_t i) { return params.empty() ? 's' : params[std::min(i, params.size() - 1)]; };
    uint32_t rows = 1, cols = 1;
    bool lift = false;
    for (size_t i = 0; i < n; ++i) {
        const char p = letter(i);
        if (p == 'a' || p == 'r' || args[i].missing()) continue;
        if (arrays && wide(args[i])) {
            args[i] = grid(args[i]);
            rows = std::max(rows, args[i].many->rows);
            cols = std::max(cols, args[i].many->cols);
            lift = true;
            continue;
        }
        args[i] = coerce(p, single(args[i]), book.date1904);
        if (args[i].one.isError() && p != 'e') return args[i];
    }
    if (!lift) return f.body(*this, args);
    Grid g(rows, cols);
    std::vector<Operand> one(n);
    for (uint32_t r = 0; r < rows; ++r)
        for (uint32_t c = 0; c < cols; ++c) {
            const Scalar* wrong = nullptr;
            for (size_t i = 0; i < n; ++i) {
                const char p = letter(i);
                if (p == 'a' || p == 'r' || args[i].kind != Kind::Many) {
                    one[i] = args[i];
                    continue;
                }
                one[i] = coerce(p, spread(*args[i].many, r, c), book.date1904);
                if (one[i].one.isError() && p != 'e' && !wrong) wrong = &one[i].one;
            }
            g.at(r, c) = wrong ? *wrong : single(f.body(*this, one));
        }
    return g;
}

}  // namespace bro::office
