// Bidirectional Box3D dynamics <-> bro.table & TableTimeline time-travel bridges:
//   world.syncToTable(table, opts?)
//   world.syncFromTable(tableOrSnapshot, opts?)
//   world.scrubTimeline(timeline, tick, opts?)

#include "bronze_host/native_dynamics_internal.h"

#include <brotable/api.h>
#include <brotable/table.h>
#include <brotable/table_timeline.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::dynamics_detail {

namespace {

namespace ev = bronze::embed;
using ev::Value;
using namespace brotable;

struct DynamicsCols {
    int body = -1;
    int px = -1, py = -1, pz = -1;
    int qx = -1, qy = -1, qz = -1, qw = -1;
    int vx = -1, vy = -1, vz = -1;
    int wx = -1, wy = -1, wz = -1;
    int awake = -1;

    bool hasPos() const noexcept { return px >= 0 && py >= 0 && pz >= 0; }
    bool hasQuat() const noexcept { return qx >= 0 && qy >= 0 && qz >= 0 && qw >= 0; }
    bool hasLinVel() const noexcept { return vx >= 0 && vy >= 0 && vz >= 0; }
    bool hasAngVel() const noexcept { return wx >= 0 && wy >= 0 && wz >= 0; }
};

int findFirstCol(const Schema& s, std::initializer_list<const char*> names) {
    for (const char* n : names) {
        int idx = s.findColumn(n);
        if (idx >= 0) return idx;
    }
    return -1;
}

DynamicsCols resolveDynamicsCols(const Schema& s, Value opts) {
    DynamicsCols dc;
    if (ev::isObject(opts)) {
        Value bc = ev::getProperty(opts, "bodyCol");
        if (!ev::isUndefined(bc) && !ev::isNull(bc)) dc.body = brotable::api::resolveColumnArg(s, bc);
    }
    if (dc.body < 0) dc.body = findFirstCol(s, {"body", "bodyId", "id"});
    dc.px = findFirstCol(s, {"px", "x"});
    dc.py = findFirstCol(s, {"py", "y"});
    dc.pz = findFirstCol(s, {"pz", "z"});
    dc.qx = s.findColumn("qx");
    dc.qy = s.findColumn("qy");
    dc.qz = s.findColumn("qz");
    dc.qw = s.findColumn("qw");
    dc.vx = s.findColumn("vx");
    dc.vy = s.findColumn("vy");
    dc.vz = s.findColumn("vz");
    dc.wx = s.findColumn("wx");
    dc.wy = s.findColumn("wy");
    dc.wz = s.findColumn("wz");
    dc.awake = s.findColumn("awake");
    return dc;
}

inline int32_t readI32Cell(const ColumnChunk& col, uint32_t row) noexcept {
    switch (col.type()) {
        case ColType::I32: return col.as<int32_t>()[row];
        case ColType::U32: return static_cast<int32_t>(col.as<uint32_t>()[row]);
        case ColType::I64: return static_cast<int32_t>(col.as<int64_t>()[row]);
        case ColType::U64: return static_cast<int32_t>(col.as<uint64_t>()[row]);
        case ColType::F32: return static_cast<int32_t>(col.as<float>()[row]);
        case ColType::F64: return static_cast<int32_t>(col.as<double>()[row]);
        default: return -1;
    }
}

inline float readF32Cell(const ColumnChunk& col, uint32_t row, float fallback = 0.0f) noexcept {
    if (col.hasNulls() && col.isNull(row)) return fallback;
    switch (col.type()) {
        case ColType::F32: return col.as<float>()[row];
        case ColType::F64: return static_cast<float>(col.as<double>()[row]);
        case ColType::I32: return static_cast<float>(col.as<int32_t>()[row]);
        case ColType::U32: return static_cast<float>(col.as<uint32_t>()[row]);
        case ColType::I64: return static_cast<float>(col.as<int64_t>()[row]);
        case ColType::U64: return static_cast<float>(col.as<uint64_t>()[row]);
        case ColType::Bool: return col.as<uint8_t>()[row] ? 1.0f : 0.0f;
        default: return fallback;
    }
}

inline void writeF32Cell(ColumnChunk& col, uint32_t row, float v) noexcept {
    if (col.hasNulls()) col.setNull(row, false);
    switch (col.type()) {
        case ColType::F32: col.as<float>()[row] = v; break;
        case ColType::F64: col.as<double>()[row] = static_cast<double>(v); break;
        case ColType::I32: col.as<int32_t>()[row] = static_cast<int32_t>(std::llround(v)); break;
        case ColType::Bool: col.as<uint8_t>()[row] = (v != 0.0f) ? 1u : 0u; break;
        default: break;
    }
}

inline void writeBoolCell(ColumnChunk& col, uint32_t row, bool v) noexcept {
    if (col.hasNulls()) col.setNull(row, false);
    switch (col.type()) {
        case ColType::Bool: col.as<uint8_t>()[row] = v ? 1u : 0u; break;
        case ColType::I32: col.as<int32_t>()[row] = v ? 1 : 0; break;
        case ColType::F32: col.as<float>()[row] = v ? 1.0f : 0.0f; break;
        case ColType::F64: col.as<double>()[row] = v ? 1.0 : 0.0; break;
        default: break;
    }
}

int32_t syncWorldFromSnapshot(bro::dynamics::World& w, const TableSnapshot& snap,
                              const DynamicsCols& dc, bool wakeBodies, bool zeroVelWhenMissing) {
    if (dc.body < 0 || !dc.hasPos()) return 0;
    const bool hasQ = dc.hasQuat();
    const bool hasV = dc.hasLinVel();
    const bool hasW = dc.hasAngVel();
    int32_t restored = 0;

    for (const auto& fc : snap.chunks) {
        if (fc.aliveCount == 0) continue;
        const ColumnChunk& cBody = *fc.columns[dc.body];
        const ColumnChunk& cPx = *fc.columns[dc.px];
        const ColumnChunk& cPy = *fc.columns[dc.py];
        const ColumnChunk& cPz = *fc.columns[dc.pz];
        const ColumnChunk* cQx = hasQ ? fc.columns[dc.qx].get() : nullptr;
        const ColumnChunk* cQy = hasQ ? fc.columns[dc.qy].get() : nullptr;
        const ColumnChunk* cQz = hasQ ? fc.columns[dc.qz].get() : nullptr;
        const ColumnChunk* cQw = hasQ ? fc.columns[dc.qw].get() : nullptr;
        const ColumnChunk* cVx = hasV ? fc.columns[dc.vx].get() : nullptr;
        const ColumnChunk* cVy = hasV ? fc.columns[dc.vy].get() : nullptr;
        const ColumnChunk* cVz = hasV ? fc.columns[dc.vz].get() : nullptr;
        const ColumnChunk* cWx = hasW ? fc.columns[dc.wx].get() : nullptr;
        const ColumnChunk* cWy = hasW ? fc.columns[dc.wy].get() : nullptr;
        const ColumnChunk* cWz = hasW ? fc.columns[dc.wz].get() : nullptr;

        auto applyRow = [&](uint32_t r) {
            const int32_t bid = readI32Cell(cBody, r);
            if (bid < 0) return;
            const std::uint32_t raw = rawId(bid);
            if (!w.hasBody(raw)) return;

            bro::dynamics::Pose pose = hasQ ? bro::dynamics::Pose{} : w.pose(raw);
            pose.p[0] = readF32Cell(cPx, r, pose.p[0]);
            pose.p[1] = readF32Cell(cPy, r, pose.p[1]);
            pose.p[2] = readF32Cell(cPz, r, pose.p[2]);
            if (hasQ) {
                float qx = readF32Cell(*cQx, r, 0.0f);
                float qy = readF32Cell(*cQy, r, 0.0f);
                float qz = readF32Cell(*cQz, r, 0.0f);
                float qw = readF32Cell(*cQw, r, 1.0f);
                const float n2 = qx * qx + qy * qy + qz * qz + qw * qw;
                if (n2 > 1e-12f) {
                    const float inv = 1.0f / std::sqrt(n2);
                    pose.q[0] = qx * inv; pose.q[1] = qy * inv;
                    pose.q[2] = qz * inv; pose.q[3] = qw * inv;
                } else {
                    pose.q[0] = 0.0f; pose.q[1] = 0.0f; pose.q[2] = 0.0f; pose.q[3] = 1.0f;
                }
            }
            w.setPose(raw, pose);

            if (hasV || hasW || zeroVelWhenMissing) {
                float lin[3] = {0.0f, 0.0f, 0.0f};
                float ang[3] = {0.0f, 0.0f, 0.0f};
                if (!zeroVelWhenMissing && (!hasV || !hasW)) {
                    w.velocity(raw, lin, ang);
                }
                if (hasV) {
                    lin[0] = readF32Cell(*cVx, r, 0.0f);
                    lin[1] = readF32Cell(*cVy, r, 0.0f);
                    lin[2] = readF32Cell(*cVz, r, 0.0f);
                }
                if (hasW) {
                    ang[0] = readF32Cell(*cWx, r, 0.0f);
                    ang[1] = readF32Cell(*cWy, r, 0.0f);
                    ang[2] = readF32Cell(*cWz, r, 0.0f);
                }
                w.setVelocity(raw, lin, ang);
            }
            if (wakeBodies) w.wake(raw);
            ++restored;
        };

        if (fc.allAlive()) {
            for (uint32_t r = 0; r < fc.rowCount; ++r) applyRow(r);
        } else {
            const uint32_t nWords = (fc.rowCount + 63u) >> 6;
            for (uint32_t wIdx = 0; wIdx < nWords; ++wIdx) {
                uint64_t word = fc.aliveWords[wIdx];
                while (word != 0) {
                    const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                    word &= (word - 1ULL);
                    const uint32_t r = (wIdx << 6) + bit;
                    if (r < fc.rowCount) applyRow(r);
                }
            }
        }
    }
    return restored;
}

void copySnapshotDynamicColsIntoTable(Table& tbl, const TableSnapshot& snap, const DynamicsCols& dc) {
    if (tbl.chunkCount() != snap.chunks.size()) return;
    std::vector<size_t> cols;
    auto push = [&](int c) { if (c >= 0) cols.push_back(static_cast<size_t>(c)); };
    push(dc.px); push(dc.py); push(dc.pz);
    if (dc.hasQuat()) { push(dc.qx); push(dc.qy); push(dc.qz); push(dc.qw); }
    if (dc.hasLinVel()) { push(dc.vx); push(dc.vy); push(dc.vz); }
    if (dc.hasAngVel()) { push(dc.wx); push(dc.wy); push(dc.wz); }
    if (dc.awake >= 0) push(dc.awake);
    if (cols.empty()) return;

    for (size_t ci = 0; ci < snap.chunks.size(); ++ci) {
        if (tbl.chunk(ci).rowCount != snap.chunks[ci].rowCount) continue;
        tbl.ensureChunkUnique(ci);
        TableChunk& dstCh = tbl.chunkMut(ci);
        const auto& srcCh = snap.chunks[ci];
        for (size_t c : cols) {
            auto& dstCol = *dstCh.mutableColumn(c);
            const auto& srcCol = *srcCh.columns[c];
            for (uint32_t r = 0; r < srcCh.rowCount; ++r) {
                if (dstCh.isAlive(r) && srcCh.isAlive(r)) {
                    dstCol.copyRowFrom(r, srcCol, r);
                }
            }
        }
        tbl.markChunkDirty(ci);
    }
    for (size_t c : cols) tbl.notifyColumnUpdated(c);
}

}  // namespace

int32_t HostDynamicsWorld::syncToTable(Value tableVal, std::optional<Value> options) {
    auto* w = worldOf(worldId);
    if (!w) return 0;
    auto tbl = brotable::api::tableOf(tableVal);
    if (!tbl) {
        ev::throwTypeError("World.syncToTable: arg 0 must be a mutable bro.table.Table");
        return 0;
    }
    Value opts = options.value_or(ev::undefined());
    DynamicsCols dc = resolveDynamicsCols(tbl->schema(), opts);
    if (dc.body < 0 || !dc.hasPos()) {
        ev::throwTypeError("World.syncToTable: table must have 'body' and (px,py,pz)/(x,y,z) columns");
        return 0;
    }

    // Optional initial population when table is empty and opts.bodies is given.
    if (tbl->rowCount() == 0 && ev::isObject(opts)) {
        Value bv = ev::getProperty(opts, "bodies");
        std::vector<int32_t> bodies = readI32List(bv, "syncToTable");
        if (!bodies.empty()) {
            const size_t nCols = tbl->columnCount();
            std::vector<ScalarValue> row(nCols, ScalarValue::makeNull());
            for (size_t c = 0; c < nCols; ++c) {
                const ColType ct = tbl->schema().columns[c].type;
                if (ct == ColType::F32) row[c] = ScalarValue::makeF32(0.0f);
                else if (ct == ColType::F64) row[c] = ScalarValue::makeF64(0.0);
                else if (ct == ColType::I32) row[c] = ScalarValue::makeI32(0);
                else if (ct == ColType::U32) row[c] = ScalarValue::makeU32(0);
                else if (ct == ColType::I64) row[c] = ScalarValue::makeI64(0);
                else if (ct == ColType::U64) row[c] = ScalarValue::makeU64(0);
                else if (ct == ColType::Bool) row[c] = ScalarValue::makeBool(false);
            }
            for (int32_t bid : bodies) {
                row[static_cast<size_t>(dc.body)] = ScalarValue::makeI32(bid);
                if (dc.qw >= 0) row[static_cast<size_t>(dc.qw)] = ScalarValue::makeF32(1.0f);
                tbl->appendRow(row);
            }
        }
    }

    const bool hasQ = dc.hasQuat();
    const bool hasV = dc.hasLinVel();
    const bool hasW = dc.hasAngVel();
    const bool hasAwake = dc.awake >= 0;
    int32_t synced = 0;

    for (size_t ci = 0; ci < tbl->chunkCount(); ++ci) {
        if (tbl->chunk(ci).aliveCount == 0) continue;
        tbl->ensureChunkUnique(ci);
        TableChunk& ch = tbl->chunkMut(ci);
        const ColumnChunk& cBody = *ch.columns[dc.body];
        ColumnChunk& cPx = *ch.mutableColumn(dc.px);
        ColumnChunk& cPy = *ch.mutableColumn(dc.py);
        ColumnChunk& cPz = *ch.mutableColumn(dc.pz);
        ColumnChunk* cQx = hasQ ? ch.mutableColumn(dc.qx).get() : nullptr;
        ColumnChunk* cQy = hasQ ? ch.mutableColumn(dc.qy).get() : nullptr;
        ColumnChunk* cQz = hasQ ? ch.mutableColumn(dc.qz).get() : nullptr;
        ColumnChunk* cQw = hasQ ? ch.mutableColumn(dc.qw).get() : nullptr;
        ColumnChunk* cVx = hasV ? ch.mutableColumn(dc.vx).get() : nullptr;
        ColumnChunk* cVy = hasV ? ch.mutableColumn(dc.vy).get() : nullptr;
        ColumnChunk* cVz = hasV ? ch.mutableColumn(dc.vz).get() : nullptr;
        ColumnChunk* cWx = hasW ? ch.mutableColumn(dc.wx).get() : nullptr;
        ColumnChunk* cWy = hasW ? ch.mutableColumn(dc.wy).get() : nullptr;
        ColumnChunk* cWz = hasW ? ch.mutableColumn(dc.wz).get() : nullptr;
        ColumnChunk* cAw = hasAwake ? ch.mutableColumn(dc.awake).get() : nullptr;

        auto syncRow = [&](uint32_t r) {
            const int32_t bid = readI32Cell(cBody, r);
            if (bid < 0) return;
            const std::uint32_t raw = rawId(bid);
            if (!w->hasBody(raw)) return;

            const bro::dynamics::Pose pose = w->pose(raw);
            writeF32Cell(cPx, r, pose.p[0]);
            writeF32Cell(cPy, r, pose.p[1]);
            writeF32Cell(cPz, r, pose.p[2]);
            if (hasQ) {
                writeF32Cell(*cQx, r, pose.q[0]);
                writeF32Cell(*cQy, r, pose.q[1]);
                writeF32Cell(*cQz, r, pose.q[2]);
                writeF32Cell(*cQw, r, pose.q[3]);
            }
            if (hasV || hasW) {
                float lin[3], ang[3];
                w->velocity(raw, lin, ang);
                if (hasV) {
                    writeF32Cell(*cVx, r, lin[0]);
                    writeF32Cell(*cVy, r, lin[1]);
                    writeF32Cell(*cVz, r, lin[2]);
                }
                if (hasW) {
                    writeF32Cell(*cWx, r, ang[0]);
                    writeF32Cell(*cWy, r, ang[1]);
                    writeF32Cell(*cWz, r, ang[2]);
                }
            }
            if (hasAwake) writeBoolCell(*cAw, r, w->isAwake(raw));
            ++synced;
        };

        if (ch.allAlive()) {
            for (uint32_t r = 0; r < ch.rowCount; ++r) syncRow(r);
        } else {
            const uint32_t nWords = (ch.rowCount + 63u) >> 6;
            for (uint32_t wIdx = 0; wIdx < nWords; ++wIdx) {
                uint64_t word = ch.aliveWords[wIdx];
                while (word != 0) {
                    const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                    word &= (word - 1ULL);
                    const uint32_t r = (wIdx << 6) + bit;
                    if (r < ch.rowCount) syncRow(r);
                }
            }
        }
        tbl->markChunkDirty(ci);
    }

    if (synced > 0) {
        tbl->notifyColumnUpdated(static_cast<size_t>(dc.px));
        tbl->notifyColumnUpdated(static_cast<size_t>(dc.py));
        tbl->notifyColumnUpdated(static_cast<size_t>(dc.pz));
        if (hasQ) {
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.qx));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.qy));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.qz));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.qw));
        }
        if (hasV) {
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.vx));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.vy));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.vz));
        }
        if (hasW) {
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.wx));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.wy));
            tbl->notifyColumnUpdated(static_cast<size_t>(dc.wz));
        }
        if (hasAwake) tbl->notifyColumnUpdated(static_cast<size_t>(dc.awake));
    }
    return synced;
}

int32_t HostDynamicsWorld::syncFromTable(Value tableOrSnapVal, std::optional<Value> options) {
    auto* w = worldOf(worldId);
    if (!w) return 0;
    auto snap = brotable::api::snapshotOrTableOf(tableOrSnapVal);
    if (!snap) {
        ev::throwTypeError("World.syncFromTable: arg 0 must be a Table or TableSnapshot");
        return 0;
    }
    Value opts = options.value_or(ev::undefined());
    DynamicsCols dc = resolveDynamicsCols(snap->schema, opts);
    if (dc.body < 0 || !dc.hasPos()) {
        ev::throwTypeError("World.syncFromTable: table must have 'body' and (px,py,pz)/(x,y,z) columns");
        return 0;
    }
    bool wake = true;
    bool zeroVel = false;
    if (ev::isObject(opts)) {
        Value wv = ev::getProperty(opts, "wake");
        if (!ev::isUndefined(wv) && !ev::isNull(wv)) wake = ev::toBool(wv);
        Value zv = ev::getProperty(opts, "zeroVelocity");
        if (!ev::isUndefined(zv) && !ev::isNull(zv)) zeroVel = ev::toBool(zv);
    }
    return syncWorldFromSnapshot(*w, *snap, dc, wake, zeroVel);
}

int32_t HostDynamicsWorld::scrubTimeline(Value timelineVal, double tick, std::optional<Value> options) {
    auto* w = worldOf(worldId);
    if (!w) return 0;
    auto tl = brotable::api::timelineOf(timelineVal);
    if (!tl) {
        ev::throwTypeError("World.scrubTimeline: arg 0 must be a bro.table Timeline");
        return 0;
    }
    auto snap = tl->snapshotAt(static_cast<int64_t>(tick));
    if (!snap) {
        ev::throwRangeError("World.scrubTimeline: no snapshot available at tick");
        return 0;
    }
    Value opts = options.value_or(ev::undefined());
    DynamicsCols dc = resolveDynamicsCols(snap->schema, opts);
    if (dc.body < 0 || !dc.hasPos()) {
        ev::throwTypeError("World.scrubTimeline: timeline table must have 'body' and (px,py,pz)/(x,y,z) columns");
        return 0;
    }
    bool wake = true;
    bool zeroVel = false;
    bool syncLiveTable = true;
    if (ev::isObject(opts)) {
        Value wv = ev::getProperty(opts, "wake");
        if (!ev::isUndefined(wv) && !ev::isNull(wv)) wake = ev::toBool(wv);
        Value zv = ev::getProperty(opts, "zeroVelocity");
        if (!ev::isUndefined(zv) && !ev::isNull(zv)) zeroVel = ev::toBool(zv);
        Value sv = ev::getProperty(opts, "syncLiveTable");
        if (!ev::isUndefined(sv) && !ev::isNull(sv)) syncLiveTable = ev::toBool(sv);
    }
    const int32_t restored = syncWorldFromSnapshot(*w, *snap, dc, wake, zeroVel);
    if (syncLiveTable && tl->liveTable()) {
        copySnapshotDynamicColsIntoTable(*tl->liveTable(), *snap, dc);
    }
    return restored;
}

}  // namespace bro::bronze_host::dynamics_detail
