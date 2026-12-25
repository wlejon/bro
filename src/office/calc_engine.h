#pragma once

// The order formulas are worked out in. An engine stays with its book: it knows
// what every formula reads and what the cells held when it last ran, so a run
// works out only what a change reaches, and it stops where a value comes out as
// it was. Formulas that do not need one another are shared between threads.

#include "office/calc.h"

#include <condition_variable>
#include <functional>
#include <thread>

namespace bro::office {

struct CalcOptions {
    double now = 0;             // the date and time as a serial
    bool all = false;           // every formula, whatever changed
    bool iterate = false;       // work circles out again and again, as Excel does when it is told to
    uint32_t iterations = 100;  // at most
    double change = 0.001;      // until no value moves by more
    unsigned threads = 0;       // 0: as many as there are processors
};

/// Threads that wait for work. `run` hands `f` the numbers 0 to `n` in pieces.
class CalcThreads {
public:
    explicit CalcThreads(unsigned count);
    ~CalcThreads();
    CalcThreads(const CalcThreads&) = delete;
    CalcThreads& operator=(const CalcThreads&) = delete;

    unsigned count() const { return static_cast<unsigned>(threads_.size()) + 1; }
    /// `f(thread, from, to)`, on this thread and the others, until all is done.
    void run(size_t n, size_t piece, const std::function<void(unsigned, size_t, size_t)>& f);

private:
    void work(unsigned id);
    void pieces(unsigned id);

    std::vector<std::thread> threads_;
    std::mutex lock_;
    std::condition_variable wake_, done_;
    const std::function<void(unsigned, size_t, size_t)>* job_ = nullptr;
    size_t size_ = 0, piece_ = 1, next_ = 0;
    unsigned busy_ = 0;
    uint64_t round_ = 0;
    bool stop_ = false;
};

/// Cells, by column a bit a row, with a bit for each 64 of those.
class CellSet {
public:
    void add(uint32_t sheet, uint32_t row, uint32_t col);
    void add(const Area& a, uint32_t rows);  // no further than row `rows`
    bool meets(const Area& a) const;
    bool empty() const { return sheets_.empty(); }
    void clear() { sheets_.clear(); }

private:
    struct Column {
        std::vector<uint64_t> bits, top;
    };
    std::vector<std::map<uint32_t, Column>> sheets_;
};

class CalcEngine {
public:
    CalcReport run(Book& book, const CalcOptions& options);
    /// How the value of a cell came to be. The book has been run and not changed since.
    Explained explain(Book& book, uint32_t s, uint32_t r, uint32_t c);
    /// Forgets the book: the next run works everything out.
    void reset();
    /// Formulas worked out by the last run.
    uint64_t worked() const { return worked_; }

    /// For Calc: works out a formula and what it needs, on this thread.
    bool ensure(Calc& calc, uint32_t s, uint32_t formula);

private:
    struct Node {
        uint32_t sheet = 0, formula = 0;
        uint32_t needsFrom = 0, needsTo = 0;  // in needs_
        uint32_t level = 0;
        bool circle = false;   // it may need its own value
        bool dynamic = false;  // what it reads is known only when it is worked out
        bool always = false;
        bool fresh = false;    // never worked out, or its text changed
        bool several = false;  // it fills several cells, or may
    };
    struct Place {
        uint32_t row, node;
    };
    struct Seen {
        uint64_t value;
        uint32_t col;
    };
    struct SeenFormula {
        uint64_t text;
        uint32_t row, col;
        Area area;
        bool live, array;
    };
    struct Need {  // a place in a node's needs
        uint32_t need = 0, col = 0;
        size_t at = 0;
        bool begun = false;
    };

    void look(Book& book, bool all);   // what changed since the last run
    void remember(const Book& book);
    void build(Book& book);            // nodes, needs, places
    void order();                      // levels, circles
    void round(Book& book, const CalcOptions& options);
    void circle(Calc& calc, std::span<const uint32_t> nodes, const CalcOptions& options);
    bool due(const Node& n) const;
    /// The next formula in a node's needs; false after the last.
    bool nextNeed(const Node& n, Need& at, uint32_t& node) const;
    void compute(Calc& calc, uint32_t node);
    void store(uint32_t node, const Operand& v, Calc& calc);
    bool put(Cell& cell, const Scalar& v);
    CalcThreads& threads(unsigned wanted);

    std::unique_ptr<CalcShared> shared_;
    std::unique_ptr<CalcThreads> threads_;
    std::vector<Node> nodes_;
    std::vector<Area> needs_;
    std::vector<std::vector<uint32_t>> nodeOf_;  // by sheet, by place in Sheet::formulas
    std::vector<std::vector<std::vector<Place>>> places_;  // by sheet, by column, down the rows
    std::vector<uint32_t> order_, levels_;  // nodes by level, and where each level begins

    CellSet changed_;
    CellSet spilled_;       // cells a formula newly fills or no longer does
    bool rebuild_ = true;
    bool all_ = true;
    std::vector<std::vector<std::vector<Seen>>> seen_;  // the cells that are no formula's, by sheet and row
    std::vector<std::vector<SeenFormula>> seenFormulas_;
    uint64_t seenNames_ = 0;
    uint64_t worked_ = 0;
    CalcReport report_;
};

/// A place in a workbook that looks like a mistake.
struct Finding {
    std::string kind;  // 'pattern', 'constant', 'text', 'empty', 'hidden', 'short', 'error'
    uint32_t sheet = 0;
    Area area;
    std::string message;
};
/// Looks a calculated book over (calc_audit.cpp).
std::vector<Finding> checkBook(const Book& book);

}  // namespace bro::office
