#pragma once

// Spreadsheet formulas: text to a tree, and text rewritten a token at a time
// (moved to another cell, a sheet renamed, the names a file spells differently).

#include "office/sheet_book.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::office {

struct Token {
    enum class Kind : uint8_t {
        End, Number, Text, Error, Ref, Name, Struct, Op, Open, Close, OpenArray, CloseArray, Comma, Semicolon, Bad,
    };
    enum class RefKind : uint8_t { Cell, Area, Columns, Rows };
    Kind kind = Kind::End;
    RefKind refKind = RefKind::Cell;
    size_t from = 0, to = 0;  // in the text
    bool spaced = false;      // there is a space before it
    double num = 0;
    std::string text;  // a text's contents, a name, an operator, a structured reference's brackets
    std::string sheet;  // a reference's or a name's, unquoted
    bool onSheet = false;
    bool external = false;  // in another workbook: [1]Rates!A1, which is not worked out
    size_t bodyFrom = 0;  // where a reference begins after its sheet
    // A reference's corners, and which of them a `$` holds in place.
    uint32_t r0 = 0, c0 = 0, r1 = 0, c1 = 0;
    bool absR0 = false, absC0 = false, absR1 = false, absC1 = false;
};

/// The tokens of a formula's text (without its '='), End last. A Bad token has
/// the reason as its text and is the last one before End.
std::vector<Token> formulaTokens(std::string_view text);

struct Expr {
    enum class Kind : uint8_t {
        Number, Text, Bool, Error, Missing, Ref, Name, Struct, Unary, Percent, Binary, Call, Array,
    };
    /// The binary operators, and '-', '+' and '@' as unary ones. Range is ':',
    /// Meet the space between two references, Join '&'.
    enum class Op : uint8_t { Add, Sub, Mul, Div, Pow, Join, Eq, Ne, Lt, Le, Gt, Ge, Range, Meet, Union, At };
    Kind kind = Kind::Missing;
    Op op = Op::Add;
    double num = 0;
    CellError error = CellError::Value;
    std::string text;   // a text, a name, a function (upper case), a table
    std::string sheet;  // a reference's or a name's
    bool onSheet = false;
    std::string columns;  // Struct: what is between the outer brackets
    Area area;            // Ref: its corners; the sheet is `sheet`'s, or the formula's own
    uint32_t arrayCols = 0;  // Array: `args` is its items by row
    std::vector<std::shared_ptr<const Expr>> args;
};

/// Null and `err` when the text is not a formula; `at`, when given, is then the
/// byte it stops being one at.
std::shared_ptr<const Expr> parseFormula(std::string_view text, std::string& err);
std::shared_ptr<const Expr> parseFormula(std::string_view text, std::string& err, size_t* at);

/// Whether a formula has to be worked out over whole ranges: it does arithmetic
/// on one, or its answer is several cells.
bool formulaNeedsArray(const Expr& e);

std::string moveFormula(std::string_view text, int64_t rows, int64_t cols);
/// Whether every sheet and table a formula names is the book's, and every other
/// workbook one it has a link to. One that is not makes Excel repair the file, so such a formula is written as its value.
bool formulaFits(const Book& book, std::string_view text);
/// References to sheet `from` name `to`, or become #REF! when `to` is empty.
std::string renameFormulaSheet(std::string_view text, std::string_view from, std::string_view to);
/// As a file has it: `_xlfn.` before the newer functions and `[@Col]` in full;
/// `table` is the one the formula's cell is in, if any.
std::string formulaToFile(std::string_view text, const TableRef* table);
std::string formulaFromFile(std::string_view text);
/// A sheet's name before a '!', quoted when it needs to be.
std::string quoteSheet(std::string_view name);

// ---- the functions (formula_functions.cpp) ---------------------------------------

/// How a function takes its arguments, one letter each, the last one again for
/// any more: n number, t text, b boolean, s any single value, e the same or an
/// error, r a range or array, a an array worked out over whole ranges.
struct FunctionInfo {
    const char* params;
    uint8_t least;
    uint8_t most;  // 255: any number
    bool manyCells;  // its answer is several cells
};
/// Null for a function that is not calculated. `name` is in upper case.
const FunctionInfo* functionInfo(std::string_view name);

}  // namespace bro::office
