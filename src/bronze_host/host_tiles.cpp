#include "bronze_host/host_tiles.h"
#include "bronze_host/host_tiles_internal.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_runtime.h"

#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_rooted.h"
#include "tilecache/tile_tree.h"
#include "tilecache/tiles_module.h"
#include "engine/engine.h"

#include "embed/embed_host_class.h"
#include "embed/embed_object_builder.h"

#include <brokernel/api.h>

#include "render/vulkan_compute.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace tiles_detail {

namespace ev = bronze::embed;
using Value = bronze::Value;
using tilecache::DrawTile;

TileAnchor anchorOf(const tilecache::Domain& d, const tilecache::Domain::Frame& f, const tilecache::Vec3d& center) {
    TileAnchor a{};
    const double c[3] = {f.corner.x + 0.5 * (f.du.x + f.dv.x), f.corner.y + 0.5 * (f.du.y + f.dv.y),
                         f.corner.z + 0.5 * (f.du.z + f.dv.z)};
    double base[3], n[3];
    for (int k = 0; k < 3; ++k) {
        a.base[k] = static_cast<float>(c[k]);
        base[k] = a.base[k];
        a.lost[k] = static_cast<float>(c[k] - base[k]);
    }
    double surface[3];
    if (d.kind == tilecache::Domain::Kind::CubeSphere) {
        const double l = std::sqrt(base[0] * base[0] + base[1] * base[1] + base[2] * base[2]);
        const double dc[3] = {d.center.x, d.center.y, d.center.z};
        for (int k = 0; k < 3; ++k) {
            n[k] = base[k] / l;
            surface[k] = dc[k] + n[k] * d.radius;
        }
    } else {
        n[0] = 0; n[1] = 1; n[2] = 0;
        for (int k = 0; k < 3; ++k) surface[k] = base[k];
    }
    const double ce[3] = {center.x, center.y, center.z};
    for (int k = 0; k < 3; ++k) {
        a.dirHi[k] = static_cast<float>(n[k]);
        a.dirLo[k] = static_cast<float>(n[k] - a.dirHi[k]);
        a.point[k] = static_cast<float>(surface[k] - ce[k]);
    }
    return a;
}

// The lookup (tilecache/tiles.bk): int4 records, the first [mask, 0, 0, 0],
// then mask + 1 entries, a ready tile at the first free one from
// tilecache::lookupHash(id) & mask on: [x, y, root | level << 8 |
// (parent's slot + 1) << 13, slot], the parent's slot -1 unless it is
// ready (so a read blending a tile with its parent, as mips, finds both in
// one probe); an empty one [0, 0, -1, -1]. Twice the capacity, a power of
// two, so a probe ends within a few entries.
uint32_t lookupEntries(uint32_t capacity) {
    uint32_t n = 4;
    while (n < 2 * capacity) n *= 2;
    return n;
}

// The live caches, for the engine's settle state (installTiles). Caches are
// made and read on the page's thread.
std::vector<Cache*> s_live;

Cache::Cache(const tilecache::Config& c) : tree(c) { s_live.push_back(this); }
Cache::~Cache() { std::erase(s_live, this); }

ev::HostClass g_cacheClass;

Cache* cacheOf(Value self, const char* what) {
    auto* c = static_cast<Cache*>(g_cacheClass.unwrap(self));
    if (!c) ev::throwTypeError(std::string(what) + ": not a TileCache");
    if (c->destroyed) ev::throwTypeError(std::string(what) + ": the TileCache was destroyed");
    return c;
}

// Its GPU memory, released once the work in flight is done: every pool and
// table it made. Its KernelBuffers throw from then on, as a destroyed one's do.
void destroyCache(Cache& c) {
    c.destroyed = true;
    for (Layer& l : c.layers) l.pool->destroy();
    for (auto* b : {&c.drawList, &c.lookup, &c.table, &c.rangePool, &c.detailPool})
        if (*b) (*b)->destroy();
    c.reports.clear();
    c.inFlight.clear();
    c.retiredBatchId = c.nextBatchId;
    c.invalidatedLayers.clear();
    c.tree.clear();
}

double numberOr(Value obj, const char* key, double fallback) {
    Value v = ev::getProperty(obj, key);
    return ev::isNumber(v) ? ev::toDouble(v) : fallback;
}

// `n` numbers of an array property; false when it is missing or short.
bool numbers(Value obj, const char* key, double* out, uint32_t n) {
    const Rooted arr(ev::getProperty(obj, key));
    if (!ev::isObject(arr)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        Value v = ev::getElement(arr, i);
        if (!ev::isNumber(v)) return false;
        out[i] = ev::toDouble(v);
    }
    return true;
}

uint32_t integer(Value obj, const char* key, double fallback, double lo, double hi) {
    const double v = numberOr(obj, key, fallback);
    if (!(v >= lo && v <= hi) || v != std::floor(v))
        ev::throwRangeError(std::string("bro.tiles.createCache: ") + key + " is an integer in [" +
                            std::to_string(static_cast<long long>(lo)) + ", " +
                            std::to_string(static_cast<long long>(hi)) + "]");
    return static_cast<uint32_t>(v);
}

Value vec3(const tilecache::Vec3d& v) {
    ev::ArrayBuilder a(3);
    a.set(0, v.x);
    a.set(1, v.y);
    a.set(2, v.z);
    return a.get();
}

uint32_t clampLength(double len) {
    if (!std::isfinite(len) || len <= 0.0) return 0;
    return static_cast<uint32_t>(std::min<double>(len, 1000000.0));
}

// The ranges and detail producers wrote, for the readbacks the GPU has
// finished: each tile still in the slot it was produced into gets its own.
void collectReports(Cache& c) {
    while (!c.reports.empty() && c.reports.front().batchId <= c.retiredBatchId && c.reports.front().ready()) {
        const Cache::Report& rb = c.reports.front();
        for (const Cache::ReportSlice& s : rb.slices) {
            const auto* ranges = s.ranges ? static_cast<const float*>(s.ranges->data()) : nullptr;
            const auto* detail = s.detail ? static_cast<const float*>(s.detail->data()) : nullptr;
            for (const tilecache::Production& p : s.tiles) {
                if (c.tree.slotOf(p.id) != static_cast<int32_t>(p.slot)) continue;
                const uint32_t k = p.slot - s.firstSlot;
                if (k >= s.count) continue;
                if (ranges && std::isfinite(ranges[2 * k]) && std::isfinite(ranges[2 * k + 1]))
                    c.tree.setRange(p.id, {ranges[2 * k], ranges[2 * k + 1]});
                if (detail && std::isfinite(detail[k])) c.tree.setDetail(p.id, detail[k]);
            }
        }
        c.reports.pop_front();
    }
}

Value tileObject(Cache& c, const tilecache::Production& p) {
    const tilecache::Domain& d = c.tree.config().domain;
    ev::ObjectBuilder t;
    t.set("root", p.id.root);
    t.set("level", p.id.level);
    t.set("x", p.id.x);
    t.set("y", p.id.y);
    t.set("slot", p.slot);
    t.set("cells", c.cells);
    t.set("border", c.border);
    t.set("tileSize", c.tree.config().tileSize);
    t.set("extent", d.tileExtent(p.id));
    t.set("origin", vec3(d.point(p.id, 0, 0)));
    const tilecache::Domain::Frame f = d.frame(p.id);
    ev::ObjectBuilder frame;
    frame.set("corner", vec3(f.corner));
    frame.set("u", vec3(f.du));
    frame.set("v", vec3(f.dv));
    t.set("frame", frame.get());
    const tilecache::Bounds b = c.tree.bounds(p.id);
    t.set("center", vec3(b.center));
    t.set("radius", b.radius);
    // The batch table's anchor (f32 values): what a producer anchors its own
    // f64 work at on the CPU, so it lines up with the table's offsets.
    const TileAnchor a = anchorOf(d, f, b.center);
    ev::ObjectBuilder anchor;
    anchor.set("base", vec3({a.base[0], a.base[1], a.base[2]}));
    anchor.set("dir", vec3({a.dirHi[0], a.dirHi[1], a.dirHi[2]}));
    t.set("anchor", anchor.get());
    if (p.parentSlot >= 0) {
        ev::ObjectBuilder parent;
        parent.set("slot", p.parentSlot);
        // The quarter of the parent this tile covers: its interior starts at
        // quadrant * tileSize / 2 cells into the parent's interior.
        ev::ArrayBuilder q(2);
        q.set(0, p.id.x & 1u);
        q.set(1, p.id.y & 1u);
        parent.set("quadrant", q.get());
        t.set("parent", parent.get());
    } else {
        t.setNull("parent");
    }
    return t.get();
}

void writeLookup(Cache& c) {
    const uint32_t n = lookupEntries(c.tree.config().capacity);
    std::vector<int32_t> words(size_t{4} * (n + 1), 0);
    words[0] = static_cast<int32_t>(n - 1);
    for (uint32_t i = 1; i <= n; ++i) words[4 * i + 2] = words[4 * i + 3] = -1;
    for (const tilecache::Production& t : c.tree.readyTiles()) {
        uint32_t h = tilecache::lookupHash(t.id) & (n - 1);
        uint32_t probes = 0;
        while (words[4 * (h + 1) + 3] >= 0 && probes < n) {
            h = (h + 1) & (n - 1);
            ++probes;
        }
        if (probes >= n) break;
        int32_t* e = words.data() + 4 * (h + 1);
        e[0] = static_cast<int32_t>(t.id.x);
        e[1] = static_cast<int32_t>(t.id.y);
        const int32_t parent = t.id.level > 0 ? c.tree.slotOf(t.id.parent()) : -1;
        e[2] = static_cast<int32_t>(t.id.root | (t.id.level << 8)) | ((parent + 1) << 13);
        e[3] = static_cast<int32_t>(t.slot);
    }
    std::string err;
    c.lookup->write(0, words.data(), words.size() * sizeof(int32_t), &err);
}

void writeDrawList(Cache& c) {
    c.drawn = c.tree.drawSet();
    if (c.drawn.empty()) return;
    std::vector<int32_t> records(c.drawn.size() * kRecordInts, 0);
    for (size_t i = 0; i < c.drawn.size(); ++i) {
        const DrawTile& d = c.drawn[i];
        int32_t* r = records.data() + i * kRecordInts;
        r[0] = static_cast<int32_t>(d.slot);
        r[1] = d.parentSlot;
        r[2] = static_cast<int32_t>(d.id.root);
        r[3] = static_cast<int32_t>(d.id.level);
        r[4] = static_cast<int32_t>(d.id.x);
        r[5] = static_cast<int32_t>(d.id.y);
        r[6] = d.coarser[0] | (d.coarser[1] << 4) | (d.coarser[2] << 8) | (d.coarser[3] << 12);
        // (In 64ths: a view held still writes the same list, not uploaded again.)
        const float blend = std::round(d.blend * 64.0f) / 64.0f;
        std::memcpy(r + 7, &blend, sizeof(float));
        float f[8] = {};
        const double c[3] = {d.bounds.center.x, d.bounds.center.y, d.bounds.center.z};
        for (int k = 0; k < 3; ++k) {
            f[k] = static_cast<float>(c[k]);
            f[4 + k] = static_cast<float>(c[k] - static_cast<double>(f[k]));
        }
        f[3] = static_cast<float>(d.bounds.radius);
        std::memcpy(r + 8, f, sizeof(f));
    }
    // The buffer holds the last list written: the same one again (a view
    // that draws what it drew) is not uploaded.
    if (records == c.drawRecords) return;
    std::string err;
    c.drawList->write(0, records.data(), records.size() * sizeof(int32_t), &err);
    c.drawRecords = std::move(records);
}

// What the next batch may spend, from the milliseconds the frame leaves its
// refinement (Engine::refineBudgetMs: production runs in the gap after the
// frame's work) and what this cache's tiles cost.
void pace(Cache& c) {
    engine::Engine* eng = hostEngine();
    const double budget = eng ? eng->refineBudgetMs() : -1.0;
    c.spendMs = std::numeric_limits<double>::infinity();
    if (budget < 0.0) {
        c.batchSize = c.producePerUpdate;
        return;
    }
    if (c.tileMs <= 0.0) {
        c.batchSize = (c.producePerUpdate + 1) / 2;
        return;
    }
    c.wantMs = c.tree.pending() * c.tileMs;
    double total = 0.0;
    for (const Cache* o : s_live)
        if (!o->destroyed) total += o->wantMs;
    const double share = total > 0.0 ? budget * c.wantMs / total : 0.0;
    double dearest = c.tileMs;
    for (const double ms : c.levelMs) dearest = std::max(dearest, ms);
    c.credit = std::min(c.credit + share, share + dearest);
    c.spendMs = c.credit;
    c.batchSize = c.producePerUpdate;
}

// A retired batch's span into the cache's costs: the mean a tile, and each
// level in the batch toward its estimate scaled by how far the batch's
// estimates missed, by the share of the estimate the level held.
void timeBatch(Cache& c, const Cache::InFlight& f) {
    if (!f.span || !f.span->ready() || f.tiles.empty()) return;
    const double spanMs = f.span->ms();
    if (spanMs <= 0.0) return;
    const double n = static_cast<double>(f.tiles.size());
    constexpr double kKeep = 0.9;
    c.fitW = kKeep * c.fitW + 1.0;
    c.fitN = kKeep * c.fitN + n;
    c.fitM = kKeep * c.fitM + spanMs;
    c.fitNN = kKeep * c.fitNN + n * n;
    c.fitNM = kKeep * c.fitNM + n * spanMs;
    const double meanN = c.fitN / c.fitW, meanM = c.fitM / c.fitW;
    const double varN = c.fitNN / c.fitW - meanN * meanN;
    if (varN > 0.25) {
        const double slope = (c.fitNM / c.fitW - meanN * meanM) / varN;
        // A span that does not grow with its tiles is all overhead.
        c.batchMs = slope > 0.0 ? std::max(0.0, meanM - slope * meanN) : meanM;
    }
    // The tiles' share of the span; at least a tenth of it, whatever the fit.
    const double ms = std::max(spanMs - c.batchMs, 0.1 * spanMs);
    const double perTile = ms / n;
    if (c.tileMs <= 0.0) c.tileMs = perTile;
    std::vector<std::pair<uint32_t, double>> byLevel;   // level, its estimated ms in the batch
    double predicted = 0.0;
    for (const tilecache::Production& p : f.tiles) {
        const double est = c.costOf(p.id.level);
        predicted += est;
        auto it = std::find_if(byLevel.begin(), byLevel.end(), [&](const auto& e) { return e.first == p.id.level; });
        if (it == byLevel.end()) byLevel.push_back({p.id.level, est});
        else it->second += est;
    }
    if (!(predicted > 0.0)) return;
    const double scale = ms / predicted;
    for (const auto& [level, est] : byLevel) {
        if (level >= c.levelMs.size()) c.levelMs.resize(level + 1, -1.0);
        c.levelMs[level] = c.costOf(level) * std::pow(scale, 0.5 * est / predicted);
    }
    c.tileMs = 0.8 * c.tileMs + 0.2 * perTile;
}

// The batches the GPU has finished, ready: their slots logged on the layer
// pools (a texture array filled from one copies those alone, respecting
// selective layer invalidation masks), and the graphics queue told to wait
// for them before it reads any. True when any were.
bool retireBatches(Cache& c) {
    render::VulkanCompute* compute = engineCompute();
    bool any = false;
    std::vector<std::vector<uint32_t>> layerSlots(c.layers.size());
    while (!c.inFlight.empty() && (!compute || compute->backgroundComplete(c.inFlight.front().ticket))) {
        const Cache::InFlight& f = c.inFlight.front();
        for (const tilecache::Production& p : f.tiles) {
            c.tree.markReady(p.id);
            for (size_t i = 0; i < c.layers.size(); ++i) {
                if (f.layerMask.empty() || (i < f.layerMask.size() && f.layerMask[i]))
                    layerSlots[i].push_back(p.slot);
            }
        }
        if (compute) compute->acquireBackground(f.ticket);
        timeBatch(c, f);
        c.retiredBatchId = f.batchId;
        c.inFlight.pop_front();
        any = true;
    }
    for (size_t i = 0; i < c.layers.size(); ++i) {
        if (!layerSlots[i].empty())
            if (auto buffer = computeBufferOf(c.layers[i].pool))
                buffer->markLayers(layerSlots[i], c.tree.config().capacity);
    }
    return any;
}

void decorateCache(ev::ObjectBuilder& b) {
    b.def("update", 1, js_update);
    b.def("layer", 1, [](Value self, std::span<const Value> args) -> Value {
        const Cache* c = cacheOf(self, "TileCache.layer");
        const std::string name = args.empty() ? std::string() : ev::toUtf8(args[0]);
        for (const Layer& l : c->layers)
            if (l.name == name) return brokernel::api::bufferValue(l.pool);
        return ev::throwRangeError("TileCache.layer: no layer '" + name + "'");
    });
    b.def("clear", 0, [](Value self, std::span<const Value>) -> Value {
        Cache* c = cacheOf(self, "TileCache.clear");
        ++c->clearGen;
        c->tree.clear();
        c->drawn.clear();
        c->reports.clear();
        c->inFlight.clear();   // their slots are free; later batches run after them
        c->retiredBatchId = c->nextBatchId;
        c->invalidatedLayers.clear();
        writeLookup(*c);
        return ev::undefined();
    });
    b.def("destroy", 0, [](Value self, std::span<const Value>) -> Value {
        destroyCache(*cacheOf(self, "TileCache.destroy"));
        return ev::undefined();
    });
    b.def("refresh", 1, js_invalidate);
    b.def("invalidate", 1, js_invalidate);
    b.def("refreshRegion", 3, js_refreshRegion);
    b.accessor("stale", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(cacheOf(self, "TileCache.stale")->tree.stale()));
    });
    b.accessor("lookup", [](Value self, std::span<const Value>) -> Value {
        return brokernel::api::bufferValue(cacheOf(self, "TileCache.lookup")->lookup);
    });
    b.accessor("ranges", [](Value self, std::span<const Value>) -> Value {
        const Cache* c = cacheOf(self, "TileCache.ranges");
        return c->rangePool ? brokernel::api::bufferValue(c->rangePool) : ev::null();
    });
    b.accessor("detail", [](Value self, std::span<const Value>) -> Value {
        const Cache* c = cacheOf(self, "TileCache.detail");
        return c->detailPool ? brokernel::api::bufferValue(c->detailPool) : ev::null();
    });
    b.accessor("drawn", js_drawn);
    b.def("drawnNear", 2, js_drawnNear);
    b.accessor("drawList", [](Value self, std::span<const Value>) -> Value {
        return brokernel::api::bufferValue(cacheOf(self, "TileCache.drawList")->drawList);
    });
    b.accessor("drawCount", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(cacheOf(self, "TileCache.drawCount")->drawn.size()));
    });
    b.accessor("pending", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(cacheOf(self, "TileCache.pending")->tree.pending()));
    });
    b.accessor("wanted", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(cacheOf(self, "TileCache.wanted")->tree.wanted()));
    });
    b.accessor("resident", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(static_cast<double>(cacheOf(self, "TileCache.resident")->tree.resident()));
    });
    b.accessor("cells", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(cacheOf(self, "TileCache.cells")->cells);
    });
    b.accessor("capacity", [](Value self, std::span<const Value>) -> Value {
        return ev::fromDouble(cacheOf(self, "TileCache.capacity")->tree.config().capacity);
    });
    b.accessor("stats", [](Value self, std::span<const Value>) -> Value {
        const Cache* c = cacheOf(self, "TileCache.stats");
        const tilecache::Stats& s = c->tree.stats();
        ev::ObjectBuilder o;
        o.set("produced", static_cast<double>(s.produced));
        o.set("evicted", static_cast<double>(s.evicted));
        o.set("reportsInFlight", static_cast<double>(c->reports.size()));
        o.set("batchSize", static_cast<double>(c->batchSize));
        o.set("tileMs", c->tileMs);
        o.set("batchMs", c->batchMs);
        ev::ArrayBuilder levels(static_cast<uint32_t>(c->levelMs.size()));
        for (uint32_t i = 0; i < c->levelMs.size(); ++i) levels.set(i, c->levelMs[i]);
        o.set("levelMs", levels.get());
        return o.get();
    });
}

// Object.keys(obj): the layer table's names, in its own order.
std::vector<std::string> keysOf(Value obj) {
    const Rooted target(obj);
    const Rooted object(ev::globalValue("Object").value);
    const Rooted keys(ev::getProperty(object, "keys"));
    const Value arg = target;
    const ev::CallResult r = ev::call(keys, object, std::span<const Value>(&arg, 1));
    if (r.thrown) ev::throwValue(r.value);
    const Rooted arr(r.value);
    std::vector<std::string> out;
    const uint32_t n = clampLength(numberOr(arr, "length", 0));
    for (uint32_t i = 0; i < n; ++i) out.push_back(ev::toUtf8(ev::getElement(arr, i)));
    return out;
}

Value js_createCache(Value, std::span<const Value> args) {
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    if (!ev::isObject(opts)) return ev::throwTypeError("bro.tiles.createCache: takes an options object");
    const Rooted produce(ev::getProperty(opts, "produce"));
    if (!ev::isFunction(produce)) return ev::throwTypeError("bro.tiles.createCache: `produce(batch)` is a function");

    tilecache::Config cfg;
    const Rooted domain(ev::getProperty(opts, "domain"));
    const std::string type = ev::isObject(domain) ? ev::toUtf8(ev::getProperty(domain, "type")) : std::string();
    if (type == "plane") {
        cfg.domain.kind = tilecache::Domain::Kind::Plane;
        numbers(domain, "origin", cfg.domain.origin, 2);
        cfg.domain.size = numberOr(domain, "size", 1.0);
        double roots[2] = {1, 1};
        numbers(domain, "roots", roots, 2);
        if (!(cfg.domain.size > 0) || roots[0] < 1 || roots[1] < 1 || roots[0] * roots[1] > 255 ||
            roots[0] != std::floor(roots[0]) || roots[1] != std::floor(roots[1]))
            return ev::throwRangeError("bro.tiles.createCache: a plane has a positive size and 1 to 255 roots");
        cfg.domain.rootsX = static_cast<uint32_t>(roots[0]);
        cfg.domain.rootsY = static_cast<uint32_t>(roots[1]);
    } else if (type == "cubeSphere") {
        cfg.domain.kind = tilecache::Domain::Kind::CubeSphere;
        cfg.domain.radius = numberOr(domain, "radius", 1.0);
        double center[3] = {0, 0, 0};
        numbers(domain, "center", center, 3);
        cfg.domain.center = {center[0], center[1], center[2]};
        if (!(cfg.domain.radius > 0)) return ev::throwRangeError("bro.tiles.createCache: a cube-sphere has a positive radius");
    } else {
        return ev::throwTypeError("bro.tiles.createCache: domain.type is 'plane' or 'cubeSphere'");
    }
    cfg.tileSize = integer(opts, "tileSize", 64, 1, 4096);
    cfg.capacity = integer(opts, "capacity", 256, 1, 65536);
    cfg.maxLevel = integer(opts, "maxLevel", 16, 0, tilecache::TileId::kMaxLevel);
    cfg.maxHeight = numberOr(opts, "maxHeight", 0.0);
    cfg.minHeight = numberOr(opts, "minHeight", std::min(0.0, cfg.maxHeight));
    if (!(cfg.minHeight <= cfg.maxHeight))
        return ev::throwRangeError("bro.tiles.createCache: minHeight is at most maxHeight");
    cfg.pixelsPerCell = numberOr(opts, "pixelsPerCell", 2.0);
    if (!(cfg.pixelsPerCell > 0)) return ev::throwRangeError("bro.tiles.createCache: pixelsPerCell is positive");
    const bool detail = ev::toBool(ev::getProperty(opts, "detail"));
    cfg.pixelsPerDetail = detail ? numberOr(opts, "pixelsPerDetail", 1.0) : 0.0;
    if (detail && !(cfg.pixelsPerDetail > 0))
        return ev::throwRangeError("bro.tiles.createCache: pixelsPerDetail is positive");

    auto cache = std::make_unique<Cache>(cfg);
    cache->border = integer(opts, "border", 0, 0, 64);
    cache->cells = cfg.tileSize + 2 * cache->border;
    cache->producePerUpdate = integer(opts, "producePerUpdate", 8, 1, 65536);

    const Rooted layers(ev::getProperty(opts, "layers"));
    const std::vector<std::string> names = ev::isObject(layers) ? keysOf(layers) : std::vector<std::string>{};
    if (names.empty())
        return ev::throwTypeError("bro.tiles.createCache: `layers` names at least one layer: { name: bytesPerCell }");
    std::string err;
    for (const std::string& name : names) {
        Layer l;
        l.name = name;
        const double bytes = numberOr(layers, name.c_str(), 0);
        if (!(bytes >= 4 && bytes <= 4096) || std::fmod(bytes, 4) != 0)
            return ev::throwRangeError("bro.tiles.createCache: layer '" + name +
                                       "' has 4 to 4096 bytes a cell, a multiple of 4");
        l.cellBytes = static_cast<uint32_t>(bytes);
        l.tileBytes = static_cast<size_t>(cache->cells) * cache->cells * l.cellBytes;
        l.pool = createEngineBuffer(l.tileBytes * cfg.capacity, &err);
        if (!l.pool) return ev::throwError("bro.tiles.createCache: " + err);
        cache->layers.push_back(std::move(l));
    }
    cache->drawList = createEngineBuffer(static_cast<size_t>(cfg.capacity) * kRecordInts * sizeof(int32_t), &err);
    if (!cache->drawList) return ev::throwError("bro.tiles.createCache: " + err);
    cache->lookup = createEngineBuffer(size_t{16} * (lookupEntries(cfg.capacity) + 1), &err);
    if (!cache->lookup) return ev::throwError("bro.tiles.createCache: " + err);
    writeLookup(*cache);
    if (ev::toBool(ev::getProperty(opts, "ranges"))) {
        cache->rangePool = createEngineBuffer(size_t{8} * cfg.capacity, &err);
        if (!cache->rangePool) return ev::throwError("bro.tiles.createCache: " + err);
    }
    if (detail) {
        cache->detailPool = createEngineBuffer(size_t{4} * cfg.capacity, &err);
        if (!cache->detailPool) return ev::throwError("bro.tiles.createCache: " + err);
    }

    cache->table = createEngineBuffer(size_t{kTableWords} * sizeof(int32_t) * cache->producePerUpdate, &err);
    if (!cache->table) return ev::throwError("bro.tiles.createCache: " + err);
    cache->tableValue.set(brokernel::api::bufferValue(cache->table));

    // `produce` lives on the object, so the collector traces it with the cache.
    using CacheT = decltype(cache)::element_type;
    const Rooted obj(g_cacheClass.make(
        cache.release(), [](void* p) { delete static_cast<CacheT*>(p); }, ev::Finalize::Deferred));
    ev::setProperty(obj, "produce", produce);
    return obj;
}

} // namespace tiles_detail

void installTiles(engine::Engine& engine) {
    using namespace tiles_detail;
    // What the caches still owe their views, as perf.settle waits for it:
    // wanted tiles not produced, and height ranges and detail not read back
    // (the tree refines a tile's selection by them).
    HostContext& ctx = hostContext();
    if (!ctx.engine) ctx.engine = &engine;
    if (ctx.tilesReportingEngine != &engine) {
        ctx.tilesReportingEngine = &engine;
        engine.addPendingWorkSource([](std::vector<std::string>& out) {
            uint32_t pending = 0, reports = 0;
            for (const Cache* c : s_live) {
                if (c->destroyed) continue;
                pending += c->tree.pending();
                reports += static_cast<uint32_t>(c->reports.size());
            }
            if (pending > 0) out.push_back("tiles: " + std::to_string(pending) + " wanted not produced");
            if (reports > 0) out.push_back("tiles: " + std::to_string(reports) + " batch reports in flight");
        });
    }
    brokernel::api::registerHostModule("tiles", tilecache::tilesModuleSource());
    g_cacheClass.install("TileCache", 0, nullptr, decorateCache, /*global=*/false);
    const auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    const Rooted broObj(bro.value);
    ev::ObjectBuilder tiles;
    tiles.def("createCache", 1, js_createCache);
    tiles.accessor(
        "module",
        [](Value, std::span<const Value>) -> Value {
            return ev::fromUtf8(tilecache::tilesModuleSource());
        },
        nullptr);
    ev::setProperty(broObj, "tiles", tiles.get());
}

} // namespace bro::bronze_host
