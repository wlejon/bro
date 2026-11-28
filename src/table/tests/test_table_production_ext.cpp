#include "test_table_production_common.h"

namespace bro::table::prod_test {

void testExplainQuery() {
    Table tbl({{"id", ColType::I32}, {"score", ColType::F64}, {"x", ColType::F64}, {"y", ColType::F64}});
    for (int i = 0; i < 100; ++i) {
        addRow(tbl, {ScalarValue::makeI32(i), ScalarValue::makeF64(i * 1.5),
                     ScalarValue::makeF64(i * 1.0), ScalarValue::makeF64(i * 1.0)});
    }
    CHECK(tbl.createIndex("id"));
    CHECK(tbl.createRangeIndex("score"));
    CHECK(tbl.createSpatialIndex("pos", {2, 3}, 10.0));
    auto snap = tbl.snapshot();

    auto strat = [&](QueryPlan p, ExecOptions o = {}) -> QueryExplainResult {
        std::string err;
        CHECK(bindQueryPlan(p, *snap, err));
        return explainQuery(*snap, std::move(p), o);
    };

    {
        QueryPlan p;
        p.spatialFilter.kind = SpatialFilterSpec::Kind::Radius;
        p.spatialFilter.indexName = "pos";
        p.spatialFilter.radius = 5.0;
        auto ex = strat(p);
        CHECK(ex.strategy == "spatial_index" && ex.willUseSpatialIndex);
    }
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.bin(ExprOp::Eq, p.exprs.col("id"),
                                        p.exprs.lit(ScalarValue::makeI32(5))));
        auto ex = strat(p);
        CHECK(ex.strategy == "hash_index" && ex.willUseIndex && ex.indexColumn == "id");
    }
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.bin(ExprOp::Gt, p.exprs.col("score"),
                                        p.exprs.lit(ScalarValue::makeF64(20.0))));
        auto ex = strat(p);
        CHECK(ex.strategy == "range_index" && ex.willUseRangeIndex);
    }
    {
        QueryPlan p;
        p.orderBy.push_back(OrderByItem{p.exprs.col("score"), true});
        p.limit = 5;
        auto ex = strat(p);
        CHECK(ex.strategy == "range_topk" && ex.willUseRangeIndex);
    }
    {
        QueryPlan p;
        p.aggregates.push_back(AggSpec{AggSpec::Kind::Sum, "sx", p.exprs.col("x"), ColType::F64});
        auto ex = strat(p);
        CHECK(ex.strategy == "jit_agg" && ex.willUseJitAgg && ex.willUseSimd);
        CHECK(ex.simdWidth == (brass::host_has_avx2() ? 256 : 128));
    }
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.bin(ExprOp::Gt, p.exprs.col("x"),
                                        p.exprs.lit(ScalarValue::makeF64(10.0))));
        auto ex = strat(p);
        CHECK(ex.strategy == "jit_simd" && ex.willUseSimd);
        CHECK(ex.simdWidth == (brass::host_has_avx2() ? 256 : 128));
    }
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.un(ExprOp::IsNull, p.exprs.col("x")));
        ExecOptions noJit;
        noJit.useJit = false;
        auto ex = strat(p, noJit);
        CHECK(ex.strategy == "reference");
    }
}

void testRangeIndexSelectivityCosting() {
    Table tbl({{"id", ColType::I32}, {"score", ColType::F64}});
    constexpr int kRows = 10000;
    std::vector<int32_t> ids(kRows);
    std::vector<double> scores(kRows);
    for (int i = 0; i < kRows; ++i) {
        ids[i] = i;
        scores[i] = static_cast<double>(i);
    }
    const void* cols[2] = {ids.data(), scores.data()};
    tbl.appendTypedBatch(kRows, cols);
    CHECK(tbl.createRangeIndex("score"));
    auto snap = tbl.snapshot();

    // Broad predicate (~90% of rows): SIMD scan beats RangeIndex gather+dedup.
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.bin(ExprOp::Gt, p.exprs.col("score"),
                                        p.exprs.lit(ScalarValue::makeF64(1000.0))));
        p.selectItems.push_back(SelectItem{"id", p.exprs.col("id"), ColType::I32});
        std::string err;
        CHECK(bindQueryPlan(p, *snap, err));

        auto ex = explainQuery(*snap, p);
        CHECK(ex.ok && !ex.willUseRangeIndex && ex.willUseSimd && ex.strategy == "jit_simd");

        auto res = executeQuery(*snap, p);
        CHECK(res.ok && !res.usedRangeIndex && res.usedSimd && res.table->rowCount() == 8999);

        ExecOptions noIdx;
        noIdx.useIndexes = false;
        auto ref = executeQuery(*snap, p, noIdx);
        CHECK(ref.ok && ref.table->rowCount() == 8999);
    }

    // Narrow predicate (~1% of rows): RangeIndex wins.
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.bin(ExprOp::Gt, p.exprs.col("score"),
                                        p.exprs.lit(ScalarValue::makeF64(9900.0))));
        p.selectItems.push_back(SelectItem{"id", p.exprs.col("id"), ColType::I32});
        std::string err;
        CHECK(bindQueryPlan(p, *snap, err));

        auto ex = explainQuery(*snap, p);
        CHECK(ex.ok && ex.willUseRangeIndex && ex.strategy == "range_index");

        auto res = executeQuery(*snap, p);
        CHECK(res.ok && res.usedRangeIndex && res.table->rowCount() == 99);
    }

    // Empty predicate: RangeIndex answers immediately.
    {
        QueryPlan p;
        p.filters.push_back(p.exprs.bin(ExprOp::Gt, p.exprs.col("score"),
                                        p.exprs.lit(ScalarValue::makeF64(999999.0))));
        p.selectItems.push_back(SelectItem{"id", p.exprs.col("id"), ColType::I32});
        std::string err;
        CHECK(bindQueryPlan(p, *snap, err));

        auto res = executeQuery(*snap, p);
        CHECK(res.ok && res.usedRangeIndex && res.table->rowCount() == 0);
    }
    std::cout << "testRangeIndexSelectivityCosting OK\n";
}

void testBrotableV4CompressedIndexes() {
    Table tbl({
        {"id", ColType::I32},
        {"kind", ColType::Dict},
        {"x", ColType::F64},
        {"y", ColType::F64},
        {"note", ColType::String},
    });
    for (int i = 0; i < 500; ++i) {
        addRow(tbl, {
            ScalarValue::makeI32(i),
            ScalarValue::makeString((i & 1) ? "hero" : "npc"),
            (i % 10 == 0) ? ScalarValue::makeNull() : ScalarValue::makeF64(i * 1.0),
            ScalarValue::makeF64(i * 2.0),
            (i % 7 == 0) ? ScalarValue::makeNull() : ScalarValue::makeString("n" + std::to_string(i)),
        });
    }
    CHECK(tbl.createIndex("id"));
    CHECK(tbl.createRangeIndex("x"));
    CHECK(tbl.createRangeIndex("kind"));
    CHECK(tbl.createRangeIndex("note"));
    CHECK(tbl.createSpatialIndex("pos", {2, 3}, 8.0));

    SaveOptions opts;
    opts.compress = true;
    auto snap = tbl.snapshot();
    std::vector<uint8_t> bytes = serializeSnapshotBytes(*snap, opts);
    CHECK(bytes.size() > 80);
    CHECK(std::memcmp(bytes.data(), "BROTBL04", 8) == 0);

    const auto tmp = std::filesystem::temp_directory_path() / "bro_table_prod_v4.brotable";
    std::string err;
    CHECK(saveSnapshotToFile(*snap, tmp.string(), opts, &err));

    auto checkLoaded = [&](const std::shared_ptr<Table>& loaded) {
        CHECK(loaded != nullptr);
        CHECK(loaded->hasIndex(0));
        CHECK(loaded->hasRangeIndex(1));
        CHECK(loaded->hasRangeIndex(2));
        CHECK(loaded->hasRangeIndex(4));
        CHECK(loaded->hasSpatialIndex("pos"));
        expectTablesEqual(*loaded, tbl);

        auto s = loaded->snapshot();
        QueryPlan pq;
        pq.filters.push_back(pq.exprs.bin(ExprOp::Eq, pq.exprs.col("id"),
                                          pq.exprs.lit(ScalarValue::makeI32(42))));
        CHECK(bindQueryPlan(pq, *s, err));
        auto hr = executeQuery(*s, pq);
        CHECK(hr.ok && hr.usedIndex && hr.table->rowCount() == 1);

        QueryPlan rq;
        rq.filters.push_back(rq.exprs.bin(ExprOp::Ge, rq.exprs.col("x"),
                                          rq.exprs.lit(ScalarValue::makeF64(400.0))));
        rq.orderBy.push_back(OrderByItem{rq.exprs.col("x"), true});
        rq.limit = 5;
        CHECK(bindQueryPlan(rq, *s, err));
        auto rr = executeQuery(*s, rq);
        CHECK(rr.ok && rr.usedRangeIndex && rr.table->rowCount() == 5);

        QueryPlan spq;
        spq.spatialFilter.kind = SpatialFilterSpec::Kind::Radius;
        spq.spatialFilter.indexName = "pos";
        spq.spatialFilter.a[0] = 25.0;
        spq.spatialFilter.a[1] = 50.0;
        spq.spatialFilter.radius = 20.0;
        CHECK(bindQueryPlan(spq, *s, err));
        auto sr = executeQuery(*s, spq);
        CHECK(sr.ok && sr.usedSpatialIndex && sr.table->rowCount() > 0);
    };

    checkLoaded(deserializeTableBytes(bytes.data(), bytes.size(), &err));
    checkLoaded(loadTableFromFile(tmp.string(), &err));
    std::filesystem::remove(tmp);
    std::cout << "testBrotableV4CompressedIndexes OK\n";
}

}  // namespace bro::table::prod_test
