#pragma once

// The workbook behind bro.sheet, shared by native_sheet_book.cpp, which has its
// cells, and native_sheet_edit.cpp, which has what is done to whole sheets and
// asked of them.

#include "bronze_host/native_office.h"
#include "office/calc_engine.h"
#include "office/sheet_book.h"
#include "office/sheet_edit.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

struct HostBook {
    office::Book book;
    office::CalcEngine engine;
    office::BookHistory history;
    std::vector<uint32_t> ids;  // sharedStrings.xml's items while a file is read
    std::unique_ptr<office::SheetWriter> writer;
    uint32_t dateStyle = 0, dateTimeStyle = 0;
};

HostBook& bookOf(Value self);
// Arguments: a sheet's place (the first one), a row, a column, four numbers of
// a range; each throws when it is out of range.
uint32_t sheetAt(const HostBook& b, std::span<const Value> a);
uint32_t rowAt(std::span<const Value> a, size_t i);
uint32_t colAt(std::span<const Value> a, size_t i);
office::Area areaAt(std::span<const Value> a, size_t i, uint32_t sheet);

/// A workbook's date and time as a number, from milliseconds.
double serialOfMs(double ms, bool date1904);
Value cellValue(const HostBook& b, const office::Cell* c);
Value scalarValue(const office::Scalar& s);

/// The methods of native_sheet_edit.cpp, onto the book's class, and its functions
/// onto `__bro_office`.
void decorateSheetEdits(ObjectBuilder& p);
void installSheetEdits(ObjectBuilder& office);

}  // namespace bro::bronze_host
