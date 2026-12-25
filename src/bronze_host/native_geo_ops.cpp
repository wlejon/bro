// bro.geo's geometry: measures, coordinate systems, overlays, searches, joins,
// and shapes made from points and grids.

#include "bronze_host/native_geo.h"

#include "bronze_host/host_values.h"
#include "geo/crs.h"
#include "geo/measure.h"
#include "geo/overlay.h"
#include "geo/surface.h"
#include "geo/topology.h"

#include <algorithm>

namespace bro::bronze_host {

using geo::Cell;
using geo::Layer;
using geo::Part;
using geo::Pt;

namespace {

Value distanceFn(Value, std::span<const Value> a) {
    const Pt p = geoPointAt(a, 0), q = geoPointAt(a, 1);
    return ev::fromDouble(boolAt(a, 2) ? geo::geodesic(p, q) : geo::distance(p, q));
}
Value bearingFn(Value, std::span<const Value> a) { return ev::fromDouble(geo::bearing(geoPointAt(a, 0), geoPointAt(a, 1))); }
Value destinationFn(Value, std::span<const Value> a) {
    Pt p = geo::destination(geoPointAt(a, 0), numAt(a, 1), numAt(a, 2));
    if (p.x > 180 || p.x < -180) p.x = std::remainder(p.x, 360.0);
    return geoPair(p);
}
Value betweenFn(Value, std::span<const Value> a) { return geoPair(geo::between(geoPointAt(a, 0), geoPointAt(a, 1), numAt(a, 2))); }

// measure(layer, what): a number, or two or four of them, for each feature.
Value measure(Value, std::span<const Value> a) {
    const Layer& l = geoLayerAt(a, 0).l;
    const std::string what = geoTextAt(a, 1);
    std::vector<double> out;
    for (size_t f = 0; f < l.size(); ++f) {
        if (what == "area") out.push_back(geo::featureArea(l, f));
        else if (what == "length") out.push_back(geo::featureLength(l, f));
        else if (what == "bounds") {
            const geo::Box b = l.box(f);
            for (const double v : {b.x0, b.y0, b.x1, b.y1}) out.push_back(b.empty() ? geo::kNaN : v);
        } else {
            const Pt p = l.firstPart(f) == l.endPart(f) ? Pt{geo::kNaN, geo::kNaN} : what == "label" ? geo::labelPoint(l, f) : geo::featureCentroid(l, f);
            out.push_back(p.x);
            out.push_back(p.y);
        }
    }
    return geoFloat64(out);
}

geo::Crs crsAt(std::span<const Value> a, size_t i) {
    geo::Crs c;
    if (hasArg(a, i) && ev::isString(a[i])) {
        if (!geo::crsOfWkt(ev::toUtf8(a[i]), c)) ev::throwRangeError("bro.geo: the WKT is of a coordinate system that is not known");
        return c;
    }
    const int code = satCast<int>(numAt(a, i));
    if (!geo::crsOf(code, c)) ev::throwRangeError("bro.geo: EPSG:" + std::to_string(code) + " is not known (bro.geo.crsList())");
    return c;
}

Value transform(Value, std::span<const Value> a) {
    const int to = satCast<int>(numAt(a, 1));
    crsAt(a, 1);
    const Layer& l = geoLayerAt(a, 0).l;
    if (!l.epsg) ev::throwTypeError("bro.geo.transform: the layer is on a plane of its own; say which system it is in with bro.geo.withCrs");
    return makeGeoLayer(geo::reproject(l, to));
}
Value transformPoint(Value, std::span<const Value> a) {
    const Pt p = geoPointAt(a, 0);
    return geoPair(geo::CrsPath(crsAt(a, 1), crsAt(a, 2))(p));
}
Value crsList(Value, std::span<const Value>) {
    const auto all = geo::knownCrs();
    return hostArrayOf(all.size(), [&](size_t i) -> Value {
        ObjectBuilder o;
        o.set("code", all[i].first);
        o.set("name", all[i].second);
        return o.get();
    });
}

// ---- layers from layers ----------------------------------------------------------

Value simplifyFn(Value, std::span<const Value> a) {
    geo::SimplifyOptions o;
    o.tolerance = numAt(a, 1);
    if (hasArg(a, 2)) o.keep = numAt(a, 2);
    return makeGeoLayer(geo::simplify(geoLayerAt(a, 0).l, o));
}
Value bordersFn(Value, std::span<const Value> a) {
    const std::string w = geoTextAt(a, 1);
    return makeGeoLayer(geo::borders(geoLayerAt(a, 0).l, w == "inner" ? geo::Borders::Inner : w == "outer" ? geo::Borders::Outer : geo::Borders::All));
}
Value clipFn(Value, std::span<const Value> a) { return makeGeoLayer(geo::clip(geoLayerAt(a, 0).l, geoLayerAt(a, 1).l, boolAt(a, 2))); }
Value intersectFn(Value, std::span<const Value> a) {
    return makeGeoLayer(geo::intersect(geoLayerAt(a, 0).l, geoLayerAt(a, 1).l, hasArg(a, 2) ? geoTextAt(a, 2) : ""));
}
Value dissolveFn(Value, std::span<const Value> a) { return makeGeoLayer(geo::dissolve(geoLayerAt(a, 0).l, hasArg(a, 1) ? geoTextAt(a, 1) : "")); }
Value repairFn(Value, std::span<const Value> a) { return makeGeoLayer(geo::repair(geoLayerAt(a, 0).l)); }
Value bufferFn(Value, std::span<const Value> a) {
    return makeGeoLayer(geo::buffer(geoLayerAt(a, 0).l, numAt(a, 1), hasArg(a, 2) ? satCast<int>(numAt(a, 2)) : 16));
}

// ---- searches --------------------------------------------------------------------

Value sortedNumbers(std::vector<uint32_t> v) {
    std::sort(v.begin(), v.end());
    return makeUint32Array(v);
}
Value at(Value, std::span<const Value> a) {
    std::vector<uint32_t> out;
    geoLayerAt(a, 0).where().at(geoPointAt(a, 1), [&](uint32_t f) { out.push_back(f); });
    return sortedNumbers(std::move(out));
}
Value search(Value, std::span<const Value> a) {
    std::vector<uint32_t> out;
    geoLayerAt(a, 0).tree().query(geoBoxAt(a, 1), [&](uint32_t f) { out.push_back(f); });
    return sortedNumbers(std::move(out));
}

struct Near {
    uint32_t feature;
    double distance;
    Pt at;
};
std::vector<Near> nearestTo(GeoLayer& g, Pt p, size_t count, double within) {
    std::vector<Near> out;
    const bool globe = g.l.geographic();
    g.tree().nearest([&](const geo::Box& b) { return geo::toBox(p, b, globe); }, [&](uint32_t f) { return geo::featureDistance(g.l, f, p); },
                     [&](uint32_t f, double d) {
                         if (!(d <= within) || out.size() >= count) return false;
                         Near n{f, d, {}};
                         geo::featureDistance(g.l, f, p, &n.at);
                         out.push_back(n);
                         return out.size() < count;
                     });
    return out;
}
Value nearest(Value, std::span<const Value> a) {
    const auto found = nearestTo(geoLayerAt(a, 0), geoPointAt(a, 1), satCast<uint32_t>(hasArg(a, 2) ? numAt(a, 2) : 1), hasArg(a, 3) ? numAt(a, 3) : geo::kInf);
    return hostArrayOf(found.size(), [&](size_t i) -> Value {
        ObjectBuilder o;
        o.set("index", found[i].feature);
        o.set("distance", found[i].distance);
        o.set("point", geoPair(found[i].at));
        return o.get();
    });
}

/// Where a feature is for a join: a point itself, or a point well inside.
Pt placeOf(const Layer& l, size_t f) {
    const size_t p = l.firstPart(f);
    if (p == l.endPart(f)) return {geo::kNaN, geo::kNaN};
    if (l.kinds[p] == Part::Points) return l.part(p)[0];
    return l.kinds[p] == Part::Line ? geo::featureCentroid(l, f) : geo::labelPoint(l, f);
}
void sameSystem(const Layer& a, const Layer& b) {
    if (a.epsg != b.epsg && !(a.geographic() && b.geographic())) geo::fail("the layers are in different coordinate systems");
}

// join(layer, places, prefix, within): with the properties of the first of
// `places` each feature is in, or with `within` the nearest that is so near.
Value join(Value, std::span<const Value> a) {
    const Layer& l = geoLayerAt(a, 0).l;
    GeoLayer& by = geoLayerAt(a, 1);
    sameSystem(l, by.l);
    const std::string prefix = hasArg(a, 2) ? geoTextAt(a, 2) : "";
    const double within = hasArg(a, 3) ? numAt(a, 3) : -1;
    Layer out = l.shell();
    for (const geo::Column& c : by.l.cols)
        if (!out.find(prefix + c.name)) out.cols.emplace_back().name = prefix + c.name;
    for (size_t f = 0; f < l.size(); ++f) {
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) out.copyPart(l, p);
        out.copyCells(l, f);
        const Pt at = placeOf(l, f);
        if (!std::isnan(at.x)) {
            uint32_t found = ~0u;
            by.where().at(at, [&](uint32_t g) { found = std::min(found, g); });
            if (found == ~0u && within >= 0) {
                const auto n = nearestTo(by, at, 1, within);
                if (!n.empty()) {
                    found = n[0].feature;
                    out.cell(prefix + "distance", Cell::number(n[0].distance));
                }
            }
            if (found != ~0u) out.copyCells(by.l, found, prefix);
        }
        out.closeFeature();
    }
    return makeGeoLayer(std::move(out));
}

// tally(areas, things, property): the areas with `count`, and `sum`, `mean`,
// `min` and `max` of the property, of the things in each.
Value tally(Value, std::span<const Value> a) {
    GeoLayer& areas = geoLayerAt(a, 0);
    const Layer& l = geoLayerAt(a, 1).l;
    sameSystem(areas.l, l);
    const geo::Column* value = nullptr;
    if (hasArg(a, 2) && !(value = l.find(geoTextAt(a, 2)))) geo::fail("the layer has no property '" + geoTextAt(a, 2) + "'");
    struct Sum {
        double count = 0, valued = 0, sum = 0, least = geo::kInf, most = -geo::kInf;
    };
    std::vector<Sum> sums(areas.l.size());
    for (size_t f = 0; f < l.size(); ++f) {
        const Pt p = placeOf(l, f);
        if (std::isnan(p.x)) continue;
        areas.where().at(p, [&](uint32_t g) {
            Sum& s = sums[g];
            ++s.count;
            if (!value || value->kind(f) != Cell::Number) return;
            const double v = value->num(f);
            ++s.valued;
            s.sum += v;
            s.least = std::min(s.least, v);
            s.most = std::max(s.most, v);
        });
    }
    Layer out = areas.l;
    const auto put = [&](const char* name, auto&& of) {
        size_t c = 0;
        while (c < out.cols.size() && out.cols[c].name != name) ++c;
        if (c == out.cols.size()) out.cols.emplace_back().name = name;
        out.cols[c].pad(out.size());
        for (size_t f = 0; f < sums.size(); ++f) out.cols[c].set(f, of(sums[f]));
    };
    put("count", [](const Sum& s) { return Cell::number(s.count); });
    if (value) {
        put("sum", [](const Sum& s) { return Cell::number(s.sum); });
        put("mean", [](const Sum& s) { return Cell::number(s.valued > 0 ? s.sum / s.valued : geo::kNaN); });
        put("min", [](const Sum& s) { return Cell::number(s.valued > 0 ? s.least : geo::kNaN); });
        put("max", [](const Sum& s) { return Cell::number(s.valued > 0 ? s.most : geo::kNaN); });
    }
    return makeGeoLayer(std::move(out));
}

// ---- from points and grids ---------------------------------------------------------

Value delaunayFn(Value, std::span<const Value> a) {
    const std::vector<double> xy = geoNumbersAt(a, 0);
    std::vector<Pt> pts(xy.size() / 2);
    for (size_t i = 0; i < pts.size(); ++i) {
        pts[i] = {xy[i * 2], xy[i * 2 + 1]};
        if (!std::isfinite(pts[i].x) || !std::isfinite(pts[i].y)) ev::throwRangeError("bro.geo.delaunay: point " + std::to_string(i) + " is not a pair of numbers");
    }
    const geo::Triangles t = geo::delaunay(pts);
    std::vector<int32_t> twin(t.twin.begin(), t.twin.end());
    ObjectBuilder o;
    o.set("triangles", makeUint32Array(t.corner));
    o.set("halfedges", makeInt32Array(twin));
    return o.get();
}
Value voronoiFn(Value, std::span<const Value> a) {
    const Layer& l = geoLayerAt(a, 0).l;
    geo::Box b = geoBoxAt(a, 1);
    if (b.empty()) {
        b = l.box();
        if (b.empty()) return makeGeoLayer(l.shell());
        const double pad = std::max({b.x1 - b.x0, b.y1 - b.y0, 1e-9}) * 0.1;
        b = {b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad};
    }
    return makeGeoLayer(geo::voronoi(l, b));
}
Value binsFn(Value, std::span<const Value> a) {
    geo::BinOptions o;
    o.size = numAt(a, 1);
    o.hex = boolAt(a, 2);
    if (hasArg(a, 3)) o.value = geoTextAt(a, 3);
    return makeGeoLayer(geo::bins(geoLayerAt(a, 0).l, o));
}
// contours(values, width, height, box, levels, bands, crs)
Value contoursFn(Value, std::span<const Value> a) {
    const std::vector<double> v = geoNumbersAt(a, 0), levels = geoNumbersAt(a, 4);
    geo::Grid g{v, satCast<uint32_t>(numAt(a, 1)), satCast<uint32_t>(numAt(a, 2)), geoBoxAt(a, 3)};
    if (g.box.empty()) g.box = {0, 0, g.w - 1.0, g.h - 1.0};
    if (!std::is_sorted(levels.begin(), levels.end())) ev::throwRangeError("bro.geo.contours: the levels must rise");
    Layer l = geo::contours(g, levels, boolAt(a, 5));
    l.epsg = satCast<int>(numAt(a, 6));
    return makeGeoLayer(std::move(l));
}

}  // namespace

void installGeoOps(ObjectBuilder& b) {
    b.def("distance", 3, distanceFn);
    b.def("bearing", 2, bearingFn);
    b.def("destination", 3, destinationFn);
    b.def("between", 3, betweenFn);
    b.def("measure", 2, measure);
    b.def("transform", 2, transform);
    b.def("transformPoint", 3, transformPoint);
    b.def("crsList", 0, crsList);
    b.def("simplify", 3, simplifyFn);
    b.def("borders", 2, bordersFn);
    b.def("clip", 3, clipFn);
    b.def("intersect", 3, intersectFn);
    b.def("dissolve", 2, dissolveFn);
    b.def("repair", 1, repairFn);
    b.def("buffer", 3, bufferFn);
    b.def("at", 2, at);
    b.def("search", 2, search);
    b.def("nearest", 4, nearest);
    b.def("join", 4, join);
    b.def("tally", 3, tally);
    b.def("delaunay", 1, delaunayFn);
    b.def("voronoi", 2, voronoiFn);
    b.def("bins", 4, binsFn);
    b.def("contours", 7, contoursFn);
}

}  // namespace bro::bronze_host
