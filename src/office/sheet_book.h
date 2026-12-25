#pragma once

// A workbook's cells as bro.sheet keeps them: rows of cells in column order,
// texts shared across the book, formulas with their last value in the cell.
// Reading and writing the worksheet part's XML, CSV, and tables happens here;
// everything else about a workbook is js/office_sheet.js.

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::office {

struct Expr;  // formula.h

constexpr uint32_t kMaxRows = 1048576;
constexpr uint32_t kMaxCols = 16384;

enum class CellKind : uint8_t { Empty, Number, String, Bool, Error };
enum class CellError : uint8_t { Null, Div0, Value, Ref, Name, Num, NA, Spill, Calc };

const char* cellErrorText(CellError e);
bool parseCellError(std::string_view text, CellError& out);

struct Cell {
    double num = 0.0;      // the number, the boolean, or the CellError
    uint32_t str = 0;      // into Book's texts; of an error, the file's note of what it stands for (vm)
    uint32_t formula = 0;  // 1 + the index into Sheet::formulas; 0 for none
    uint32_t style = 0;    // into the book's cell formats
    uint16_t col = 0;
    CellKind kind = CellKind::Empty;
};

struct Row {
    std::vector<Cell> cells;  // by column
    double height = -1.0;     // in points; the default when negative
    uint32_t style = 0;
    uint8_t outline = 0;
    bool styled = false;
    bool hidden = false;
    bool collapsed = false;
};

struct Area {
    uint32_t sheet = 0;
    uint32_t r0 = 0, c0 = 0, r1 = 0, c1 = 0;
    bool single() const { return r0 == r1 && c0 == c1; }
    bool holds(uint32_t r, uint32_t c) const { return r >= r0 && r <= r1 && c >= c0 && c <= c1; }
    bool operator==(const Area&) const = default;
};

struct Formula {
    std::string text;  // without the '='; functions by the names people type
    std::shared_ptr<const Expr> expr;
    bool broken = false;    // it does not parse; its value is left as it is
    bool array = false;     // it fills `area` (the part's t="array")
    bool spills = false;    // `area` is the size its result had
    bool live = true;       // some cell still has it
    uint32_t row = 0, col = 0;
    Area area;
};

struct Sheet {
    std::string name;
    std::vector<Row> rows;
    std::vector<Formula> formulas;
    std::vector<uint32_t> colStyles;  // the format a new cell of a column starts with

    const Cell* find(uint32_t r, uint32_t c) const;
    Cell& at(uint32_t r, uint32_t c);  // made when there is none
    void erase(uint32_t r, uint32_t c);
    /// The cells that hold something; false when none do.
    bool used(Area& out) const;
};

struct DefinedName {
    std::string name;
    std::string text;
    int32_t sheet = -1;  // the only sheet it means something on, or -1
    std::shared_ptr<const Expr> expr;
};

struct TableRef {
    std::string name;
    Area area;  // header and totals rows included
    bool header = true;
    bool totals = false;
    std::vector<std::string> columns;
};

class Book {
public:
    std::vector<std::unique_ptr<Sheet>> sheets;
    std::vector<DefinedName> names;
    std::vector<TableRef> tables;
    std::vector<uint8_t> dateStyles;  // by cell format: 1 a date's, 2 a time's alone
    bool date1904 = false;
    uint32_t links = 0;  // the other workbooks formulas may name: [1] to [links]

    uint32_t intern(std::string_view text);
    /// A text some letters of which look different, or with a reading aid: `inner` is
    /// what its <si> holds. Never the id of the same text without them.
    uint32_t internRich(std::string_view text, std::string_view inner);
    const std::string* rich(uint32_t id) const {
        const auto it = rich_.find(id);
        return it == rich_.end() ? nullptr : &it->second;
    }
    const std::string& text(uint32_t id) const { return texts_[id]; }
    size_t textCount() const { return texts_.size(); }
    int32_t sheetIndex(std::string_view name) const;  // letters of either case
    const TableRef* table(std::string_view name) const;
    bool isDate(uint32_t style) const { return style < dateStyles.size() && dateStyles[style] != 0; }

    // Each clears the cell's formula, and any array formula that has it.
    void setNumber(uint32_t s, uint32_t r, uint32_t c, double v);
    void setText(uint32_t s, uint32_t r, uint32_t c, std::string_view v);
    void setBool(uint32_t s, uint32_t r, uint32_t c, bool v);
    void setError(uint32_t s, uint32_t r, uint32_t c, CellError v);
    void setEmpty(uint32_t s, uint32_t r, uint32_t c);  // the format stays
    /// "" or why the text is not a formula. `area` null: an ordinary formula,
    /// or, when it works on whole ranges, one that spills from its cell.
    std::string setFormula(uint32_t s, uint32_t r, uint32_t c, std::string_view text, const Area* area);
    void dropFormula(Sheet& sheet, Cell& cell);

private:
    Cell& fresh(uint32_t s, uint32_t r, uint32_t c);

    std::deque<std::string> texts_;
    std::unordered_map<std::string_view, uint32_t> textIds_;
    std::unordered_map<uint32_t, std::string> rich_;
    std::unordered_map<std::string_view, uint32_t> richIds_;  // by what rich_ has
};

/// Text compared the way sheet and table names are.
std::string foldCase(std::string_view s);
std::string columnName(uint32_t col);
/// "A1" or "$A$1"; false when `ref` is not a cell of a sheet.
bool parseCell(std::string_view ref, uint32_t& row, uint32_t& col);
/// "A1:B2", "A1", "A:C" or "2:5".
bool parseArea(std::string_view ref, Area& out);
std::string cellName(uint32_t row, uint32_t col);
std::string areaName(const Area& a);
void appendNumber(std::string& out, double v);
/// Days since the book's epoch for an ISO 8601 date, date and time, or time.
bool parseIsoDate(std::string_view text, bool date1904, double& serial);

// ---- parts ---------------------------------------------------------------------

/// sharedStrings.xml: the book's text for each of its items.
bool readSharedStrings(Book& book, std::string_view xml, std::vector<uint32_t>& ids, std::string& err);
/// A worksheet part: its cells into sheet `s`; `rest` is the part with nothing
/// left inside <sheetData>, for the module to read the remainder from.
bool readSheet(Book& book, uint32_t s, std::string_view xml, const std::vector<uint32_t>& ids, std::string& rest,
               std::string& err);

/// Writes a book's cells, numbering the texts it meets for one sharedStrings part.
class SheetWriter {
public:
    explicit SheetWriter(const Book& book) : book_(book) {}
    void sheetData(uint32_t s, std::string& out);
    std::string sharedStrings() const;
    size_t textCount() const { return order_.size(); }

    /// The cell metadata (from 1) that marks a formula which spills; 0 for none.
    uint32_t dynamic = 0;
    bool spilled = false;  // one was written with it

private:
    const Book& book_;
    std::vector<uint32_t> order_;  // the texts in the order met
    std::unordered_map<uint32_t, uint32_t> index_;
    uint64_t uses_ = 0;
};

// ---- CSV -----------------------------------------------------------------------

struct CsvOptions {
    char delimiter = 0;  // 0: the one the first lines use
    bool types = true;   // numbers, booleans and ISO dates become such cells
    uint32_t row = 0, col = 0;
    uint32_t dateStyle = 0, dateTimeStyle = 0;
    bool excelSafe = false;  // writing: text a spreadsheet would run is quoted with a '
};
bool readCsv(Book& book, uint32_t s, std::string_view text, const CsvOptions& options, std::string& err);
std::string writeCsv(const Book& book, uint32_t s, const Area& area, const CsvOptions& options);

// ---- calculation (calc_engine.cpp) -----------------------------------------------

struct CalcReport {
    uint64_t formulas = 0;
    uint64_t errors = 0;                   // formulas whose value is an error
    std::vector<std::string> unsupported;  // functions met that are not calculated
    std::vector<std::string> kept;         // cells that kept the value they had
    std::vector<std::string> circular;     // cells that need their own value
};
/// Every formula of the book, each once, what it needs before it.
CalcReport calculate(Book& book, double nowSerial);

// ---- number formats (number_format.cpp) ------------------------------------------

/// `v` as a cell with the number format `code` shows it.
std::string formatNumber(double v, std::string_view code, bool date1904);
std::string formatText(std::string_view text, std::string_view code);
/// 0, 1 for a format of dates, 2 for one of times alone.
int formatDateKind(std::string_view code);

struct DateParts {
    int year = 1900, month = 1, day = 1, hour = 0, minute = 0, second = 0, weekday = 0;  // 0 is Sunday
    double fraction = 0;  // of a second
};
/// A serial's date in the 1900 system, its 29 February 1900 included.
bool serialToDate(double serial, bool date1904, DateParts& out);
double dateToSerial(int64_t year, int64_t month, int64_t day, bool date1904);

}  // namespace bro::office
