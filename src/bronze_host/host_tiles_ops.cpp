#include "bronze_host/host_tiles_internal.h"

#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_rooted.h"
#include "embed/embed_object_builder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host::tiles_detail {

namespace ev = bronze::embed;
using Value = bronze::Value;
using tilecache::DrawTile;

Value js_update(Value self, std::span<const Value> args) {
    if (render::VulkanCompute* compute = engineCompute(); compute && compute->inBackground())
        return ev::throwTypeError("TileCache.update: inside bro.kernel.background (production runs there already)");
    Cache* c = cacheOf(self, "TileCache.update");
    if (c->inUpdate) return ev::throwTypeError("TileCache.update: re-entrant update");
    struct InUpdateGuard {
        Cache* c;
        ~InUpdateGuard() { c->inUpdate = false; }
    } updateGuard{c};
    c->inUpdate = true;
    const uint64_t startGen = c->clearGen;
    const Rooted selfRoot(self);
    const Rooted view(args.empty() ? ev::undefined() : args[0]);
    double pos[3];
    if (!ev::isObject(view) || !numbers(view, "position", pos, 3))
        return ev::throwTypeError("TileCache.update: takes { position: [x, y, z], fov, viewportHeight }");
    const double fovDeg = std::clamp(numberOr(view, "fov", 60.0), 1.0, 179.0);
    const double height = numberOr(view, "viewportHeight", 1080.0);
    tilecache::View v;
    v.position = {pos[0], pos[1], pos[2]};
    const double tanHalf = std::tan(fovDeg * 3.14159265358979323846 / 360.0);
    v.projScale = height / (2.0 * tanHalf);
    double fwd[3], up[3] = {0, 1, 0};
    if (numbers(view, "forward", fwd, 3)) {
        numbers(view, "up", up, 3);
        auto unit = [](tilecache::Vec3d a) {
            const double l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
            return l > 0 ? tilecache::Vec3d{a.x / l, a.y / l, a.z / l} : a;
        };
        auto cross = [](const tilecache::Vec3d& a, const tilecache::Vec3d& b) {
            return tilecache::Vec3d{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
        };
        v.forward = unit({fwd[0], fwd[1], fwd[2]});
        v.right = unit(cross(v.forward, {up[0], up[1], up[2]}));
        v.up = cross(v.right, v.forward);
        v.tanHalfY = tanHalf;
        v.tanHalfX = tanHalf * numberOr(view, "viewportWidth", height * 16.0 / 9.0) / height;
        v.frustum = true;
    }
    // focus: [{ position, radius, cell }]: places wanted whatever is seen.
    const Rooted focus(ev::getProperty(view, "focus"));
    if (ev::isObject(focus)) {
        const uint32_t n = clampLength(numberOr(focus, "length", 0));
        for (uint32_t i = 0; i < n; ++i) {
            const Rooted f(ev::getElement(focus, i));
            double fp[3];
            if (!ev::isObject(f) || !numbers(f, "position", fp, 3))
                return ev::throwTypeError("TileCache.update: a focus is { position: [x, y, z], radius, cell }");
            const double radius = numberOr(f, "radius", 0), cell = numberOr(f, "cell", 0);
            if (!(radius >= 0) || !(cell > 0))
                return ev::throwRangeError("TileCache.update: a focus's radius is >= 0 and its cell > 0");
            v.focus.push_back({{fp[0], fp[1], fp[2]}, radius, cell});
        }
    }
    // Ready first: a batch's reports come back with it, and the tree takes
    // them for a ready tile.
    const bool retired = retireBatches(*c);
    collectReports(*c);
    const uint32_t dropped = c->tree.select(v);

    pace(*c);
    const Cache* costs = c;
    const std::vector<tilecache::Production> batch =
        std::isfinite(c->spendMs)
            ? c->tree.takeProductions(c->batchSize, c->spendMs, [costs](uint32_t level) { return costs->costOf(level); })
            : c->tree.takeProductions(c->batchSize);
    for (const tilecache::Production& p : batch)
        if (std::isfinite(c->spendMs)) c->credit -= c->costOf(p.id.level);

    // Check whether all tiles in the batch are in-place refreshes of ready slots.
    bool allRefresh = !batch.empty();
    for (const tilecache::Production& p : batch) {
        if (c->tree.slotOf(p.id) != static_cast<int32_t>(p.slot)) {
            allRefresh = false;
            break;
        }
    }
    const bool selective = allRefresh && !c->invalidatedLayers.empty();
    std::vector<std::string> activeLayers;
    std::vector<bool> batchMask;
    if (selective) {
        activeLayers = c->invalidatedLayers;
        batchMask.resize(c->layers.size(), false);
        for (size_t i = 0; i < c->layers.size(); ++i)
            batchMask[i] = std::find(activeLayers.begin(), activeLayers.end(), c->layers[i].name) != activeLayers.end();
    } else {
        activeLayers.reserve(c->layers.size());
        for (const Layer& l : c->layers) activeLayers.push_back(l.name);
    }
    if (!batch.empty() && c->tree.stale() == 0) c->invalidatedLayers.clear();

    render::VulkanCompute* compute = engineCompute();
    // The lookup without the tiles whose slots the batch takes (or that
    // select dropped out of date), before the batch: its work waits for what
    // is submitted before it, so no ray reads a slot as it is rewritten.
    if (retired || dropped || !batch.empty()) writeLookup(*c);
    std::shared_ptr<render::ComputeSpan> span;
    if (!batch.empty() && compute) {
        compute->beginBackground();
        span = compute->beginSpan();
    }
    if (!batch.empty()) {
        std::string err;
        // A producer that writes no range or detail leaves NaN, which is no
        // report: a slot's last tile's must not stand in for it. Skip wiping
        // during a selective layer refresh so existing height ranges stay intact.
        if (!selective) {
            std::vector<uint32_t> slots;
            slots.reserve(batch.size());
            for (const tilecache::Production& p : batch) slots.push_back(p.slot);
            std::sort(slots.begin(), slots.end());
            slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
            auto wipePool = [&](const std::shared_ptr<brokernel::api::GpuBuffer>& pool, size_t floatsPerSlot) {
                if (!pool || slots.empty()) return;
                const float nan = std::numeric_limits<float>::quiet_NaN();
                std::vector<float> nans;
                size_t i = 0;
                while (i < slots.size()) {
                    size_t j = i + 1;
                    while (j < slots.size() && slots[j] == slots[j - 1] + 1) ++j;
                    const size_t runSlots = j - i;
                    nans.assign(runSlots * floatsPerSlot, nan);
                    pool->write(static_cast<size_t>(slots[i]) * floatsPerSlot * sizeof(float),
                                nans.data(), nans.size() * sizeof(float), &err);
                    i = j;
                }
            };
            wipePool(c->rangePool, 2);
            wipePool(c->detailPool, 1);
        }
        // The batch on the GPU, for kernels that produce it in one dispatch.
        const tilecache::Domain& d = c->tree.config().domain;
        std::vector<int32_t> records(batch.size() * kTableWords, 0);
        for (size_t i = 0; i < batch.size(); ++i) {
            const tilecache::Production& p = batch[i];
            int32_t* r = records.data() + i * kTableWords;
            const tilecache::Domain::Frame f = d.frame(p.id);
            const tilecache::Bounds b = c->tree.bounds(p.id);
            const TileAnchor a = anchorOf(d, f, b.center);
            const int32_t ints[8] = {static_cast<int32_t>(p.slot), p.parentSlot, static_cast<int32_t>(p.id.root),
                                     static_cast<int32_t>(p.id.level), static_cast<int32_t>(p.id.x),
                                     static_cast<int32_t>(p.id.y), static_cast<int32_t>(p.id.x & 1u),
                                     static_cast<int32_t>(p.id.y & 1u)};
            std::copy(std::begin(ints), std::end(ints), r);
            const float floats[28] = {a.base[0], a.base[1], a.base[2], static_cast<float>(d.tileExtent(p.id)),
                                      a.lost[0], a.lost[1], a.lost[2], static_cast<float>(b.radius),
                                      static_cast<float>(f.du.x), static_cast<float>(f.du.y), static_cast<float>(f.du.z), 0.0f,
                                      static_cast<float>(f.dv.x), static_cast<float>(f.dv.y), static_cast<float>(f.dv.z), 0.0f,
                                      a.dirHi[0], a.dirHi[1], a.dirHi[2], 0.0f,
                                      a.dirLo[0], a.dirLo[1], a.dirLo[2], 0.0f,
                                      a.point[0], a.point[1], a.point[2], 0.0f};
            std::memcpy(r + 8, floats, sizeof(floats));
        }
        c->table->write(0, records.data(), records.size() * sizeof(int32_t), &err);

        ev::ArrayBuilder tiles(batch.size());
        for (size_t i = 0; i < batch.size(); ++i) tiles.set(static_cast<uint32_t>(i), tileObject(*c, batch[i]));
        ev::ArrayBuilder layersArr(activeLayers.size());
        for (size_t i = 0; i < activeLayers.size(); ++i)
            layersArr.set(static_cast<uint32_t>(i), activeLayers[i]);
        ev::ObjectBuilder b;
        b.set("count", static_cast<double>(batch.size()));
        b.set("tiles", tiles.get());
        b.set("table", c->tableValue.get());
        b.set("layers", layersArr.get());
        b.def("hasLayer", 1, [](Value bSelf, std::span<const Value> hargs) -> Value {
            if (hargs.empty()) return ev::fromBool(false);
            const std::string want = ev::toUtf8(hargs[0]);
            const Rooted arr(ev::getProperty(bSelf, "layers"));
            if (!ev::isObject(arr)) return ev::fromBool(false);
            const uint32_t n = clampLength(numberOr(arr, "length", 0));
            for (uint32_t i = 0; i < n; ++i)
                if (ev::toUtf8(ev::getElement(arr, i)) == want) return ev::fromBool(true);
            return ev::fromBool(false);
        });
        const Rooted arg(b.get());
        const Rooted produce(ev::getProperty(selfRoot, "produce"));
        const Value argv = arg;
        const ev::CallResult r = ev::call(produce, selfRoot, std::span<const Value>(&argv, 1));
        if (r.thrown) {
            // The batch stays missing; the next update offers it again.
            const Rooted thrown(r.value);
            if (!c->destroyed && c->clearGen == startGen) {
                if (selective && c->invalidatedLayers.empty()) c->invalidatedLayers = activeLayers;
                for (const tilecache::Production& p : batch) c->tree.abandon(p.id);
                writeDrawList(*c);
            }
            if (compute && compute->inBackground()) compute->endBackground();
            return ev::throwValue(thrown);
        }
        if (c->destroyed || c->clearGen != startGen) {
            if (compute && compute->inBackground()) compute->endBackground();
            return ev::fromDouble(0.0);
        }
    }
    const uint64_t batchId = !batch.empty() ? ++c->nextBatchId : 0;
    if ((c->rangePool || c->detailPool) && !batch.empty()) {
        std::vector<tilecache::Production> bySlot = batch;
        std::sort(bySlot.begin(), bySlot.end(),
                  [](const tilecache::Production& a, const tilecache::Production& b) { return a.slot < b.slot; });
        Cache::Report rb;
        rb.batchId = batchId;
        bool okSlices = true;
        size_t i = 0;
        while (i < bySlot.size()) {
            const uint32_t first = bySlot[i].slot;
            uint32_t last = first;
            size_t j = i + 1;
            while (j < bySlot.size() && bySlot[j].slot - last <= 8) {
                last = bySlot[j].slot;
                ++j;
            }
            Cache::ReportSlice sl;
            sl.firstSlot = first;
            sl.count = last - first + 1;
            sl.tiles.assign(bySlot.begin() + static_cast<std::ptrdiff_t>(i),
                            bySlot.begin() + static_cast<std::ptrdiff_t>(j));
            if (c->rangePool) sl.ranges = engineReadLater(c->rangePool, size_t{8} * first, size_t{8} * sl.count);
            if (c->detailPool) sl.detail = engineReadLater(c->detailPool, size_t{4} * first, size_t{4} * sl.count);
            if ((c->rangePool && !sl.ranges) || (c->detailPool && !sl.detail)) {
                okSlices = false;
                break;
            }
            rb.slices.push_back(std::move(sl));
            i = j;
        }
        if (okSlices && !rb.slices.empty()) c->reports.push_back(std::move(rb));
    }
    if (!batch.empty()) {
        // Ready once the GPU has done it (retireBatches, a later update).
        Cache::InFlight f;
        f.tiles = batch;
        f.layerMask = std::move(batchMask);
        f.batchId = batchId;
        if (span) compute->endSpan(*span);
        f.span = std::move(span);
        f.ticket = compute ? compute->endBackground() : 0;
        c->inFlight.push_back(std::move(f));
    }
    writeDrawList(*c);
    return ev::fromDouble(static_cast<double>(batch.size()));
}

static Value drawnTiles(const Cache* c, const std::vector<uint32_t>* only) {
    const uint32_t n = static_cast<uint32_t>(only ? only->size() : c->drawn.size());
    ev::ArrayBuilder out(n);
    for (uint32_t i = 0; i < n; ++i) {
        const DrawTile& d = c->drawn[only ? (*only)[i] : i];
        ev::ObjectBuilder t;
        t.set("root", d.id.root);
        t.set("level", d.id.level);
        t.set("x", d.id.x);
        t.set("y", d.id.y);
        t.set("slot", d.slot);
        t.set("parentSlot", d.parentSlot);
        ev::ArrayBuilder coarser(4);
        for (uint32_t e = 0; e < 4; ++e) coarser.set(e, static_cast<uint32_t>(d.coarser[e]));
        t.set("coarser", coarser.get());
        t.set("blend", d.blend);
        t.set("center", vec3(d.bounds.center));
        t.set("radius", d.bounds.radius);
        const tilecache::HeightRange r = c->tree.range(d.id);
        ev::ArrayBuilder range(2);
        range.set(0, r.lo);
        range.set(1, r.hi);
        t.set("range", range.get());
        out.set(i, t.get());
    }
    return out.get();
}

Value js_drawn(Value self, std::span<const Value>) { return drawnTiles(cacheOf(self, "TileCache.drawn"), nullptr); }

// drawnNear([x, y, z], reach): the drawn tiles whose footprint on the base
// surface (the bounding sphere less its height range) comes within `reach`
// of the point.
Value js_drawnNear(Value self, std::span<const Value> args) {
    const Cache* c = cacheOf(self, "TileCache.drawnNear");
    const Rooted pointArg(args.empty() ? ev::undefined() : args[0]);
    const double reach = args.size() > 1 && ev::isNumber(args[1]) ? ev::toDouble(args[1]) : -1.0;
    double p[3];
    bool ok = ev::isObject(pointArg);
    for (uint32_t k = 0; ok && k < 3; ++k) {
        const Value v = ev::getElement(pointArg, k);
        ok = ev::isNumber(v);
        if (ok) p[k] = ev::toDouble(v);
    }
    if (!ok || !(reach >= 0)) return ev::throwTypeError("TileCache.drawnNear: takes [x, y, z] and a reach >= 0");
    const bool plane = c->tree.config().domain.kind == tilecache::Domain::Kind::Plane;
    std::vector<uint32_t> near;
    for (uint32_t i = 0; i < c->drawn.size(); ++i) {
        const DrawTile& d = c->drawn[i];
        const tilecache::HeightRange r = c->tree.range(d.id);
        const double h = std::max(std::abs(r.lo), std::abs(r.hi));
        const double foot = plane ? std::sqrt(std::max(0.0, d.bounds.radius * d.bounds.radius - h * h))
                                  : std::max(0.0, d.bounds.radius - h);
        const double dx = p[0] - d.bounds.center.x, dy = p[1] - d.bounds.center.y, dz = p[2] - d.bounds.center.z;
        const double lim = foot + reach;
        if (dx * dx + dy * dy + dz * dz <= lim * lim) near.push_back(i);
    }
    return drawnTiles(c, &near);
}

// The layers a refresh names (a layer name or an array of them; absent: all)
// into c->invalidatedLayers, or an exception value for a bad argument.
static std::optional<Value> takeRefreshLayers(Cache* c, Value arg, const char* what) {
    if (ev::isNull(arg) || ev::isUndefined(arg)) {
        c->invalidatedLayers.clear();
        return std::nullopt;
    }
    std::vector<std::string> wanted;
    auto addLayer = [&](const std::string& name) -> bool {
        bool found = false;
        for (const Layer& l : c->layers) {
            if (l.name == name) {
                found = true;
                break;
            }
        }
        if (!found) return false;
        if (std::find(wanted.begin(), wanted.end(), name) == wanted.end())
            wanted.push_back(name);
        return true;
    };
    if (ev::isString(arg)) {
        const std::string name = ev::toUtf8(arg);
        if (!addLayer(name))
            return ev::throwRangeError(std::string(what) + ": no layer '" + name + "'");
    } else if (ev::isObject(arg)) {
        const Rooted arr(arg);
        const uint32_t n = clampLength(numberOr(arr, "length", 0));
        for (uint32_t i = 0; i < n; ++i) {
            const std::string name = ev::toUtf8(ev::getElement(arr, i));
            if (!addLayer(name))
                return ev::throwRangeError(std::string(what) + ": no layer '" + name + "'");
        }
    } else {
        return ev::throwTypeError(std::string(what) + ": layers must be a layer name or array of layer names");
    }
    c->invalidatedLayers = std::move(wanted);
    return std::nullopt;
}

Value js_invalidate(Value self, std::span<const Value> args) {
    Cache* c = cacheOf(self, "TileCache.invalidate");
    if (auto err = takeRefreshLayers(c, args.empty() ? ev::undefined() : args[0], "TileCache.invalidate")) return *err;
    c->tree.refresh();
    return ev::undefined();
}

// refreshRegion(center [x, y, z], radius, layers?): refresh() for the tiles
// whose bounds meet the sphere alone.
Value js_refreshRegion(Value self, std::span<const Value> args) {
    Cache* c = cacheOf(self, "TileCache.refreshRegion");
    if (args.size() < 2 || !ev::isObject(args[0]))
        return ev::throwTypeError("TileCache.refreshRegion: (center [x, y, z], radius, layers?)");
    const Rooted ctr(args[0]);
    const Rooted radArg(args[1]);
    const Rooted layersArg(args.size() > 2 ? args[2] : ev::undefined());
    const auto num = [](Value v) { return ev::isNumber(v) ? ev::toDouble(v) : std::nan(""); };
    const tilecache::Vec3d center{num(ev::getElement(ctr, 0)), num(ev::getElement(ctr, 1)), num(ev::getElement(ctr, 2))};
    const double radius = num(radArg);
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) || !(radius >= 0))
        return ev::throwRangeError("TileCache.refreshRegion: center and radius must be finite, radius >= 0");
    if (auto err = takeRefreshLayers(c, layersArg, "TileCache.refreshRegion")) return *err;
    c->tree.refreshRegion(center, radius);
    return ev::undefined();
}

}  // namespace bro::bronze_host::tiles_detail
