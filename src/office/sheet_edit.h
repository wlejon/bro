#pragma once

// Changes to a whole sheet at once: rows, columns and cells put in or taken out,
// with every formula and name of the book following; and a book's states, kept
// so that it can go back to them.

#include "office/sheet_book.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::office {

/// Rows (or columns) put in before `at` or taken out from there. Of the other
/// direction only `from` to `to` are moved: all of it for whole rows or columns.
struct Shift {
    uint32_t sheet = 0;
    bool rows = true;
    bool insert = true;
    uint32_t at = 0, count = 1;
    uint32_t from = 0, to = kMaxCols - 1;

    uint32_t limit() const { return rows ? kMaxRows : kMaxCols; }
    bool whole() const { return from == 0 && to == (rows ? kMaxCols : kMaxRows) - 1; }
};

/// What becomes of the rows (or columns) `a` to `b`; false when none are left.
bool shiftSpan(const Shift& s, uint32_t& a, uint32_t& b);
/// A formula's text after it. `name` is the changed sheet's; `own` when the
/// formula is on it, so that references without a sheet are to it.
std::string shiftReferences(std::string_view text, const Shift& s, std::string_view name, bool own);
/// Why the cells cannot be moved so, or "".
std::string shiftProblem(const Book& book, const Shift& s);
/// Moves the cells, and every reference of the book's formulas and names. What
/// is put in looks like what is before it. shiftProblem has been asked.
void shiftCells(Book& book, const Shift& s);
/// References to a table that goes, or to some of its columns, become #REF!.
/// `columns` null: all of it.
void dropTableReferences(Book& book, std::string_view table, const std::vector<std::string>* columns);

/// The states a book was in. Those that follow each other share the rows and
/// formulas that are the same, wherever in the sheet they are.
class BookHistory {
public:
    /// Remembers the book as it is; answers the state's number.
    uint32_t mark(const Book& book);
    /// Makes the book what it was. False when there is no such state.
    bool rewind(Book& book, uint32_t mark);

private:
    struct RowHead {
        double height;
        uint32_t style, cells;
        uint8_t outline;
        bool styled, hidden, collapsed;
    };
    struct Rows {
        std::vector<RowHead> heads;
        std::vector<Cell> cells;
    };
    using Formulas = std::vector<Formula>;
    struct SheetState {
        std::string name;
        std::vector<std::shared_ptr<const Rows>> rows;
        std::vector<std::shared_ptr<const Formulas>> formulas;
        std::vector<uint32_t> colStyles;
    };
    struct State {
        std::vector<SheetState> sheets;
        std::vector<DefinedName> names;
        std::vector<TableRef> tables;
        bool date1904 = false;
    };

    std::shared_ptr<const Rows> keep(const Sheet& sheet, size_t from, size_t to, uint64_t hash);

    std::vector<State> states_;
    std::unordered_multimap<uint64_t, std::shared_ptr<const Rows>> kept_;
};

}  // namespace bro::office
