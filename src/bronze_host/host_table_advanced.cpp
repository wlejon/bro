#include "bronze_host/host_table.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_values.h"
#include "embed/embed_gc.h"
#include "embed/embed_host_class.h"
#include <brotable/query_window.h>
#include <brotable/table_graph.h>
#include <brotable/table_timeline.h>
#include "util/asset_path.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace brotable;

ev::HostClass g_timelineClass;
ev::HostClass g_graphClass;

struct HostTimelineHandle {
    std::shared_ptr<TableTimeline> timeline;
};

struct HostGraphHandle {
    std::shared_ptr<GraphIndex> graph;
};

HostTimelineHandle* timelineOf(Value v) {
    return g_timelineClass.installed()
               ? static_cast<HostTimelineHandle*>(g_timelineClass.unwrap(v))
               : nullptr;
}

HostGraphHandle* graphOf(Value v) {
    return g_graphClass.installed()
               ? static_cast<HostGraphHandle*>(g_graphClass.unwrap(v))
               : nullptr;
}

bool parseRowValuesArg(const Schema& schema, Value arg, std::vector<ScalarValue>& out) {
    const size_t nCols = schema.columns.size();
    out.assign(nCols, ScalarValue::makeNull());
    if (!ev::isObject(arg)) return false;
    ev::Persistent obj(arg);
    if (isJsArray(obj.get())) {
        const uint32_t len = static_cast<uint32_t>(
            std::max(0.0, ev::toDouble(ev::getProperty(obj.get(), "length"))));
        for (size_t c = 0; c < nCols && c < len; ++c) {
            out[c] = jsValueToScalar(ev::getElement(obj.get(), static_cast<uint32_t>(c)),
                                     schema.columns[c].type);
        }
        return true;
    }
    for (size_t c = 0; c < nCols; ++c) {
        Value cv = ev::getProperty(obj.get(), schema.columns[c].name);
        if (!cv.isUndefined()) {
            out[c] = jsValueToScalar(cv, schema.columns[c].type);
        }
    }
    return true;
}

bool parseRowLocArg(Value arg, RowLoc& out) {
    if (!ev::isObject(arg)) return false;
    ev::Persistent o(arg);
    Value cVal = ev::getProperty(o.get(), "chunkIdx");
    Value rVal = ev::getProperty(o.get(), "rowIdx");
    if (!cVal.isNumber() || !rVal.isNumber()) return false;
    out.chunkIdx = static_cast<uint32_t>(std::max(0.0, cVal.asNumber()));
    out.rowIdx = static_cast<uint32_t>(std::max(0.0, rVal.asNumber()));
    return true;
}

Value rowLocToJs(RowLoc loc) {
    ObjectBuilder ob;
    ob.set("chunkIdx", ev::fromDouble(static_cast<double>(loc.chunkIdx)));
    ob.set("rowIdx", ev::fromDouble(static_cast<double>(loc.rowIdx)));
    return ob.get();
}

Value rowRecordToJs(const RowRecord& rec) {
    ObjectBuilder ob;
    ev::Persistent locVal(rowLocToJs(rec.loc));
    ev::Persistent valsArr(hostArrayOf(rec.values.size(), [&](size_t i) -> Value {
        return scalarToJsValue(rec.values[i]);
    }));
    ob.set("loc", locVal.get());
    ob.set("values", valsArr.get());
    return ob.get();
}

bool parseWindowOpStr(const std::string& s, WindowOp& out) {
    if (s == "row_number" || s == "rowNumber") { out = WindowOp::RowNumber; return true; }
    if (s == "rank") { out = WindowOp::Rank; return true; }
    if (s == "dense_rank" || s == "denseRank") { out = WindowOp::DenseRank; return true; }
    if (s == "lag") { out = WindowOp::Lag; return true; }
    if (s == "lead") { out = WindowOp::Lead; return true; }
    if (s == "delta") { out = WindowOp::Delta; return true; }
    if (s == "cum_sum" || s == "cumSum") { out = WindowOp::CumSum; return true; }
    if (s == "rolling_sum" || s == "rollingSum") { out = WindowOp::RollingSum; return true; }
    if (s == "rolling_avg" || s == "rollingAvg") { out = WindowOp::RollingAvg; return true; }
    if (s == "rolling_min" || s == "rollingMin") { out = WindowOp::RollingMin; return true; }
    if (s == "rolling_max" || s == "rollingMax") { out = WindowOp::RollingMax; return true; }
    return false;
}

void parseStringListProp(Value v, std::vector<std::string>& out) {
    if (ev::isString(v)) {
        out.push_back(ev::toUtf8(v));
    } else if (isJsArray(v)) {
        ev::Persistent arr(v);
        const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
        out.reserve(out.size() + n);
        for (uint32_t i = 0; i < n; ++i) {
            out.push_back(ev::toUtf8(ev::getElement(arr.get(), i)));
        }
    }
}

void decorateTimelineProto(ev::ObjectBuilder& proto) {
    proto.accessor("tickCount", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = timelineOf(thisVal);
        return ev::fromDouble(h && h->timeline ? static_cast<double>(h->timeline->tickCount()) : 0.0);
    }, nullptr);
    proto.accessor("minTick", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = timelineOf(thisVal);
        return ev::fromDouble(h && h->timeline ? static_cast<double>(h->timeline->minTick()) : 0.0);
    }, nullptr);
    proto.accessor("maxTick", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = timelineOf(thisVal);
        return ev::fromDouble(h && h->timeline ? static_cast<double>(h->timeline->maxTick()) : 0.0);
    }, nullptr);
    proto.accessor("liveTable", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline || !h->timeline->liveTable()) return ev::null();
        return wrapHostTable(h->timeline->liveTable());
    }, nullptr);

    proto.def("appendRow", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline || !h->timeline->liveTable()) {
            return ev::throwTypeError("Timeline.appendRow: invalid timeline");
        }
        std::vector<ScalarValue> vals;
        if (!hasArg(args, 0) || !parseRowValuesArg(h->timeline->liveTable()->schema(), args[0], vals)) {
            return ev::throwTypeError("Timeline.appendRow: expects row object or array");
        }
        return rowLocToJs(h->timeline->appendRow(vals));
    });

    proto.def("updateCell", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline || !h->timeline->liveTable()) {
            return ev::throwTypeError("Timeline.updateCell: invalid timeline");
        }
        RowLoc loc{};
        if (!hasArg(args, 0) || !parseRowLocArg(args[0], loc)) {
            return ev::throwTypeError("Timeline.updateCell: expects { chunkIdx, rowIdx }");
        }
        const auto& schema = h->timeline->liveTable()->schema();
        int col = hasArg(args, 1) ? resolveTableColumnArg(schema, args[1]) : -1;
        if (col < 0 || !hasArg(args, 2)) return ev::fromBool(false);
        return ev::fromBool(h->timeline->updateCell(
            loc, static_cast<size_t>(col), jsValueToScalar(args[2], schema.columns[col].type)));
    });

    proto.def("removeRow", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::fromBool(false);
        RowLoc loc{};
        if (!hasArg(args, 0) || !parseRowLocArg(args[0], loc)) return ev::fromBool(false);
        return ev::fromBool(h->timeline->removeRow(loc));
    });

    proto.def("commit", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::fromBool(false);
        const int64_t tick = hasArg(args, 0) ? i64At(args, 0) : 0;
        std::string tag = (hasArg(args, 1) && ev::isString(args[1])) ? ev::toUtf8(args[1]) : std::string{};
        return ev::fromBool(h->timeline->commit(tick, std::move(tag)));
    });

    proto.def("commitSnapshot", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::fromBool(false);
        const int64_t tick = hasArg(args, 0) ? i64At(args, 0) : 0;
        std::string tag = (hasArg(args, 1) && ev::isString(args[1])) ? ev::toUtf8(args[1]) : std::string{};
        return ev::fromBool(h->timeline->commitSnapshot(tick, std::move(tag)));
    });

    proto.def("snapshotAt", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::null();
        auto snap = h->timeline->snapshotAt(hasArg(args, 0) ? i64At(args, 0) : 0);
        return snap ? wrapHostTableSnapshot(std::move(snap)) : ev::null();
    });

    proto.def("materializeAt", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::null();
        auto tbl = h->timeline->materializeAt(hasArg(args, 0) ? i64At(args, 0) : 0);
        return tbl ? wrapHostTable(std::move(tbl)) : ev::null();
    });

    proto.def("diff", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::null();
        const int64_t t0 = hasArg(args, 0) ? i64At(args, 0) : 0;
        const int64_t t1 = hasArg(args, 1) ? i64At(args, 1) : 0;
        TimelineDiff d = h->timeline->diff(t0, t1);
        ev::Persistent addedArr(hostArrayOf(d.added.size(), [&](size_t i) -> Value {
            return rowRecordToJs(d.added[i]);
        }));
        ev::Persistent remArr(hostArrayOf(d.removed.size(), [&](size_t i) -> Value {
            return rowRecordToJs(d.removed[i]);
        }));
        ev::Persistent modArr(hostArrayOf(d.modified.size(), [&](size_t i) -> Value {
            const auto& m = d.modified[i];
            ev::Persistent locV(rowLocToJs(m.loc));
            ev::Persistent oldV(scalarToJsValue(m.oldValue));
            ev::Persistent newV(scalarToJsValue(m.newValue));
            ObjectBuilder mo;
            mo.set("loc", locV.get());
            mo.set("colIdx", ev::fromDouble(static_cast<double>(m.colIdx)));
            mo.set("oldValue", oldV.get());
            mo.set("newValue", newV.get());
            return mo.get();
        }));
        ObjectBuilder ob;
        ob.set("fromTick", ev::fromDouble(static_cast<double>(d.fromTick)));
        ob.set("toTick", ev::fromDouble(static_cast<double>(d.toTick)));
        ob.set("added", addedArr.get());
        ob.set("removed", remArr.get());
        ob.set("modified", modArr.get());
        return ob.get();
    });

    proto.def("save", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = timelineOf(thisVal);
        if (!h || !h->timeline) return ev::throwTypeError("Timeline.save: invalid receiver");
        if (!hasArg(args, 0) || !ev::isString(args[0])) {
            return ev::throwTypeError("Timeline.save: path must be a string");
        }
        std::string resolved = util::resolveAssetWritePath(ev::toUtf8(args[0]));
        requirePathAccess(resolved, true);
        std::string err;
        if (!h->timeline->saveToFile(resolved, &err)) {
            return ev::throwError("Timeline.save: " + err);
        }
        return ev::fromBool(true);
    });
}

void decorateGraphProto(ev::ObjectBuilder& proto) {
    proto.accessor("nodeCount", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = graphOf(thisVal);
        return ev::fromDouble(h && h->graph ? static_cast<double>(h->graph->nodeCount()) : 0.0);
    }, nullptr);
    proto.accessor("edgeCount", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = graphOf(thisVal);
        return ev::fromDouble(h && h->graph ? static_cast<double>(h->graph->edgeCount()) : 0.0);
    }, nullptr);
    proto.accessor("snapshotVersion", [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = graphOf(thisVal);
        return ev::fromDouble(h && h->graph ? static_cast<double>(h->graph->snapshotVersion()) : 0.0);
    }, nullptr);

    proto.def("refresh", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph) return ev::throwTypeError("Graph.refresh: invalid receiver");
        auto snap = hasArg(args, 0) ? snapshotOrTableOf(args[0]) : nullptr;
        if (!snap) return ev::throwTypeError("Graph.refresh: expected Table or TableSnapshot");
        std::string err;
        if (!h->graph->refreshIfNeeded(*snap, &err)) {
            return ev::throwError("Graph.refresh: " + err);
        }
        return ev::fromBool(true);
    });

    proto.def("degreeOut", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0)) return ev::fromDouble(0);
        return ev::fromDouble(static_cast<double>(h->graph->degreeOut(i64At(args, 0))));
    });

    proto.def("degreeIn", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0)) return ev::fromDouble(0);
        return ev::fromDouble(static_cast<double>(h->graph->degreeIn(i64At(args, 0))));
    });

    auto edgeListToJs = [](std::span<const EdgeRef> edges) -> Value {
        return hostArrayOf(edges.size(), [&](size_t i) -> Value {
            const EdgeRef& e = edges[i];
            ev::Persistent locV(rowLocToJs(e.edgeLoc));
            ObjectBuilder ob;
            ob.set("neighbor", ev::fromDouble(static_cast<double>(e.neighbor)));
            ob.set("weight", ev::fromDouble(e.weight));
            ob.set("edgeLoc", locV.get());
            return ob.get();
        });
    };

    proto.def("neighborsOut", 1, [edgeListToJs](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0)) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        return edgeListToJs(h->graph->neighborsOut(i64At(args, 0)));
    });

    proto.def("neighborsIn", 1, [edgeListToJs](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0)) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        return edgeListToJs(h->graph->neighborsIn(i64At(args, 0)));
    });

    proto.def("bfs", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0)) return ev::throwTypeError("Graph.bfs: expects root id or array");
        std::vector<int64_t> roots;
        if (isJsArray(args[0])) {
            ev::Persistent arr(args[0]);
            const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
            for (uint32_t i = 0; i < n; ++i) roots.push_back(ev::toInt64(ev::getElement(arr.get(), i)));
        } else {
            roots.push_back(i64At(args, 0));
        }
        uint32_t maxDepth = UINT32_MAX;
        bool reverse = false;
        if (hasArg(args, 1) && ev::isObject(args[1])) {
            ev::Persistent opts(args[1]);
            Value md = ev::getProperty(opts.get(), "maxDepth");
            if (md.isNumber()) maxDepth = static_cast<uint32_t>(std::max(0.0, md.asNumber()));
            Value rv = ev::getProperty(opts.get(), "reverse");
            if (!rv.isUndefined()) reverse = ev::toBool(rv);
        }
        return wrapHostTable(h->graph->bfs(roots, maxDepth, reverse).toTable());
    });

    proto.def("shortestPath", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || args.size() < 2) return ev::throwTypeError("Graph.shortestPath: expects (src, dst, opts?)");
        bool weighted = false;
        if (hasArg(args, 2) && ev::isObject(args[2])) {
            Value wv = ev::getProperty(args[2], "weighted");
            if (!wv.isUndefined()) weighted = ev::toBool(wv);
        }
        PathResult pr = h->graph->shortestPath(i64At(args, 0), i64At(args, 1), weighted);
        ev::Persistent nodesArr(hostArrayOf(pr.nodes.size(), [&](size_t i) -> Value {
            return ev::fromDouble(static_cast<double>(pr.nodes[i]));
        }));
        ev::Persistent locsArr(hostArrayOf(pr.edgeLocs.size(), [&](size_t i) -> Value {
            return rowLocToJs(pr.edgeLocs[i]);
        }));
        ObjectBuilder ob;
        ob.set("found", ev::fromBool(pr.found));
        ob.set("nodes", nodesArr.get());
        ob.set("edgeLocs", locsArr.get());
        ob.set("totalWeight", ev::fromDouble(pr.totalWeight));
        return ob.get();
    });

    proto.def("connectedComponents", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph) return ev::throwTypeError("Graph.connectedComponents: invalid receiver");
        bool weakly = true;
        if (hasArg(args, 0) && ev::isObject(args[0])) {
            Value wv = ev::getProperty(args[0], "weaklyConnected");
            if (wv.isUndefined()) wv = ev::getProperty(args[0], "weak");
            if (!wv.isUndefined()) weakly = ev::toBool(wv);
        } else if (hasArg(args, 0)) {
            weakly = ev::toBool(args[0]);
        }
        return wrapHostTable(h->graph->connectedComponents(weakly).toTable());
    });

    proto.def("dominators", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0)) return ev::throwTypeError("Graph.dominators: expects (rootId, opts?)");
        const int64_t root = i64At(args, 0);
        std::shared_ptr<const TableSnapshot> nodeSnap;
        std::string nodeIdCol = "id";
        std::string selfWeightCol;
        if (hasArg(args, 1) && ev::isObject(args[1])) {
            ev::Persistent opts(args[1]);
            Value nt = ev::getProperty(opts.get(), "nodeTable");
            if (nt.isUndefined()) nt = ev::getProperty(opts.get(), "nodes");
            if (!nt.isUndefined() && !nt.isNull()) nodeSnap = snapshotOrTableOf(nt);
            Value nc = ev::getProperty(opts.get(), "nodeIdCol");
            if (ev::isString(nc)) nodeIdCol = ev::toUtf8(nc);
            Value wc = ev::getProperty(opts.get(), "selfWeightCol");
            if (wc.isUndefined()) wc = ev::getProperty(opts.get(), "weightCol");
            if (ev::isString(wc)) selfWeightCol = ev::toUtf8(wc);
        }
        return wrapHostTable(h->graph->dominators(root, nodeSnap.get(), nodeIdCol, selfWeightCol).toTable());
    });

    proto.def("topologicalSort", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph) return ev::throwTypeError("Graph.topologicalSort: invalid receiver");
        TopoResult tr = h->graph->topologicalSort();
        ev::Persistent arr(hostArrayOf(tr.order.size(), [&](size_t i) -> Value {
            return ev::fromDouble(static_cast<double>(tr.order[i]));
        }));
        ObjectBuilder ob;
        ob.set("hasCycle", ev::fromBool(tr.hasCycle));
        ob.set("order", arr.get());
        return ob.get();
    });

    proto.def("subgraphEdges", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = graphOf(thisVal);
        if (!h || !h->graph || !hasArg(args, 0) || !isJsArray(args[0])) {
            return ev::throwTypeError("Graph.subgraphEdges: expects (nodeIds[], opts?)");
        }
        ev::Persistent arr(args[0]);
        const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
        std::vector<int64_t> ids;
        ids.reserve(n);
        for (uint32_t i = 0; i < n; ++i) ids.push_back(ev::toInt64(ev::getElement(arr.get(), i)));
        bool induced = true;
        if (hasArg(args, 1) && ev::isObject(args[1])) {
            Value iv = ev::getProperty(args[1], "induced");
            if (!iv.isUndefined()) induced = ev::toBool(iv);
        }
        auto locs = h->graph->subgraphEdges(ids, induced);
        return hostArrayOf(locs.size(), [&](size_t i) -> Value { return rowLocToJs(locs[i]); });
    });
}

void ensureAdvancedClassesInstalled() {
    if (!g_timelineClass.installed()) {
        g_timelineClass.install("TableTimeline", 0, nullptr, decorateTimelineProto, /*global=*/false);
    }
    if (!g_graphClass.installed()) {
        g_graphClass.install("TableGraph", 0, nullptr, decorateGraphProto, /*global=*/false);
    }
}

Value wrapTimeline(std::shared_ptr<TableTimeline> tl) {
    ensureAdvancedClassesInstalled();
    auto h = std::make_unique<HostTimelineHandle>();
    h->timeline = std::move(tl);
    return g_timelineClass.createInstance(std::move(h));
}

Value wrapGraph(std::shared_ptr<GraphIndex> g) {
    ensureAdvancedClassesInstalled();
    auto h = std::make_unique<HostGraphHandle>();
    h->graph = std::move(g);
    return g_graphClass.createInstance(std::move(h));
}

Value evalWindowsOnSnapshot(const TableSnapshot& snap, Value specsVal) {
    std::vector<WindowSpec> specs;
    std::string err;
    if (isJsArray(specsVal)) {
        ev::Persistent arr(specsVal);
        const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
        specs.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            WindowSpec ws;
            if (!parseJsWindowSpec(ev::getElement(arr.get(), i), ws, err)) {
                return ev::throwTypeError("evaluateWindows: " + err);
            }
            specs.push_back(std::move(ws));
        }
    } else if (ev::isObject(specsVal)) {
        WindowSpec ws;
        if (!parseJsWindowSpec(specsVal, ws, err)) {
            return ev::throwTypeError("evaluateWindows: " + err);
        }
        specs.push_back(std::move(ws));
    } else {
        return ev::throwTypeError("evaluateWindows: expects WindowSpec object or array");
    }
    auto res = evaluateWindows(snap, specs, &err);
    if (!res) return ev::throwError("evaluateWindows: " + err);
    return wrapHostTable(std::move(res));
}

Value materializeDerivedOnSnapshot(const TableSnapshot& snap, Value specsVal, Value optsVal) {
    if (!isJsArray(specsVal)) {
        return ev::throwTypeError("materializeDerived: expects array of { name, type?, expr }");
    }
    ev::Persistent arr(specsVal);
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
    std::vector<DerivedColumnSpec> specs;
    specs.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        ev::Persistent item(ev::getElement(arr.get(), i));
        if (!ev::isObject(item.get())) {
            return ev::throwTypeError("materializeDerived: entry must be object");
        }
        DerivedColumnSpec d;
        d.name = ev::toUtf8(ev::getProperty(item.get(), "name"));
        if (d.name.empty()) return ev::throwTypeError("materializeDerived: missing column name");
        Value tv = ev::getProperty(item.get(), "type");
        if (ev::isString(tv)) {
            if (!parseColType(ev::toUtf8(tv), d.outputType)) {
                return ev::throwTypeError("materializeDerived: unknown type '" + ev::toUtf8(tv) + "'");
            }
        }
        Value evVal = ev::getProperty(item.get(), "expr");
        auto node = unwrapJsExprOf(evVal, true);
        d.rootExpr = lowerJsExprInto(d.exprs, node);
        specs.push_back(std::move(d));
    }
    bool useJit = true;
    if (ev::isObject(optsVal)) {
        Value jv = ev::getProperty(optsVal, "jit");
        if (!jv.isUndefined()) useJit = ev::toBool(jv);
    }
    std::string err;
    auto res = materializeDerivedColumns(snap, specs, useJit, &err);
    if (!res) return ev::throwError("materializeDerived: " + err);
    return wrapHostTable(std::move(res));
}

}  // namespace

bool parseJsWindowSpec(Value specVal, brotable::WindowSpec& out, std::string& err) {
    if (!ev::isObject(specVal)) {
        err = "window spec must be an object";
        return false;
    }
    ev::Persistent o(specVal);
    Value opVal = ev::getProperty(o.get(), "op");
    if (!ev::isString(opVal) || !parseWindowOpStr(ev::toUtf8(opVal), out.op)) {
        err = "invalid window op";
        return false;
    }
    Value aVal = ev::getProperty(o.get(), "alias");
    out.alias = ev::isString(aVal) ? ev::toUtf8(aVal) : ev::toUtf8(opVal);

    Value colVal = ev::getProperty(o.get(), "inputCol");
    if (colVal.isUndefined()) colVal = ev::getProperty(o.get(), "col");
    if (ev::isString(colVal)) out.inputCol = ev::toUtf8(colVal);

    Value partVal = ev::getProperty(o.get(), "partitionBy");
    if (!partVal.isUndefined() && !partVal.isNull()) parseStringListProp(partVal, out.partitionBy);

    Value ordVal = ev::getProperty(o.get(), "orderBy");
    if (ev::isString(ordVal)) {
        out.orderBy.push_back(WindowOrderKey{ev::toUtf8(ordVal), false});
    } else if (isJsArray(ordVal)) {
        ev::Persistent arr(ordVal);
        const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
        for (uint32_t i = 0; i < n; ++i) {
            Value el = ev::getElement(arr.get(), i);
            if (ev::isString(el)) {
                out.orderBy.push_back(WindowOrderKey{ev::toUtf8(el), false});
            } else if (ev::isObject(el)) {
                Value kVal = ev::getProperty(el, "by");
                if (kVal.isUndefined()) kVal = ev::getProperty(el, "col");
                bool desc = ev::toBool(ev::getProperty(el, "desc"));
                out.orderBy.push_back(WindowOrderKey{ev::toUtf8(kVal), desc});
            }
        }
    } else if (ev::isObject(ordVal)) {
        Value kVal = ev::getProperty(ordVal, "by");
        if (kVal.isUndefined()) kVal = ev::getProperty(ordVal, "col");
        bool desc = ev::toBool(ev::getProperty(ordVal, "desc"));
        out.orderBy.push_back(WindowOrderKey{ev::toUtf8(kVal), desc});
    }

    Value offVal = ev::getProperty(o.get(), "offset");
    if (offVal.isNumber()) out.offset = static_cast<int32_t>(offVal.asNumber());
    Value fpVal = ev::getProperty(o.get(), "framePreceding");
    if (fpVal.isNumber()) out.framePreceding = static_cast<uint32_t>(std::max(0.0, fpVal.asNumber()));
    Value ffVal = ev::getProperty(o.get(), "frameFollowing");
    if (ffVal.isNumber()) out.frameFollowing = static_cast<uint32_t>(std::max(0.0, ffVal.asNumber()));
    Value defVal = ev::getProperty(o.get(), "defaultValue");
    if (!defVal.isUndefined()) out.defaultValue = jsValueToScalar(defVal, ColType::F64, false);
    return true;
}

void attachTableAdvancedProto(ev::ObjectBuilder& proto) {
    proto.def("evaluateWindows", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.evaluateWindows: invalid receiver");
        if (!hasArg(args, 0)) return ev::throwTypeError("Table.evaluateWindows: expects spec");
        return evalWindowsOnSnapshot(*tbl->snapshot(), args[0]);
    });
    proto.def("materializeDerived", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.materializeDerived: invalid receiver");
        if (!hasArg(args, 0)) return ev::throwTypeError("Table.materializeDerived: expects specs");
        return materializeDerivedOnSnapshot(*tbl->snapshot(), args[0],
                                            hasArg(args, 1) ? args[1] : ev::undefined());
    });
}

void attachSnapshotAdvancedProto(ev::ObjectBuilder& proto) {
    proto.def("evaluateWindows", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.evaluateWindows: invalid receiver");
        if (!hasArg(args, 0)) return ev::throwTypeError("TableSnapshot.evaluateWindows: expects spec");
        return evalWindowsOnSnapshot(*snap, args[0]);
    });
    proto.def("materializeDerived", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.materializeDerived: invalid receiver");
        if (!hasArg(args, 0)) return ev::throwTypeError("TableSnapshot.materializeDerived: expects specs");
        return materializeDerivedOnSnapshot(*snap, args[0],
                                            hasArg(args, 1) ? args[1] : ev::undefined());
    });
}

void populateTableAdvancedNamespace(ev::ObjectBuilder& ns) {
    ensureAdvancedClassesInstalled();

    ns.def("createTimeline", 2, [](Value, std::span<const Value> args) -> Value {
        auto tbl = hasArg(args, 0) ? hostMutableTableOf(args[0]) : nullptr;
        if (!tbl) return ev::throwTypeError("bro.table.createTimeline: arg 0 must be mutable Table");
        TimelineOptions opts;
        if (hasArg(args, 1) && ev::isObject(args[1])) {
            ev::Persistent o(args[1]);
            Value kf = ev::getProperty(o.get(), "keyframeInterval");
            if (kf.isNumber()) opts.keyframeInterval = static_cast<uint32_t>(std::max(1.0, kf.asNumber()));
            Value mt = ev::getProperty(o.get(), "maxTicks");
            if (mt.isNumber()) opts.maxTicks = static_cast<size_t>(std::max(0.0, mt.asNumber()));
        }
        return wrapTimeline(std::make_shared<TableTimeline>(std::move(tbl), opts));
    });

    ns.def("loadTimeline", 1, [](Value, std::span<const Value> args) -> Value {
        if (!hasArg(args, 0) || !ev::isString(args[0])) {
            return ev::throwTypeError("bro.table.loadTimeline: path must be string");
        }
        std::string resolved = readableAssetPath(ev::toUtf8(args[0]));
        std::string err;
        auto tl = TableTimeline::loadFromFile(resolved, &err);
        if (!tl) return ev::throwError("bro.table.loadTimeline: " + err);
        return wrapTimeline(std::move(tl));
    });

    ns.def("createGraph", 2, [](Value, std::span<const Value> args) -> Value {
        auto snap = hasArg(args, 0) ? snapshotOrTableOf(args[0]) : nullptr;
        if (!snap) return ev::throwTypeError("bro.table.createGraph: arg 0 must be Table or TableSnapshot");
        GraphOptions opts;
        if (hasArg(args, 1) && ev::isObject(args[1])) {
            ev::Persistent o(args[1]);
            Value sc = ev::getProperty(o.get(), "srcCol");
            if (ev::isString(sc)) opts.srcCol = ev::toUtf8(sc);
            Value dc = ev::getProperty(o.get(), "dstCol");
            if (ev::isString(dc)) opts.dstCol = ev::toUtf8(dc);
            Value wc = ev::getProperty(o.get(), "weightCol");
            if (ev::isString(wc)) opts.weightCol = ev::toUtf8(wc);
            Value dv = ev::getProperty(o.get(), "directed");
            if (!dv.isUndefined()) opts.directed = ev::toBool(dv);
            Value rv = ev::getProperty(o.get(), "buildReverse");
            if (!rv.isUndefined()) opts.buildReverse = ev::toBool(rv);
        }
        std::string err;
        auto g = GraphIndex::build(*snap, opts, &err);
        if (!g) return ev::throwError("bro.table.createGraph: " + err);
        return wrapGraph(std::move(g));
    });

    ns.def("captureHeapSnapshot", 1, [](Value, std::span<const Value> args) -> Value {
        bool collect = true;
        bool sweepDom = true;
        bool hasSweepArg = false;
        if (hasArg(args, 0) && ev::isObject(args[0])) {
            Value cv = ev::getProperty(args[0], "collect");
            if (!cv.isUndefined()) collect = ev::toBool(cv);
            Value sv = ev::getProperty(args[0], "sweepDom");
            if (!sv.isUndefined()) {
                sweepDom = ev::toBool(sv);
                hasSweepArg = true;
            }
        }
        if (!hasSweepArg) sweepDom = collect;

        const auto t0 = std::chrono::steady_clock::now();
        if (sweepDom) hostDomSweepNow();
        ev::HeapSnapshot hs;
        if (!ev::captureHeapSnapshot(hs, collect)) {
            return ev::throwError("bro.table.captureHeapSnapshot: snapshot capture failed");
        }
        const double captureMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        auto nodesTbl = std::make_shared<Table>(std::vector<ColumnDef>{
            {"id", ColType::I32},
            {"addr", ColType::U64},
            {"kind", ColType::I32},
            {"kind_name", ColType::String},
            {"label", ColType::String},
            {"gen", ColType::I32},
            {"self_bytes", ColType::F32},
            {"external_bytes", ColType::F32},
            {"total_bytes", ColType::F32},
        });

        double totalSelfBytes = 0.0;
        std::array<ScalarValue, 9> nrow;
        for (const auto& n : hs.nodes) {
            const double sb = static_cast<double>(n.selfBytes);
            const double eb = static_cast<double>(n.externalBytes);
            totalSelfBytes += sb;
            nrow[0] = ScalarValue::makeI32(static_cast<int32_t>(n.id));
            nrow[1] = ScalarValue::makeU64(n.addr);
            nrow[2] = ScalarValue::makeI32(static_cast<int32_t>(n.kind));
            nrow[3] = ScalarValue::makeString(n.kindName);
            nrow[4] = ScalarValue::makeString(n.label);
            nrow[5] = ScalarValue::makeI32(static_cast<int32_t>(n.gen));
            nrow[6] = ScalarValue::makeF32(static_cast<float>(sb));
            nrow[7] = ScalarValue::makeF32(static_cast<float>(eb));
            nrow[8] = ScalarValue::makeF32(static_cast<float>(sb + eb));
            nodesTbl->appendRow(nrow);
        }

        auto edgesTbl = std::make_shared<Table>(std::vector<ColumnDef>{
            {"src", ColType::I32},
            {"dst", ColType::I32},
            {"kind", ColType::I32},
            {"weight", ColType::F32},
        });
        const size_t nEdges = hs.edges.size();
        if (nEdges > 0) {
            std::vector<int32_t> eSrc(nEdges), eDst(nEdges), eKind(nEdges);
            std::vector<float> eWeight(nEdges, 1.0f);
            for (size_t i = 0; i < nEdges; ++i) {
                eSrc[i] = static_cast<int32_t>(hs.edges[i].src);
                eDst[i] = static_cast<int32_t>(hs.edges[i].dst);
                eKind[i] = static_cast<int32_t>(hs.edges[i].kind);
            }
            const void* ptrs[4] = {eSrc.data(), eDst.data(), eKind.data(), eWeight.data()};
            edgesTbl->appendTypedBatch(static_cast<uint32_t>(nEdges), ptrs);
        }

        ev::Persistent nodesVal(wrapHostTable(std::move(nodesTbl)));
        ev::Persistent edgesVal(wrapHostTable(std::move(edgesTbl)));

        ObjectBuilder stObj;
        stObj.set("nodeCount", ev::fromDouble(static_cast<double>(hs.nodes.size())));
        stObj.set("edgeCount", ev::fromDouble(static_cast<double>(hs.edges.size())));
        stObj.set("totalSelfBytes", ev::fromDouble(totalSelfBytes));
        stObj.set("externalBytes", ev::fromDouble(static_cast<double>(hs.externalBytes)));
        stObj.set("youngUsedBytes", ev::fromDouble(static_cast<double>(hs.youngUsedBytes)));
        stObj.set("oldUsedBytes", ev::fromDouble(static_cast<double>(hs.oldUsedBytes)));
        stObj.set("committedBytes", ev::fromDouble(static_cast<double>(hs.committedBytes)));
        stObj.set("collectionCount", ev::fromDouble(static_cast<double>(hs.collectionCount)));
        stObj.set("captureMs", ev::fromDouble(captureMs));
        ev::Persistent statsVal(stObj.get());

        ObjectBuilder ob;
        ob.set("nodes", nodesVal.get());
        ob.set("edges", edgesVal.get());
        ob.set("stats", statsVal.get());
        return ob.get();
    });
}

}  // namespace bro::bronze_host
