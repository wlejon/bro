// Label placing, the whole globe, datums and tilesets for script
// (docs/geo-map-api.js).

#include "geo/bind/geo_more.h"

#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "geo/globe.h"
#include "geo/labels.h"

#include <algorithm>

namespace bro::bronze_host {

using geo::LabelPlacer;
using geo::Paths;
using geo::Pt;

namespace {

HostClass g_labelsClass;

LabelPlacer& selfLabels(Value v) {
    auto* p = static_cast<LabelPlacer*>(g_labelsClass.unwrap(v));
    if (!p) ev::throwTypeError("bro.geo: not a GeoLabelPlacer");
    return *p;
}

/// The object `GeoProjection.runs` answers.
Paths runsAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    if (!ev::isObject(v)) ev::throwTypeError("bro.geo: what GeoProjection.runs gives is needed");
    const Value parts[2] = {ev::getProperty(v, "xy"), ev::getProperty(v, "starts")};
    Paths p;
    const std::vector<double> xy = geoNumbersAt(parts, 0);
    std::vector<uint32_t> starts, kinds;
    const bool ok = readU32Vector(parts[1], starts) && readU32Vector(ev::getProperty(v, "kinds"), kinds);
    if (!ok || starts.size() != kinds.size() + 1 || starts[0] != 0 || starts.back() * size_t{2} != xy.size() || !std::is_sorted(starts.begin(), starts.end()))
        ev::throwTypeError("bro.geo: what GeoProjection.runs gives is needed");
    for (size_t k = 0; k + 1 < xy.size(); k += 2) p.pts.push_back({xy[k], xy[k + 1]});
    p.at = std::move(starts);
    p.kind.assign(kinds.begin(), kinds.end());
    return p;
}

void decorateLabels(ObjectBuilder& b) {
    b.def("avoid", 1, [](Value v, std::span<const Value> a) -> Value {
        selfLabels(v).avoid(geoBoxAt(a, 0));
        return ev::undefined();
    });
    b.def("take", 1, [](Value v, std::span<const Value> a) -> Value { return ev::fromBool(selfLabels(v).take(geoBoxAt(a, 0))); });
    // along(runs, advances, height, repeat, turn): for each place, x, y and angle of each glyph.
    b.def("along", 5, [](Value v, std::span<const Value> a) -> Value {
        const Paths p = runsAt(a, 0);
        std::vector<float> advances;
        if (!readFloatVector(argAt(a, 1), advances)) ev::throwTypeError("GeoLabelPlacer.along: the glyphs' widths are needed");
        LabelPlacer::LineAsk ask;
        ask.advances = advances;
        ask.height = std::max(1.0, numAt(a, 2));
        ask.repeat = numAt(a, 3);
        if (hasArg(a, 4)) ask.turn = numAt(a, 4);
        const auto placed = selfLabels(v).along(p, ask);
        return hostArrayOf(placed.size(), [&](size_t i) -> Value {
            std::vector<double> n;
            for (const auto& g : placed[i]) n.insert(n.end(), {g.x, g.y, g.angle});
            return geoFloat64(n);
        });
    });
    // within(runs, sizes): [x, y, which size], or null.
    b.def("within", 2, [](Value v, std::span<const Value> a) -> Value {
        const Paths p = runsAt(a, 0);
        const std::vector<double> n = geoNumbersAt(a, 1);
        std::vector<LabelPlacer::Size> sizes;
        for (size_t i = 0; i + 1 < n.size(); i += 2) sizes.push_back({n[i], n[i + 1]});
        const auto put = selfLabels(v).within(p, sizes);
        if (!put) return ev::null();
        const double out[3] = {put->at.x, put->at.y, static_cast<double>(put->size)};
        return hostArrayOf(3, [&](size_t i) -> Value { return ev::fromDouble(out[i]); });
    });
}

Value labels(Value, std::span<const Value> a) { return g_labelsClass.createInstance(std::make_unique<LabelPlacer>(geoBoxAt(a, 0), numAt(a, 1))); }

Value foldFn(Value, std::span<const Value> a) { return makeGeoLayer(geo::fold(geoLayerAt(a, 0).l)); }
Value globeBufferFn(Value, std::span<const Value> a) { return makeGeoLayer(geo::globeBuffer(geoLayerAt(a, 0).l, numAt(a, 1), hasArg(a, 2) ? satCast<int>(numAt(a, 2)) : 16)); }
Value transformAt(Value, std::span<const Value> a) { return makeGeoLayer(geo::reprojectAt(geoLayerAt(a, 0).l, satCast<int>(numAt(a, 1)), numAt(a, 2))); }
Value transformPointAt(Value, std::span<const Value> a) {
    return geoPair(geo::reprojectAt(geoPointAt(a, 0), satCast<int>(numAt(a, 1)), satCast<int>(numAt(a, 2)), numAt(a, 3)));
}

// writeTiles(layers, min zoom, max zoom, detail, most, name, more metadata)
Value writeTiles(Value, std::span<const Value> a) {
    geo::TilesetOptions o;
    o.minZoom = satCast<int>(numAt(a, 1)), o.maxZoom = satCast<int>(numAt(a, 2));
    o.detail = std::max(0.0, numAt(a, 3));
    o.most = std::max(1u, u32At(a, 4));
    o.name = geoTextAt(a, 5), o.metadata = geoTextAt(a, 6);
    const auto layers = geoLayersAt(a, 0);
    return makeUint8Array(geo::writePmTiles(layers, o));
}

}  // namespace

void installGeoMap(ObjectBuilder& b) {
    g_labelsClass.install("GeoLabelPlacer", 0, [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("GeoLabelPlacer: use bro.geo.labelPlacer"); }, decorateLabels, /*global=*/false);
    b.def("labels", 2, labels);
    b.def("fold", 1, foldFn);
    b.def("globeBuffer", 3, globeBufferFn);
    b.def("transformAt", 3, transformAt);
    b.def("transformPointAt", 4, transformPointAt);
    b.def("writeTiles", 7, writeTiles);
}

}  // namespace bro::bronze_host
