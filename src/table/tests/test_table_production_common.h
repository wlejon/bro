#pragma once

#include "brass/target/host_cpu.hpp"
#include "table/query_eval.h"
#include "table/query_exec.h"
#include "table/query_ir.h"
#include "table/query_jit.h"
#include "table/table.h"
#include "table/table_io.h"
#include "table/table_reactive.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "CHECK FAILED [" << __FILE__ << ":" << __LINE__ << "]: " \
                      << #cond << "\n";                                          \
            std::abort();                                                        \
        }                                                                        \
    } while (0)

namespace bro::table::prod_test {

inline void addRow(Table& t, std::initializer_list<ScalarValue> vals) {
    std::vector<ScalarValue> row(vals);
    t.appendRow(row);
}

inline bool scalarEqualApprox(const ScalarValue& a, const ScalarValue& b) {
    if (a.isNull != b.isNull) return false;
    if (a.isNull) return true;
    if (colTypeIsFloat(a.type) || colTypeIsFloat(b.type)) {
        const double da = colTypeIsFloat(a.type) ? a.f64
                          : (colTypeIsUnsignedInt(a.type) ? static_cast<double>(a.u64)
                                                          : static_cast<double>(a.i64));
        const double db = colTypeIsFloat(b.type) ? b.f64
                          : (colTypeIsUnsignedInt(b.type) ? static_cast<double>(b.u64)
                                                          : static_cast<double>(b.i64));
        if (std::isnan(da) && std::isnan(db)) return true;
        const double diff = std::fabs(da - db);
        return diff <= 1e-4 * std::max(1.0, std::max(std::fabs(da), std::fabs(db)));
    }
    return compareScalar(a, b) == 0;
}

inline void expectTablesEqual(const Table& a, const Table& b) {
    CHECK(a.columnCount() == b.columnCount());
    CHECK(a.rowCount() == b.rowCount());
    for (size_t c = 0; c < a.columnCount(); ++c) {
        CHECK(a.schema().columns[c].name == b.schema().columns[c].name);
        CHECK(a.schema().columns[c].type == b.schema().columns[c].type);
    }
    for (size_t r = 0; r < a.rowCount(); ++r) {
        RowLoc la{}, lb{};
        CHECK(a.resolveAliveRow(r, la));
        CHECK(b.resolveAliveRow(r, lb));
        for (size_t c = 0; c < a.columnCount(); ++c) {
            CHECK(scalarEqualApprox(a.getCell(la, c), b.getCell(lb, c)));
        }
    }
}

inline std::vector<std::vector<ScalarValue>> collectRowsSorted(const Table& t) {
    std::vector<std::vector<ScalarValue>> rows;
    rows.reserve(t.rowCount());
    for (size_t r = 0; r < t.rowCount(); ++r) {
        RowLoc loc{};
        CHECK(t.resolveAliveRow(r, loc));
        std::vector<ScalarValue> row;
        for (size_t c = 0; c < t.columnCount(); ++c) row.push_back(t.getCell(loc, c));
        rows.push_back(std::move(row));
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        for (size_t c = 0; c < a.size(); ++c) {
            int cmp = compareScalar(a[c], b[c]);
            if (cmp != 0) return cmp < 0;
        }
        return false;
    });
    return rows;
}

inline void expectTablesMultisetEqual(const Table& a, const Table& b) {
    CHECK(a.columnCount() == b.columnCount());
    CHECK(a.rowCount() == b.rowCount());
    auto ra = collectRowsSorted(a);
    auto rb = collectRowsSorted(b);
    CHECK(ra.size() == rb.size());
    for (size_t i = 0; i < ra.size(); ++i) {
        for (size_t c = 0; c < ra[i].size(); ++c) {
            CHECK(scalarEqualApprox(ra[i][c], rb[i][c]));
        }
    }
}

void testExplainQuery();
void testRangeIndexSelectivityCosting();
void testBrotableV4CompressedIndexes();

}  // namespace bro::table::prod_test
