// bro.geo's projections, the paths features make through them, and tiles.

#include "bronze_host/native_geo.h"

#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "geo/formats.h"
#include "geo/path.h"

#include <algorithm>

namespace bro::bronze_host {

using geo::Layer;
using geo::Paths;
using geo::Projection;
using geo::Pt;

namespace {

HostClass g_projectionClass, g_directoryClass;

struct GeoProjection {
    Projection p;
    geo::DrawOptions draw;
};
GeoProjection& self(Value v) {
    auto* p = static_cast<GeoProjection*>(g_projectionClass.unwrap(v));
    if (!p) ev::throwTypeError("bro.geo: not a GeoProjection");
    return *p;
}

/// Feature `i` of the arguments' layer, or all of them when it is not given.
Paths drawn(const GeoProjection& g, std::span<const Value> a) {
    const Layer& l = geoLayerAt(a, 0).l;
    Paths out;
    if (!hasArg(a, 1) || ev::isNull(a[1])) {
        for (size_t f = 0; f < l.size(); ++f) geo::draw(g.p, l, f, g.draw, out);
        return out;
    }
    std::vector<uint32_t> which;
    if (ev::isNumber(a[1])) which.push_back(u32At(a, 1));
    else if (!readU32Vector(a[1], which)) ev::throwTypeError("GeoProjection.path: a feature's number, or an array of them");
    for (const uint32_t f : which) {
        if (f >= l.size()) ev::throwRangeError("GeoProjection.path: there is no feature " + std::to_string(f));
        geo::draw(g.p, l, f, g.draw, out);
    }
    return out;
}

Value toPath2D(const Paths& p, double radius) {
    gfx::Path out;
    const auto f = [](double v) { return static_cast<float>(v); };
    for (size_t i = 0; i < p.size(); ++i) {
        const auto r = p.run(i);
        if (p.kind[i] == Paths::Point) {
            out.addOval(gfx::Rect::xywh(f(r[0].x - radius), f(r[0].y - radius), f(radius * 2), f(radius * 2)));
            continue;
        }
        out.moveTo(f(r[0].x), f(r[0].y));
        for (size_t k = 1; k < r.size(); ++k) out.lineTo(f(r[k].x), f(r[k].y));
        if (p.kind[i] == Paths::Ring) out.close();
    }
    return makePath2DValue(std::move(out));
}

Value toSvg(const Paths& p, double radius, int digits) {
    std::string s;
    const auto put = [&](double x, double y) {
        geo::putNumber(s, x, digits);
        s += ',';
        geo::putNumber(s, y, digits);
    };
    for (size_t i = 0; i < p.size(); ++i) {
        const auto r = p.run(i);
        s += 'M';
        if (p.kind[i] == Paths::Point) {
            std::string arc = "a";
            geo::putNumber(arc, radius, digits);
            arc += ',';
            geo::putNumber(arc, radius, digits);
            arc += " 0 1,1 ";
            put(r[0].x - radius, r[0].y);
            s += arc;
            put(radius * 2, 0);
            s += arc;
            put(-radius * 2, 0);
            s += 'Z';
            continue;
        }
        for (size_t k = 0; k < r.size(); ++k) {
            if (k) s += 'L';
            put(r[k].x, r[k].y);
        }
        if (p.kind[i] == Paths::Ring) s += 'Z';
    }
    return ev::fromUtf8(s);
}

double radiusAt(std::span<const Value> a, size_t i) { return hasArg(a, i) ? std::max(0.0, numAt(a, i)) : 3; }
int digitsAt(std::span<const Value> a, size_t i) { return hasArg(a, i) ? std::clamp(satCast<int>(numAt(a, i)), 0, 12) : 2; }

void decorateProjection(ObjectBuilder& b) {
    b.def("project", 1, [](Value v, std::span<const Value> a) -> Value { return geoPair(self(v).p.forward(geoPointAt(a, 0))); });
    b.def("invert", 1, [](Value v, std::span<const Value> a) -> Value { return geoPair(self(v).p.back(geoPointAt(a, 0))); });
    b.def("fit", 2, [](Value v, std::span<const Value> a) -> Value {
        const geo::Box box = geoBoxAt(a, 0);
        if (box.empty()) ev::throwTypeError("GeoProjection.fit: a box [x0, y0, x1, y1] is needed");
        std::vector<const Layer*> layers;
        if (hasArg(a, 1) && !ev::isNull(a[1])) layers = geoLayersAt(a, 1);
        geo::fit(self(v).p, layers, box);
        return v;
    });
    b.def("path", 3, [](Value v, std::span<const Value> a) -> Value { return toPath2D(drawn(self(v), a), radiusAt(a, 2)); });
    b.def("svg", 4, [](Value v, std::span<const Value> a) -> Value { return toSvg(drawn(self(v), a), radiusAt(a, 2), digitsAt(a, 3)); });
    b.def("spherePath", 0, [](Value v, std::span<const Value>) -> Value {
        Paths p;
        geo::drawSphere(self(v).p, self(v).draw, p);
        return toPath2D(p, 0);
    });
    b.def("sphereSvg", 1, [](Value v, std::span<const Value> a) -> Value {
        Paths p;
        geo::drawSphere(self(v).p, self(v).draw, p);
        return toSvg(p, 0, digitsAt(a, 0));
    });
    b.def("bounds", 2, [](Value v, std::span<const Value> a) -> Value {
        const geo::Box x = drawn(self(v), a).box();
        if (x.empty()) return ev::null();
        const double n[4] = {x.x0, x.y0, x.x1, x.y1};
        return hostArrayOf(4, [&](size_t i) -> Value { return ev::fromDouble(n[i]); });
    });
    b.def("middle", 2, [](Value v, std::span<const Value> a) -> Value { return geoPair(drawn(self(v), a).middle()); });
    // runs(layer, i): the pieces as arrays of pixels, for drawing by hand.
    b.def("runs", 2, [](Value v, std::span<const Value> a) -> Value {
        const Paths p = drawn(self(v), a);
        std::vector<double> xy;
        xy.reserve(p.pts.size() * 2);
        for (const Pt& q : p.pts) xy.push_back(q.x), xy.push_back(q.y);
        ObjectBuilder o;
        o.set("xy", geoFloat64(xy));
        o.set("starts", makeUint32Array(p.at));
        o.set("kinds", makeUint8Array(p.kind));
        return o.get();
    });
    b.accessor("scale", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(self(v).p.scale); },
               [](Value v, std::span<const Value> a) -> Value {
                   const double k = numAt(a, 0);
                   if (!(k > 0)) ev::throwRangeError("GeoProjection.scale must be above 0");
                   self(v).p.scale = k;
                   return ev::undefined();
               });
    b.accessor("translate", [](Value v, std::span<const Value>) -> Value { return geoPair(self(v).p.at); },
               [](Value v, std::span<const Value> a) -> Value {
                   self(v).p.at = geoPointAt(a, 0);
                   return ev::undefined();
               });
    b.accessor("view", [](Value v, std::span<const Value>) -> Value {
        const geo::Box x = self(v).draw.view;
        if (x.empty()) return ev::null();
        const double n[4] = {x.x0, x.y0, x.x1, x.y1};
        return hostArrayOf(4, [&](size_t i) -> Value { return ev::fromDouble(n[i]); });
    }, [](Value v, std::span<const Value> a) -> Value {
        self(v).draw.view = geoBoxAt(a, 0);
        return ev::undefined();
    });
}

// projection(name, rotate [3], parallels [2], centre [2], scale, translate [2], horizon)
Value projection(Value, std::span<const Value> a) {
    auto g = std::make_unique<GeoProjection>();
    const std::string name = geoTextAt(a, 0);
    if (!Projection::kindOf(name, g->p.kind)) ev::throwRangeError("bro.geo.projection: '" + name + "' is not one of " + Projection::names());
    const auto read = [&](size_t i, double* out, size_t n) {
        const std::vector<double> v = geoNumbersAt(a, i);
        for (size_t k = 0; k < std::min(n, v.size()); ++k)
            if (std::isfinite(v[k])) out[k] = v[k];
    };
    read(1, g->p.rotate, 3);
    read(2, g->p.parallels, 2);
    double centre[2] = {0, 0}, at[2] = {0, 0};
    read(3, centre, 2);
    read(5, at, 2);
    g->p.centre = {centre[0], centre[1]};
    g->p.at = {at[0], at[1]};
    if (numAt(a, 4) > 0) g->p.scale = numAt(a, 4);
    g->p.horizon = std::clamp(numAt(a, 6), 0.0, 179.999);
    g->p.ready();
    return g_projectionClass.createInstance(std::move(g));
}

Value graticule(Value, std::span<const Value> a) {
    geo::Box b = geoBoxAt(a, 2);
    if (b.empty()) b = {-180, -90, 180, 90};
    return makeGeoLayer(geo::graticule(numAt(a, 0), numAt(a, 1), b));
}

// ---- tiles -------------------------------------------------------------------------

Value layersOf(std::vector<Layer> v) {
    return hostArrayOf(v.size(), [&](size_t i) -> Value { return makeGeoLayer(std::move(v[i])); });
}

// tile(bytes, z, x, y): the layers in longitude and latitude, or 0 to 1 across the
// tile with y down when there is no z.
Value tile(Value, std::span<const Value> a) {
    std::vector<uint8_t> b = geoBytesAt(a, 0);
    geoUnzip(b);
    std::vector<Layer> v = geo::readTile(b);
    if (hasArg(a, 1))
        for (Layer& l : v) geo::placeTile(l, std::clamp(satCast<int>(numAt(a, 1)), 0, 30), u32At(a, 2), u32At(a, 3));
    return layersOf(std::move(v));
}
// writeTile(layers, z, x, y, extent, margin)
Value writeTile(Value, std::span<const Value> a) {
    const auto layers = geoLayersAt(a, 0);
    for (const Layer* l : layers)
        if (!l->geographic()) ev::throwTypeError("bro.geo.writeTile: layers in longitude and latitude are needed (bro.geo.transform(layer, 4326))");
    return makeUint8Array(geo::writeTile(layers, std::clamp(satCast<int>(numAt(a, 1)), 0, 30), u32At(a, 2), u32At(a, 3), std::clamp(satCast<int>(numAt(a, 4)), 16, 65536),
                                         std::clamp(numAt(a, 5), 0.0, 1.0)));
}
// tilePath(layer, features, size, radius): a tile's layer as it came, `size`
// pixels across.
Value tilePath(Value, std::span<const Value> a) {
    const Layer& l = geoLayerAt(a, 0).l;
    std::vector<uint32_t> which;
    readU32Vector(argAt(a, 1), which);
    const double size = numAt(a, 2);
    Paths p;
    for (const uint32_t f : which) {
        if (f >= l.size()) continue;
        for (size_t k = l.firstPart(f); k < l.endPart(f); ++k) {
            const bool points = l.kinds[k] == geo::Part::Points;
            for (const Pt& q : l.part(k)) {
                p.pts.push_back({q.x * size, q.y * size});
                if (points) p.close(Paths::Point);
            }
            p.close(l.kinds[k] == geo::Part::Line ? Paths::Line : Paths::Ring);
        }
    }
    return toPath2D(p, radiusAt(a, 3));
}

Value pmHeader(Value, std::span<const Value> a) {
    const geo::PmHeader h = geo::readPmHeader(geoBytesAt(a, 0));
    ObjectBuilder o;
    const auto put = [&](const char* name, uint64_t v) { o.set(name, static_cast<double>(v)); };
    put("rootAt", h.rootAt), put("rootBytes", h.rootBytes), put("metaAt", h.metaAt), put("metaBytes", h.metaBytes);
    put("leafAt", h.leafAt), put("dataAt", h.dataAt), put("compression", h.inner), put("tileCompression", h.tiles), put("type", h.type);
    put("minZoom", h.minZoom), put("maxZoom", h.maxZoom), put("centerZoom", h.centerZoom);
    o.set("bounds", hostArrayOf(4, [&](size_t i) -> Value { return ev::fromDouble(h.box[i]); }));
    o.set("center", hostArrayOf(2, [&](size_t i) -> Value { return ev::fromDouble(h.center[i]); }));
    return o.get();
}

struct GeoDirectory {
    std::vector<geo::PmEntry> entries;
};
void decorateDirectory(ObjectBuilder& b) {
    b.def("find", 1, [](Value v, std::span<const Value> a) -> Value {
        const auto* d = static_cast<GeoDirectory*>(g_directoryClass.unwrap(v));
        if (!d) ev::throwTypeError("bro.geo: not a directory of tiles");
        const geo::PmEntry* e = geo::findPmEntry(d->entries, static_cast<uint64_t>(std::max(0.0, numAt(a, 0))));
        if (!e) return ev::null();
        ObjectBuilder o;
        o.set("offset", static_cast<double>(e->at));
        o.set("length", e->bytes);
        o.set("leaf", e->run == 0);
        return o.get();
    });
}
Value pmDirectory(Value, std::span<const Value> a) {
    std::vector<uint8_t> b = geoBytesAt(a, 0);
    geoUnzip(b);
    auto d = std::make_unique<GeoDirectory>();
    d->entries = geo::readPmDirectory(b);
    return g_directoryClass.createInstance(std::move(d));
}
Value pmTileId(Value, std::span<const Value> a) {
    return ev::fromDouble(static_cast<double>(geo::pmTileId(std::clamp(satCast<int>(numAt(a, 0)), 0, 26), u32At(a, 1), u32At(a, 2))));
}
Value unzip(Value, std::span<const Value> a) {
    std::vector<uint8_t> b = geoBytesAt(a, 0);
    geoUnzip(b);
    return makeUint8Array(b);
}

}  // namespace

void installGeoDraw(ObjectBuilder& b) {
    const auto noNew = [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("GeoProjection: use bro.geo.projection(name, options)"); };
    g_projectionClass.install("GeoProjection", 0, noNew, decorateProjection, /*global=*/false);
    g_directoryClass.install("GeoTileDirectory", 0, noNew, decorateDirectory, /*global=*/false);
    b.set("Projection", g_projectionClass.constructor());
    b.def("projection", 7, projection);
    b.def("graticule", 3, graticule);
    b.def("tile", 4, tile);
    b.def("writeTile", 6, writeTile);
    b.def("tilePath", 4, tilePath);
    b.def("pmHeader", 1, pmHeader);
    b.def("pmDirectory", 1, pmDirectory);
    b.def("pmTileId", 3, pmTileId);
    b.def("unzip", 1, unzip);
}

}  // namespace bro::bronze_host
