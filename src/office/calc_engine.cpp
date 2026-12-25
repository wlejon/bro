#include "office/calc_engine.h"

#include <algorithm>
#include <cstring>

namespace bro::office {

namespace {

constexpr size_t kMaxNoted = 100;
constexpr uint32_t kNone = UINT32_MAX;
constexpr size_t kWorthThreads = 256;  // formulas in a level

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 32);
}
uint64_t hashText(std::string_view s) { return mix(s.size(), std::hash<std::string_view>{}(s)); }

uint64_t valueOf(const Cell& c) {
    uint64_t bits = 0;
    if (c.kind == CellKind::String) bits = c.str;
    else std::memcpy(&bits, &c.num, sizeof bits);
    return mix(static_cast<uint64_t>(c.kind) + 1, bits);
}

struct AreaHash {
    size_t operator()(const Area& a) const {
        return static_cast<size_t>(mix(mix(mix(a.sheet, a.r0), (uint64_t{a.c0} << 32) | a.c1), a.r1));
    }
};

}  // namespace

// ---- threads -------------------------------------------------------------------

CalcThreads::CalcThreads(unsigned count) {
    for (unsigned i = 1; i < count; ++i) threads_.emplace_back([this, i] { work(i); });
}

CalcThreads::~CalcThreads() {
    {
        const std::lock_guard<std::mutex> hold(lock_);
        stop_ = true;
    }
    wake_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void CalcThreads::pieces(unsigned id) {
    for (;;) {
        size_t from, to;
        {
            const std::lock_guard<std::mutex> hold(lock_);
            if (next_ >= size_) return;
            from = next_;
            to = next_ = std::min(size_, next_ + piece_);
        }
        (*job_)(id, from, to);
    }
}

void CalcThreads::work(unsigned id) {
    uint64_t seen = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> hold(lock_);
            wake_.wait(hold, [&] { return stop_ || round_ != seen; });
            if (stop_) return;
            seen = round_;
        }
        pieces(id);
        const std::lock_guard<std::mutex> hold(lock_);
        if (--busy_ == 0) done_.notify_one();
    }
}

void CalcThreads::run(size_t n, size_t piece, const std::function<void(unsigned, size_t, size_t)>& f) {
    if (threads_.empty() || n <= piece) {
        if (n) f(0, 0, n);
        return;
    }
    {
        const std::lock_guard<std::mutex> hold(lock_);
        job_ = &f;
        size_ = n;
        piece_ = piece;
        next_ = 0;
        busy_ = static_cast<unsigned>(threads_.size());
        ++round_;
    }
    wake_.notify_all();
    pieces(0);
    std::unique_lock<std::mutex> hold(lock_);
    done_.wait(hold, [&] { return busy_ == 0; });
    job_ = nullptr;
}

CalcThreads& CalcEngine::threads(unsigned wanted) {
    const unsigned n = std::clamp(wanted ? wanted : std::thread::hardware_concurrency(), 1u, 32u);
    if (!threads_ || threads_->count() != n) threads_ = std::make_unique<CalcThreads>(n);
    return *threads_;
}

// ---- cells that changed ----------------------------------------------------------

void CellSet::add(uint32_t sheet, uint32_t row, uint32_t col) {
    if (sheet >= sheets_.size()) sheets_.resize(size_t{sheet} + 1);
    Column& c = sheets_[sheet][col];
    const size_t word = row >> 6, block = word >> 6;
    if (word >= c.bits.size()) c.bits.resize(word + 1);
    if (block >= c.top.size()) c.top.resize(block + 1);
    c.bits[word] |= uint64_t{1} << (row & 63);
    c.top[block] |= uint64_t{1} << (word & 63);
}

void CellSet::add(const Area& a, uint32_t rows) {
    for (uint32_t c = a.c0; c <= a.c1; ++c)
        for (uint32_t r = a.r0; r <= a.r1 && r < rows; ++r) add(a.sheet, r, c);
}

bool CellSet::meets(const Area& a) const {
    if (a.sheet >= sheets_.size()) return false;
    const auto& columns = sheets_[a.sheet];
    for (auto it = columns.lower_bound(a.c0); it != columns.end() && it->first <= a.c1; ++it) {
        const Column& c = it->second;
        const size_t first = a.r0 >> 6, last = std::min<size_t>(a.r1 >> 6, c.bits.size() - 1);
        for (size_t w = first; w <= last && w < c.bits.size();) {
            if ((w & 63) == 0 && c.top[w >> 6] == 0) {
                w += 64;
                continue;
            }
            uint64_t bits = c.bits[w];
            if (w == first) bits &= ~uint64_t{0} << (a.r0 & 63);
            if (w == (a.r1 >> 6) && (a.r1 & 63) != 63) bits &= (uint64_t{1} << ((a.r1 & 63) + 1)) - 1;
            if (bits) return true;
            ++w;
        }
    }
    return false;
}

// ---- what changed since the last run -----------------------------------------------

void CalcEngine::reset() {
    shared_.reset();
    nodes_.clear();
    seen_.clear();
    seenFormulas_.clear();
    rebuild_ = all_ = true;
}

void CalcEngine::look(Book& book, bool all) {
    changed_.clear();
    uint64_t names = mix(book.sheets.size(), book.date1904 ? 1 : 0);
    for (const auto& s : book.sheets) names = mix(names, hashText(s->name));
    for (const DefinedName& n : book.names)
        names = mix(mix(mix(names, hashText(n.name)), hashText(n.text)), static_cast<uint64_t>(int64_t{n.sheet}));
    for (const TableRef& t : book.tables) {
        names = mix(mix(names, hashText(t.name)), AreaHash{}(t.area) * 4 + (t.header ? 2 : 0) + (t.totals ? 1 : 0));
        for (const std::string& c : t.columns) names = mix(names, hashText(c));
    }
    if (!shared_ || &shared_->book != &book || names != seenNames_ || seen_.size() != book.sheets.size()) all = true;
    seenNames_ = names;
    all_ = all;
    rebuild_ = rebuild_ || all;
    // A name set again, or a formula rewritten, has yet to be parsed.
    for (const DefinedName& n : book.names) rebuild_ = rebuild_ || !n.expr;
    if (all) return;
    for (uint32_t s = 0; s < book.sheets.size(); ++s) {
        const Sheet& sheet = *book.sheets[s];
        // Formulas that came, went or read otherwise. One that went leaves a cell.
        const auto& was = seenFormulas_[s];
        for (size_t i = 0; i < std::max(was.size(), sheet.formulas.size()); ++i) {
            const Formula* f = i < sheet.formulas.size() ? &sheet.formulas[i] : nullptr;
            const SeenFormula* o = i < was.size() ? &was[i] : nullptr;
            const bool lives = f && f->live, lived = o && o->live;
            rebuild_ = rebuild_ || (lives && !f->expr && !f->broken);
            if (lives && lived && f->row == o->row && f->col == o->col && f->array == o->array && hashText(f->text) == o->text &&
                (f->spills || f->area == o->area))
                continue;
            if (!lives && !lived) continue;
            rebuild_ = true;
            if (lived) changed_.add({s, o->area.r0, o->area.c0, o->area.r1, o->area.c1}, kMaxRows);
            if (lives) changed_.add({s, f->area.r0, f->area.c0, f->area.r1, f->area.c1}, kMaxRows);
        }
        const auto& rows = seen_[s];
        static const std::vector<Seen> kNothing;
        static const std::vector<Cell> kNoCells;
        for (uint32_t r = 0; r < std::max(rows.size(), sheet.rows.size()); ++r) {
            const auto& old = r < rows.size() ? rows[r] : kNothing;
            const auto& cells = r < sheet.rows.size() ? sheet.rows[r].cells : kNoCells;
            size_t i = 0;
            for (const Cell& c : cells) {
                if (c.formula || c.kind == CellKind::Empty) continue;
                for (; i < old.size() && old[i].col < c.col; ++i) changed_.add(s, r, old[i].col);
                if (i < old.size() && old[i].col == c.col) {
                    if (old[i++].value != valueOf(c)) changed_.add(s, r, c.col);
                } else {
                    changed_.add(s, r, c.col);
                }
            }
            for (; i < old.size(); ++i) changed_.add(s, r, old[i].col);
        }
    }
}

void CalcEngine::remember(const Book& book) {
    seen_.resize(book.sheets.size());
    seenFormulas_.resize(book.sheets.size());
    for (uint32_t s = 0; s < book.sheets.size(); ++s) {
        const Sheet& sheet = *book.sheets[s];
        seen_[s].resize(sheet.rows.size());
        for (uint32_t r = 0; r < sheet.rows.size(); ++r) {
            auto& row = seen_[s][r];
            row.clear();
            for (const Cell& c : sheet.rows[r].cells)
                if (!c.formula && c.kind != CellKind::Empty) row.push_back({valueOf(c), c.col});
        }
        auto& list = seenFormulas_[s];
        list.clear();
        list.reserve(sheet.formulas.size());
        for (const Formula& f : sheet.formulas) list.push_back({hashText(f.text), f.row, f.col, f.area, f.live, f.array});
    }
}

// ---- what each formula reads ---------------------------------------------------------

void CalcEngine::build(Book& book) {
    if (!shared_ || &shared_->book != &book) shared_ = std::make_unique<CalcShared>(book, *this);
    CalcShared& sh = *shared_;
    sh.names.clear();
    sh.sheets.clear();
    for (uint32_t s = static_cast<uint32_t>(book.sheets.size()); s-- > 0;) sh.sheets[foldCase(book.sheets[s]->name)] = s;
    for (DefinedName& n : book.names) {
        if (!n.expr) {
            std::string err;
            n.expr = parseFormula(n.text, err);
            if (!n.expr) {
                auto bad = std::make_shared<Expr>();
                bad->kind = Expr::Kind::Error;
                bad->error = CellError::Name;
                // What a file has from another workbook stays.
                for (const Token& t : formulaTokens(n.text))
                    if (t.external) bad->text = n.text;
                n.expr = bad;
            }
        }
        sh.names[foldCase(n.name)].push_back(&n);
    }

    // Which formulas are as they were in the last run, by sheet and place.
    std::vector<std::vector<uint32_t>> had;
    had.swap(nodeOf_);
    const std::vector<Node> old = std::move(nodes_);
    nodes_.clear();
    needs_.clear();
    nodeOf_.resize(book.sheets.size());
    places_.assign(book.sheets.size(), {});
    for (uint32_t s = 0; s < book.sheets.size(); ++s) {
        Sheet& sheet = *book.sheets[s];
        nodeOf_[s].assign(sheet.formulas.size(), kNone);
        for (uint32_t i = 0; i < sheet.formulas.size(); ++i) {
            if (!sheet.formulas[i].live) continue;
            nodeOf_[s][i] = static_cast<uint32_t>(nodes_.size());
            Node n;
            n.sheet = s;
            n.formula = i + 1;
            const Formula& f = sheet.formulas[i];
            n.several = f.array || f.spills;
            const SeenFormula* was = !all_ && s < seenFormulas_.size() && i < seenFormulas_[s].size() ? &seenFormulas_[s][i] : nullptr;
            n.fresh = !was || !was->live || was->row != f.row || was->col != f.col || was->text != hashText(f.text) ||
                      (s < had.size() && i < had[s].size() && had[s][i] != kNone && old[had[s][i]].fresh);
            nodes_.push_back(n);
        }
        for (uint32_t r = 0; r < sheet.rows.size(); ++r)
            for (const Cell& c : sheet.rows[r].cells) {
                if (!c.formula || nodeOf_[s][c.formula - 1] == kNone) continue;
                if (c.col >= places_[s].size()) places_[s].resize(size_t{c.col} + 1);
                places_[s][c.col].push_back({r, nodeOf_[s][c.formula - 1]});
            }
    }

    // Parsing and collecting read only the formula itself and the names.
    CalcThreads& pool = *threads_;
    std::vector<std::vector<Area>> lists(pool.count());
    std::vector<uint8_t> by(nodes_.size());
    pool.run(nodes_.size(), 1024, [&](unsigned id, size_t from, size_t to) {
        Calc calc(sh, false);
        for (size_t i = from; i < to; ++i) {
            Node& n = nodes_[i];
            Formula& f = book.sheets[n.sheet]->formulas[n.formula - 1];
            if (!f.expr && !f.broken) {
                std::string err;
                f.expr = parseFormula(f.text, err);
                f.broken = !f.expr;
            }
            by[i] = static_cast<uint8_t>(id);
            n.needsFrom = static_cast<uint32_t>(lists[id].size());
            if (f.expr) calc.collect(*f.expr, n.sheet, f.row, f.col, lists[id], n.dynamic, n.always);
            else n.always = true;
            n.needsTo = static_cast<uint32_t>(lists[id].size());
        }
    });
    std::vector<uint32_t> base(lists.size());
    for (size_t i = 0; i < lists.size(); ++i) {
        base[i] = static_cast<uint32_t>(needs_.size());
        needs_.insert(needs_.end(), lists[i].begin(), lists[i].end());
    }
    for (size_t i = 0; i < nodes_.size(); ++i) {
        nodes_[i].needsFrom += base[by[i]];
        nodes_[i].needsTo += base[by[i]];
    }
    order();
    rebuild_ = false;
}

bool CalcEngine::nextNeed(const Node& n, Need& at, uint32_t& node) const {
    while (n.needsFrom + at.need < n.needsTo) {
        const Area& a = needs_[n.needsFrom + at.need];
        const auto& columns = places_[a.sheet];
        if (!at.begun) at.col = a.c0;
        for (; at.col <= a.c1 && at.col < columns.size(); ++at.col, at.begun = false) {
            const auto& down = columns[at.col];
            if (!at.begun) {
                at.at = static_cast<size_t>(std::lower_bound(down.begin(), down.end(), a.r0,
                                                             [](const Place& p, uint32_t r) { return p.row < r; }) - down.begin());
                at.begun = true;
            }
            if (at.at < down.size() && down[at.at].row <= a.r1) {
                node = down[at.at++].node;
                return true;
            }
        }
        ++at.need;
        at.begun = false;
    }
    return false;
}

// Tarjan's components with a stack of its own: a formula's level is one more
// than the highest it reads, and those that reach each other share one.
void CalcEngine::order() {
    struct Frame {
        uint32_t node;
        Need at;
        uint32_t child = kNone;
        uint32_t need = kNone;       // the range it is in, for `whole`
        uint32_t rangeLevel = 0;     // the highest level met in it, plus one
        bool rangeOpen = false;      // something in it is not settled
    };
    const size_t n = nodes_.size();
    std::vector<uint32_t> index(n, 0), low(n, 0);
    std::vector<uint8_t> open(n, 0);
    std::vector<uint32_t> waiting;
    std::vector<Frame> stack;
    std::unordered_map<Area, uint32_t, AreaHash> whole;  // ranges all of whose formulas are settled
    uint32_t counter = 0, highest = 0;
    const auto large = [](const Area& a) { return uint64_t{a.r1 - a.r0 + 1} * (a.c1 - a.c0 + 1) > 16; };

    for (uint32_t root = 0; root < n; ++root) {
        if (index[root]) continue;
        const auto enter = [&](uint32_t v) {
            index[v] = low[v] = ++counter;
            open[v] = 1;
            waiting.push_back(v);
            Frame f;
            f.node = v;
            stack.push_back(f);
        };
        enter(root);
        while (!stack.empty()) {
            Frame& f = stack.back();
            Node& v = nodes_[f.node];
            const auto met = [&](uint32_t w) {
                if (open[w]) {
                    low[f.node] = std::min(low[f.node], low[w]);
                    f.rangeOpen = true;
                } else {
                    v.level = std::max(v.level, nodes_[w].level + 1);
                    f.rangeLevel = std::max(f.rangeLevel, nodes_[w].level + 1);
                }
            };
            if (f.child != kNone) {
                met(f.child);
                f.child = kNone;
            }
            bool down = false;
            for (;;) {
                // Into the next range: one already gone through as a whole is passed over.
                if (f.need != f.at.need) {
                    if (f.need != kNone && !f.rangeOpen && large(needs_[v.needsFrom + f.need]))
                        whole.emplace(needs_[v.needsFrom + f.need], f.rangeLevel);
                    f.rangeLevel = 0;
                    f.rangeOpen = false;
                    while (v.needsFrom + f.at.need < v.needsTo && large(needs_[v.needsFrom + f.at.need])) {
                        const auto it = whole.find(needs_[v.needsFrom + f.at.need]);
                        if (it == whole.end()) break;
                        v.level = std::max(v.level, it->second);
                        ++f.at.need;
                        f.at.begun = false;
                    }
                    f.need = f.at.need;
                }
                if (v.needsFrom + f.at.need >= v.needsTo) break;
                // One range at a time, so what is met belongs to `need`.
                Node one = v;
                one.needsTo = v.needsFrom + f.at.need + 1;
                uint32_t w = kNone;
                if (!nextNeed(one, f.at, w)) continue;
                if (w == f.node) {
                    v.circle = true;
                    f.rangeOpen = true;
                } else if (!index[w]) {
                    f.child = w;
                    enter(w);  // `f` is no longer valid
                    down = true;
                    break;
                } else {
                    met(w);
                }
            }
            if (down) continue;
            const uint32_t at = stack.back().node;
            stack.pop_back();
            if (low[at] != index[at]) continue;
            // `at` and those above it in `waiting` need one another.
            size_t from = waiting.size();
            uint32_t level = 0;
            do level = std::max(level, nodes_[waiting[--from]].level);
            while (waiting[from] != at);
            const bool several = waiting.size() - from > 1;
            for (size_t i = from; i < waiting.size(); ++i) {
                Node& k = nodes_[waiting[i]];
                k.level = level;
                k.circle = k.circle || several;
                open[waiting[i]] = 0;
            }
            waiting.resize(from);
            highest = std::max(highest, level);
        }
    }
    levels_.assign(size_t{highest} + 2, 0);
    for (const Node& k : nodes_) ++levels_[k.level + 1];
    for (size_t i = 1; i < levels_.size(); ++i) levels_[i] += levels_[i - 1];
    order_.resize(n);
    std::vector<uint32_t> fill(levels_.begin(), levels_.end());
    for (uint32_t i = 0; i < n; ++i) order_[fill[nodes_[i].level]++] = i;
}

// ---- a run -------------------------------------------------------------------------

bool CalcEngine::due(const Node& n) const {
    if (all_ || n.fresh || n.always || n.circle) return true;
    for (uint32_t i = n.needsFrom; i < n.needsTo; ++i)
        if (changed_.meets(needs_[i])) return true;
    const Sheet& on = *shared_->book.sheets[n.sheet];
    const Formula& f = on.formulas[n.formula - 1];
    const Cell* c = on.find(f.row, f.col);
    // One given again has no value yet; and what stood in the way of the cells
    // of one that fills several may be gone.
    if (!c || c->kind == CellKind::Empty) return true;
    return n.several && c->kind == CellKind::Error && c->num == static_cast<double>(CellError::Spill);
}

bool CalcEngine::put(Cell& cell, const Scalar& v) {
    // =A1 of an empty cell is 0.
    const CellKind kind = v.kind == CellKind::Empty ? CellKind::Number : v.kind;
    const uint32_t str = kind == CellKind::String ? shared_->book.intern(v.str) : 0;
    const bool same = cell.kind == kind && (kind == CellKind::String ? cell.str == str : cell.num == v.num);
    cell.kind = kind;
    cell.num = v.num;
    if (kind == CellKind::String) cell.str = str;
    return !same;
}

void CalcEngine::store(uint32_t node, const Operand& v, Calc& calc) {
    const Node& n = nodes_[node];
    Sheet& on = *shared_->book.sheets[n.sheet];
    Formula& f = on.formulas[n.formula - 1];
    const auto write = [&](Cell& cell, uint32_t r, uint32_t c, const Scalar& s) {
        if (put(cell, s)) changed_.add(n.sheet, r, c);
    };
    if (!n.several) {
        write(on.at(f.row, f.col), f.row, f.col, calc.single(v));
        return;
    }
    const std::shared_ptr<const Grid> g = calc.grid(v);
    if (f.array) {
        for (uint32_t r = f.area.r0; r <= f.area.r1; ++r)
            for (uint32_t c = f.area.c0; c <= f.area.c1; ++c) {
                Cell& cell = on.at(r, c);
                if (cell.formula != n.formula) continue;
                const uint32_t y = g->rows == 1 ? 0 : r - f.area.r0, x = g->cols == 1 ? 0 : c - f.area.c0;
                write(cell, r, c, y < g->rows && x < g->cols ? g->at(y, x) : Scalar::error(CellError::NA));
            }
        return;
    }
    Area to{n.sheet, f.row, f.col, f.row, f.col};
    const bool none = g->rows == 0 || g->cols == 0;
    bool blocked = none || uint64_t{f.row} + g->rows > kMaxRows || uint64_t{f.col} + g->cols > kMaxCols;
    if (!blocked) {
        to.r1 = f.row + g->rows - 1;
        to.c1 = f.col + g->cols - 1;
        for (uint32_t r = to.r0; !blocked && r <= to.r1 && r < on.rows.size(); ++r)
            for (const Cell& cell : on.rows[r].cells)
                if (to.holds(r, cell.col) && cell.formula != n.formula && (cell.formula || cell.kind != CellKind::Empty)) blocked = true;
    }
    if (blocked) to = {n.sheet, f.row, f.col, f.row, f.col};
    if (!(to == f.area)) {
        spilled_.add(f.area, kMaxRows);
        spilled_.add(to, kMaxRows);
        for (uint32_t r = f.area.r0; r <= f.area.r1 && r < on.rows.size(); ++r)
            for (Cell& cell : on.rows[r].cells)
                if (cell.formula == n.formula && !to.holds(r, cell.col)) {
                    cell.formula = 0;
                    cell.kind = CellKind::Empty;
                }
        f.area = to;
    }
    if (blocked) {
        write(on.at(f.row, f.col), f.row, f.col, Scalar::error(none ? CellError::Calc : CellError::Spill));
        return;
    }
    for (uint32_t r = to.r0; r <= to.r1; ++r)
        for (uint32_t c = to.c0; c <= to.c1; ++c) {
            Cell& cell = on.at(r, c);
            cell.formula = n.formula;
            write(cell, r, c, g->at(r - to.r0, c - to.c0));
        }
}

void CalcEngine::compute(Calc& calc, uint32_t node) {
    Node& n = nodes_[node];
    Book& book = shared_->book;
    CalcState& state = shared_->state[n.sheet][n.formula - 1];
    state = CalcState::Running;
    ++worked_;
    Operand v;
    const Formula f = book.sheets[n.sheet]->formulas[n.formula - 1];  // a copy: the list may grow
    if (calc.work(n.sheet, f, v)) {
        store(node, v, calc);
    } else {
        if (report_.kept.size() < kMaxNoted) report_.kept.push_back(quoteSheet(book.sheets[n.sheet]->name) + "!" + cellName(f.row, f.col));
        Cell& cell = book.sheets[n.sheet]->at(f.row, f.col);
        if (cell.kind == CellKind::Empty && put(cell, Scalar::error(CellError::Name))) changed_.add(n.sheet, f.row, f.col);
    }
    n.fresh = false;
    state = CalcState::Done;
}

bool CalcEngine::ensure(Calc& calc, uint32_t s, uint32_t formula) {
    const uint32_t first = formula - 1 < nodeOf_[s].size() ? nodeOf_[s][formula - 1] : kNone;
    if (first == kNone) return true;
    const auto state = [&](uint32_t i) -> CalcState& { return shared_->state[nodes_[i].sheet][nodes_[i].formula - 1]; };
    if (state(first) == CalcState::Waiting) {
        compute(calc, first);
        return true;
    }
    std::vector<std::pair<uint32_t, Need>> stack;
    const auto push = [&](uint32_t i) {
        state(i) = CalcState::Waiting;
        stack.emplace_back(i, Need{});
    };
    push(first);
    while (!stack.empty()) {
        uint32_t next = kNone;
        bool found = false;
        while (nextNeed(nodes_[stack.back().first], stack.back().second, next))
            if (state(next) == CalcState::New) {
                found = true;
                break;
            }
        if (found) {
            push(next);
            continue;
        }
        const uint32_t i = stack.back().first;
        stack.pop_back();
        if (state(i) == CalcState::Waiting) compute(calc, i);
    }
    return true;
}

// Formulas that may need their own value. Worked out as they ask for each other;
// where one does meet itself it is 0, or, iterating, what it last was.
void CalcEngine::circle(Calc& calc, std::span<const uint32_t> nodes, const CalcOptions& options) {
    const auto state = [&](uint32_t i) -> CalcState& { return shared_->state[nodes_[i].sheet][nodes_[i].formula - 1]; };
    const size_t before = calc.circular.size();
    for (const uint32_t i : nodes)
        if (state(i) == CalcState::New) ensure(calc, nodes_[i].sheet, nodes_[i].formula);
    if (!options.iterate || calc.circular.size() == before) return;
    std::vector<double> last(nodes.size());
    const auto value = [&](uint32_t i) {
        const Formula& f = shared_->book.sheets[nodes_[i].sheet]->formulas[nodes_[i].formula - 1];
        const Cell* c = shared_->book.sheets[nodes_[i].sheet]->find(f.row, f.col);
        return c && c->kind == CellKind::Number ? c->num : 0.0;
    };
    for (size_t k = 0; k < nodes.size(); ++k) last[k] = value(nodes[k]);
    for (uint32_t round = 1; round < options.iterations; ++round) {
        shared_->index.clear();
        for (const uint32_t i : nodes) state(i) = CalcState::New;
        for (const uint32_t i : nodes)
            if (state(i) == CalcState::New) ensure(calc, nodes_[i].sheet, nodes_[i].formula);
        double most = 0;
        for (size_t k = 0; k < nodes.size(); ++k) {
            const double now = value(nodes[k]);
            most = std::max(most, std::fabs(now - last[k]));
            last[k] = now;
        }
        if (most < options.change) break;
    }
}

void CalcEngine::round(Book& book, const CalcOptions& options) {
    CalcShared& sh = *shared_;
    sh.index.clear();
    sh.state.assign(book.sheets.size(), {});
    for (size_t s = 0; s < book.sheets.size(); ++s) sh.state[s].assign(book.sheets[s]->formulas.size(), CalcState::New);
    CalcThreads& pool = *threads_;
    struct Worker {
        std::unique_ptr<Calc> calc;
        std::vector<std::pair<uint32_t, std::string>> texts;
        std::vector<uint32_t> later;     // to be done on one thread
        std::vector<uint32_t> changed;
        uint64_t worked = 0;
    };
    std::vector<Worker> workers(pool.count());
    for (Worker& w : workers) w.calc = std::make_unique<Calc>(sh, false);
    Calc alone(sh, true);
    std::vector<uint32_t> later, circles;

    for (size_t level = 0; level + 1 < levels_.size(); ++level) {
        const uint32_t from = levels_[level], count = levels_[level + 1] - from;
        // Numbers go straight into their cells, which nothing in this level
        // reads. Texts are shared by the whole book, so they wait.
        const auto some = [&](unsigned id, size_t a, size_t b) {
            Worker& w = workers[id];
            for (size_t k = a; k < b; ++k) {
                const uint32_t i = order_[from + k];
                Node& n = nodes_[i];
                CalcState& state = sh.state[n.sheet][n.formula - 1];
                if (state == CalcState::Done) continue;
                if (!due(n)) {
                    state = CalcState::Done;
                    continue;
                }
                if (n.circle || n.dynamic || n.several) {
                    w.later.push_back(i);
                    continue;
                }
                const Formula& f = book.sheets[n.sheet]->formulas[n.formula - 1];
                Cell* cell = const_cast<Cell*>(book.sheets[n.sheet]->find(f.row, f.col));
                Operand v;
                w.calc->escaped = false;
                const bool good = cell && w.calc->work(n.sheet, f, v);
                Scalar s;
                if (good) {
                    w.calc->sheet = n.sheet;
                    w.calc->row = f.row;
                    w.calc->col = f.col;
                    s = w.calc->single(v);
                }
                if (!good || w.calc->escaped) {
                    w.later.push_back(i);
                    continue;
                }
                ++w.worked;
                n.fresh = false;
                if (s.kind == CellKind::String) {
                    w.texts.emplace_back(i, std::move(s.str));
                    continue;
                }
                if (put(*cell, s)) w.changed.push_back(i);
                state = CalcState::Done;
            }
        };
        if (count >= kWorthThreads) pool.run(count, 64, some);
        else if (count) some(0, 0, count);

        later.clear();
        circles.clear();
        const auto cellOf = [&](uint32_t i) -> const Formula& { return book.sheets[nodes_[i].sheet]->formulas[nodes_[i].formula - 1]; };
        for (Worker& w : workers) {
            for (const uint32_t i : w.changed) changed_.add(nodes_[i].sheet, cellOf(i).row, cellOf(i).col);
            for (auto& [i, text] : w.texts) {
                const Formula& f = cellOf(i);
                if (put(book.sheets[nodes_[i].sheet]->at(f.row, f.col), Scalar::text(std::move(text)))) changed_.add(nodes_[i].sheet, f.row, f.col);
                sh.state[nodes_[i].sheet][nodes_[i].formula - 1] = CalcState::Done;
            }
            worked_ += w.worked;
            w.worked = 0;
            w.changed.clear();
            w.texts.clear();
            for (const uint32_t i : w.later) (nodes_[i].circle ? circles : later).push_back(i);
            w.later.clear();
        }
        std::sort(later.begin(), later.end());
        for (const uint32_t i : later)
            if (sh.state[nodes_[i].sheet][nodes_[i].formula - 1] == CalcState::New) ensure(alone, nodes_[i].sheet, nodes_[i].formula);
        if (!circles.empty()) {
            // All of a circle is due when one of it is: they are in one level,
            // and going over another circle that is not changes nothing in it.
            circles.clear();
            for (uint32_t k = 0; k < count; ++k)
                if (nodes_[order_[from + k]].circle) circles.push_back(order_[from + k]);
            for (const uint32_t i : circles) sh.state[nodes_[i].sheet][nodes_[i].formula - 1] = CalcState::New;
            std::sort(circles.begin(), circles.end());
            circle(alone, circles, options);
        }
    }
    for (Worker& w : workers) alone.unsupported.merge(w.calc->unsupported);
    for (const std::string& name : alone.unsupported)
        if (std::find(report_.unsupported.begin(), report_.unsupported.end(), name) == report_.unsupported.end()) report_.unsupported.push_back(name);
    for (const uint64_t id : alone.circular) {
        const Sheet& on = *book.sheets[id >> 32];
        const Formula& f = on.formulas[(id & 0xFFFFFFFFu) - 1];
        const std::string name = quoteSheet(on.name) + "!" + cellName(f.row, f.col);
        if (report_.circular.size() < kMaxNoted && std::find(report_.circular.begin(), report_.circular.end(), name) == report_.circular.end())
            report_.circular.push_back(name);
    }
}

CalcReport CalcEngine::run(Book& book, const CalcOptions& options) {
    report_ = {};
    worked_ = 0;
    threads(options.threads);
    look(book, options.all);
    // A result that fills other cells than before changes who reads whom, so
    // what it touched is worked out once more.
    for (int k = 0; k < 8; ++k) {
        if (rebuild_) build(book);
        shared_->now = options.now;
        shared_->iterate = options.iterate;
        spilled_.clear();
        round(book, options);
        all_ = false;
        remember(book);
        if (spilled_.empty()) break;
        changed_ = spilled_;
        rebuild_ = true;
    }
    std::sort(report_.unsupported.begin(), report_.unsupported.end());
    std::sort(report_.circular.begin(), report_.circular.end());
    for (const auto& s : book.sheets)
        for (const Formula& f : s->formulas) {
            if (!f.live) continue;
            ++report_.formulas;
            const Cell* c = s->find(f.row, f.col);
            if (c && c->kind == CellKind::Error) ++report_.errors;
        }
    return report_;
}

CalcReport calculate(Book& book, double nowSerial) {
    CalcOptions options;
    options.now = nowSerial;
    CalcEngine engine;
    return engine.run(book, options);
}

}  // namespace bro::office
