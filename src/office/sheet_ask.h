#pragma once

// Questions put to a calculated book that change nothing in it: formulas that
// are in no cell, and what conditional formats go by.

#include "office/calc_engine.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::office {

/// Works out formulas over a book whose cells have their values. The book is not
/// changed while one is in use.
class BookAsker {
public:
    /// `now` as in CalcOptions.
    BookAsker(Book& book, double now);

    /// `e` as if it stood in a cell: one value, or several as an array.
    Operand ask(const std::shared_ptr<const Expr>& e, uint32_t s, uint32_t r, uint32_t c);
    /// Whether it is a condition that holds there.
    bool holds(const std::shared_ptr<const Expr>& e, uint32_t s, uint32_t r, uint32_t c);
    /// Functions met that are not calculated.
    const std::unordered_set<std::string>& unsupported() const { return calc_->unsupported; }

private:
    CalcEngine none_;  // all is worked out already, so it is never asked
    CalcShared shared_;
    std::unique_ptr<Calc> calc_;
};

/// The numbers in `areas`, the smallest first.
std::vector<double> sortedNumbers(const Book& book, std::span<const Area> areas);
/// A cell's value as one text, equal for those that count as the same; "" when
/// it is empty.
std::string valueKey(const Book& book, const Cell* cell);
/// The keys that `areas` have more than once.
std::vector<std::string> repeatedKeys(const Book& book, std::span<const Area> areas);

/// Where in a formula's text (in bytes) it stops being one; `why` is "" when it
/// is one.
struct FormulaFault {
    std::string why;
    size_t at = 0;
};
FormulaFault formulaFault(std::string_view text);

}  // namespace bro::office
