// Rasters and terrain for script (docs/geo-raster-api.js).

#include "geo/bind/geo_more.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "geo/crs.h"
#include "geo/projection.h"
#include "util/parallel.h"

#include <algorithm>

extern "C" void bro_geo_raster_main();
extern "C" void bro_geo_net_main();
extern "C" void bro_geo_map_main();
extern "C" void bro_geo_mesh_main();

namespace bro::bronze_host {

using geo::Pt;
using geo::Raster;

namespace {

HostClass g_rasterClass, g_drainageClass;

struct GeoDrainage {
    Raster source;
    geo::Drainage d;
    Raster flow;
};

uint32_t bandAt(const Raster& r, std::span<const Value> a, size_t i) {
    const double b = hasArg(a, i) ? numAt(a, i) : 0;
    if (!(b >= 0 && b < r.bands)) ev::throwRangeError("GeoRaster: there is no such band; it has " + std::to_string(r.bands));
    return static_cast<uint32_t>(b);
}
geo::Pick pickAt(std::span<const Value> a, size_t i, geo::Pick otherwise) {
    geo::Pick p = otherwise;
    if (hasArg(a, i) && !geo::pickOf(geoTextAt(a, i), p)) ev::throwTypeError("bro.geo: resampling is 'nearest', 'bilinear', 'cubic', 'average' or 'mode'");
    return p;
}
Value numbersOf(const double* v, size_t n) {
    return hostArrayOf(n, [&](size_t i) -> Value { return ev::fromDouble(v[i]); });
}
Raster& selfRaster(Value v) { return geoRasterAt(std::span<const Value>(&v, 1), 0); }

void decorateRaster(ObjectBuilder& b) {
    b.accessor("name", [](Value v, std::span<const Value>) -> Value { return ev::fromUtf8(selfRaster(v).name); },
               [](Value v, std::span<const Value> a) -> Value {
                   selfRaster(v).name = geoTextAt(a, 0);
                   return ev::undefined();
               });
    b.accessor("width", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(selfRaster(v).w); }, nullptr);
    b.accessor("height", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(selfRaster(v).h); }, nullptr);
    b.accessor("bands", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(selfRaster(v).bands); }, nullptr);
    b.accessor("crs", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(selfRaster(v).epsg); },
               [](Value v, std::span<const Value> a) -> Value {
                   selfRaster(v).epsg = satCast<int>(numAt(a, 0));
                   return ev::undefined();
               });
    b.accessor("bounds", [](Value v, std::span<const Value>) -> Value {
        const geo::Box x = selfRaster(v).box();
        const double n[4] = {x.x0, x.y0, x.x1, x.y1};
        return numbersOf(n, 4);
    }, nullptr);
    b.accessor("transform", [](Value v, std::span<const Value>) -> Value { return numbersOf(selfRaster(v).m, 6); }, nullptr);
    b.def("band", 1, [](Value v, std::span<const Value> a) -> Value {
        const Raster& r = selfRaster(v);
        return makeFloat32Array(r.band(bandAt(r, a, 0)), r.cells());
    });
    b.def("setBand", 2, [](Value v, std::span<const Value> a) -> Value {
        Raster& r = selfRaster(v);
        const uint32_t band = bandAt(r, a, 0);
        const std::vector<double> n = geoNumbersAt(a, 1);
        if (n.size() != r.cells()) ev::throwRangeError("GeoRaster.setBand: a number for each of the " + std::to_string(r.cells()) + " pixels is needed");
        for (size_t i = 0; i < n.size(); ++i) r.band(band)[i] = static_cast<float>(n[i]);
        return v;
    });
    // at(place, band, resampling): the value there, or null.
    b.def("at", 3, [](Value v, std::span<const Value> a) -> Value {
        const Raster& r = selfRaster(v);
        const Pt p = r.pixel(geoPointAt(a, 0));
        const float s = geo::sample(r, bandAt(r, a, 1), p.x, p.y, pickAt(a, 2, geo::Pick::Bilinear));
        return std::isnan(s) ? ev::null() : ev::fromDouble(s);
    });
    b.def("pixel", 1, [](Value v, std::span<const Value> a) -> Value { return geoPair(selfRaster(v).pixel(geoPointAt(a, 0))); });
    b.def("place", 2, [](Value v, std::span<const Value> a) -> Value { return geoPair(selfRaster(v).place(numAt(a, 0), numAt(a, 1))); });
    b.def("range", 1, [](Value v, std::span<const Value> a) -> Value {
        const Raster& r = selfRaster(v);
        const float* s = r.band(bandAt(r, a, 0));
        double low = geo::kInf, high = -geo::kInf, sum = 0, count = 0;
        for (size_t i = 0; i < r.cells(); ++i) {
            if (std::isnan(s[i])) continue;
            low = std::min<double>(low, s[i]), high = std::max<double>(high, s[i]);
            sum += s[i], ++count;
        }
        ObjectBuilder o;
        o.set("min", count > 0 ? ev::fromDouble(low) : ev::null());
        o.set("max", count > 0 ? ev::fromDouble(high) : ev::null());
        o.set("mean", count > 0 ? ev::fromDouble(sum / count) : ev::null());
        o.set("count", count);
        return o.get();
    });
}

// ---- files --------------------------------------------------------------------------------

bool isPath(std::span<const Value> a) { return hasArg(a, 0) && ev::isString(a[0]); }

Value rasterInfo(Value, std::span<const Value> a) {
    const geo::RasterInfo i = isPath(a) ? geo::rasterInfo(readableAssetPath(geoTextAt(a, 0))) : geo::rasterInfo(geoBytesAt(a, 0));
    ObjectBuilder o;
    o.set("width", i.w), o.set("height", i.h), o.set("bands", i.bands), o.set("bits", i.bits);
    o.set("type", ev::fromUtf8(i.type));
    o.set("crs", i.epsg);
    o.set("transform", i.placed ? numbersOf(i.m, 6) : ev::null());
    o.set("tileWidth", i.tileW), o.set("tileHeight", i.tileH);
    return o.get();
}
// rasterRead(source, x, y, w, h)
Value rasterRead(Value, std::span<const Value> a) {
    const uint32_t x = u32At(a, 1), y = u32At(a, 2), w = u32At(a, 3), h = u32At(a, 4);
    return makeGeoRaster(isPath(a) ? geo::readRaster(readableAssetPath(geoTextAt(a, 0)), x, y, w, h) : geo::readRaster(geoBytesAt(a, 0), x, y, w, h));
}
// rasterMake(w, h, bands, crs, box or transform, fill)
Value rasterMake(Value, std::span<const Value> a) {
    Raster r;
    r.epsg = satCast<int>(numAt(a, 3));
    const std::vector<double> at = geoNumbersAt(a, 4);
    r.size(u32At(a, 0), u32At(a, 1), u32At(a, 2), hasArg(a, 5) ? static_cast<float>(numAt(a, 5)) : std::numeric_limits<float>::quiet_NaN());
    if (at.size() == 6) std::copy(at.begin(), at.end(), r.m);
    else r.setBox(geoBoxAt(a, 4));
    return makeGeoRaster(std::move(r));
}
Value rasterWrite(Value, std::span<const Value> a) {
    const std::string t = geoTextAt(a, 1);
    const geo::Store s = t == "float32" ? geo::Store::Float32 : t == "int16" ? geo::Store::Int16 : t == "uint16" ? geo::Store::Uint16 : geo::Store::Uint8;
    if (s == geo::Store::Uint8 && t != "uint8") ev::throwTypeError("bro.geo: a GeoTIFF's type is 'float32', 'int16', 'uint16' or 'uint8'");
    return makeUint8Array(geo::writeRaster(geoRasterAt(a, 0), s, boolAt(a, 2)));
}
// rasterTile(raster, bytes, [w, h, samples, bits, format, compression, predictor, big, fillOrder], x, y, band, none)
Value rasterTile(Value, std::span<const Value> a) {
    const std::vector<uint8_t> bytes = geoBytesAt(a, 1);
    const std::vector<double> n = geoNumbersAt(a, 2);
    if (n.size() < 9) ev::throwTypeError("bro.geo: a tile's description is needed");
    const auto u = [&](size_t i) { return satCast<uint32_t>(n[i]); };
    const geo::TiffTile t{u(0), u(1), u(2), u(3), u(4), u(5), u(6), u(8), n[7] != 0};
    geo::tileInto(geoRasterAt(a, 0), bytes, t, static_cast<int64_t>(numAt(a, 3)), static_cast<int64_t>(numAt(a, 4)), u32At(a, 5), hasArg(a, 6) ? numAt(a, 6) : geo::kNaN);
    return ev::undefined();
}

// ---- from rasters to rasters -----------------------------------------------------------------

// warp(raster, crs, box, step, w, h, resampling)
Value warpFn(Value, std::span<const Value> a) {
    geo::WarpOptions o;
    o.epsg = satCast<int>(numAt(a, 1));
    o.box = geoBoxAt(a, 2);
    o.step = numAt(a, 3);
    o.w = u32At(a, 4), o.h = u32At(a, 5);
    o.pick = pickAt(a, 6, geo::Pick::Bilinear);
    return makeGeoRaster(geo::warp(geoRasterAt(a, 0), o));
}
// mosaic(rasters, join, resampling)
Value mosaicFn(Value, std::span<const Value> a) {
    const Value v = argAt(a, 0);
    std::vector<const Raster*> list;
    const auto n = ev::isArray(v) ? satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length"))) : 0u;
    for (uint32_t i = 0; i < n; ++i) {
        const Value e = ev::getElement(v, i);
        list.push_back(&geoRasterAt(std::span<const Value>(&e, 1), 0));
    }
    geo::Join j = geo::Join::First;
    if (!geo::joinOf(geoTextAt(a, 1), j)) ev::throwTypeError("bro.geo.mosaic: rule is 'first', 'last', 'min', 'max', 'mean' or 'feather'");
    return makeGeoRaster(geo::mosaic(list, j, pickAt(a, 2, geo::Pick::Bilinear)));
}
// calculate(expression, names, rasters, bands): the first raster's place.
Value calculateFn(Value, std::span<const Value> a) {
    const std::vector<std::string> names = geoTextsAt(a, 1);
    std::vector<uint32_t> bands;
    readU32Vector(argAt(a, 3), bands);
    std::vector<geo::Named> in;
    const Raster* first = nullptr;
    for (uint32_t i = 0; i < names.size(); ++i) {
        const Value e = ev::getElement(argAt(a, 2), i);
        const Raster& r = geoRasterAt(std::span<const Value>(&e, 1), 0);
        if (!first) first = &r;
        if (r.w != first->w || r.h != first->h) geo::fail("the rasters are of different sizes; bring them to one grid with bro.geo.warp(raster, { like })");
        if (i >= bands.size() || bands[i] >= r.bands) geo::fail("'" + names[i] + "' has no such band");
        in.push_back({names[i], r.band(bands[i])});
    }
    if (!first) geo::fail("map algebra needs a raster");
    Raster out = first->like(1);
    geo::calculate(geoTextAt(a, 0), in, out.cells(), out.v.data());
    return makeGeoRaster(std::move(out));
}
// terrain(raster, what, ...)
Value terrain(Value, std::span<const Value> a) {
    const Raster& r = geoRasterAt(a, 0);
    const std::string what = geoTextAt(a, 1);
    if (what == "slope") return makeGeoRaster(geo::slope(r, numAt(a, 2)));
    if (what == "aspect") return makeGeoRaster(geo::aspect(r));
    if (what == "hillshade") return makeGeoRaster(geo::hillshade(r, numAt(a, 2), numAt(a, 3), numAt(a, 4), boolAt(a, 5)));
    return makeGeoRaster(geo::viewshed(r, geoPointAt(a, 2), numAt(a, 3), numAt(a, 4), numAt(a, 5)));
}

// ---- features -------------------------------------------------------------------------------------

Value zonesFn(Value, std::span<const Value> a) {
    const Raster& r = geoRasterAt(a, 0);
    return makeGeoLayer(geo::zones(r, bandAt(r, a, 2), geoLayerAt(a, 1).l, hasArg(a, 3) ? geoTextAt(a, 3) : ""));
}
// burn(raster, band, layer, values)
Value burnFn(Value, std::span<const Value> a) {
    Raster& r = geoRasterAt(a, 0);
    const std::vector<double> v = geoNumbersAt(a, 3);
    const geo::Layer& l = geoLayerAt(a, 2).l;
    if (v.size() != l.size()) ev::throwRangeError("bro.geo.rasterize: a value for each feature is needed");
    geo::burn(r, bandAt(r, a, 1), l, [&](size_t f) { return static_cast<float>(v[f]); });
    return a[0];
}
Value patchesFn(Value, std::span<const Value> a) {
    const Raster& r = geoRasterAt(a, 0);
    return makeGeoLayer(geo::patches(r, bandAt(r, a, 1), std::max(1u, u32At(a, 2))));
}

// ---- water ------------------------------------------------------------------------------------------

GeoDrainage& selfDrainage(Value v) {
    auto* p = static_cast<GeoDrainage*>(g_drainageClass.unwrap(v));
    if (!p) ev::throwTypeError("bro.geo: not a GeoDrainage");
    return *p;
}
Value drainageFn(Value, std::span<const Value> a) {
    auto g = std::make_unique<GeoDrainage>();
    g->source = geoRasterAt(a, 0).like(1);
    std::copy_n(geoRasterAt(a, 0).band(0), g->source.cells(), g->source.v.begin());
    g->d = geo::drainage(g->source);
    g->flow = geo::flow(g->source, g->d);
    return g_drainageClass.createInstance(std::move(g));
}
void decorateDrainage(ObjectBuilder& b) {
    b.accessor("flow", [](Value v, std::span<const Value>) -> Value { return makeGeoRaster(Raster(selfDrainage(v).flow)); }, nullptr);
    b.accessor("filled", [](Value v, std::span<const Value>) -> Value { return makeGeoRaster(Raster(selfDrainage(v).d.filled)); }, nullptr);
    b.def("streams", 1, [](Value v, std::span<const Value> a) -> Value {
        const GeoDrainage& g = selfDrainage(v);
        return makeGeoLayer(geo::streams(g.source, g.d, g.flow, numAt(a, 0)));
    });
    b.def("basins", 1, [](Value v, std::span<const Value> a) -> Value {
        const GeoDrainage& g = selfDrainage(v);
        return makeGeoRaster(geo::basins(g.source, g.d, g.flow, numAt(a, 0)));
    });
    // watersheds(xy, snap)
    b.def("watersheds", 2, [](Value v, std::span<const Value> a) -> Value {
        const GeoDrainage& g = selfDrainage(v);
        const std::vector<double> xy = geoNumbersAt(a, 0);
        std::vector<Pt> at;
        for (size_t i = 0; i + 1 < xy.size(); i += 2) at.push_back({xy[i], xy[i + 1]});
        return makeGeoRaster(geo::watersheds(g.source, g.d, g.flow, at, hasArg(a, 1) ? u32At(a, 1) : 3));
    });
}

// ---- pictures and meshes --------------------------------------------------------------------------------

// paint(raster, band, values, rgba, smooth): RGBA bytes by a ramp of colours.
Value paint(Value, std::span<const Value> a) {
    const Raster& r = geoRasterAt(a, 0);
    const uint32_t band = bandAt(r, a, 1);
    const std::vector<double> at = geoNumbersAt(a, 2), rgba = geoNumbersAt(a, 3);
    const bool smooth = boolAt(a, 4);
    if (at.empty() || rgba.size() != at.size() * 4 || !std::is_sorted(at.begin(), at.end())) ev::throwTypeError("bro.geo: a ramp is rising values with a colour for each");
    std::vector<uint8_t> out(r.cells() * 4);
    const float* v = r.band(band);
    util::parallelFor(r.h, 16, [&](size_t y) {
        for (size_t i = y * r.w; i < (y + 1) * r.w; ++i) {
            if (std::isnan(v[i])) continue;
            size_t k = static_cast<size_t>(std::upper_bound(at.begin(), at.end(), static_cast<double>(v[i])) - at.begin());
            k = k ? k - 1 : 0;
            const size_t n = std::min(k + 1, at.size() - 1);
            const double t = smooth && at[n] > at[k] ? std::clamp((v[i] - at[k]) / (at[n] - at[k]), 0.0, 1.0) : 0;
            for (size_t c = 0; c < 4; ++c) out[i * 4 + c] = static_cast<uint8_t>(std::clamp(std::lround(rgba[k * 4 + c] + (rgba[n * 4 + c] - rgba[k * 4 + c]) * t), 0L, 255L));
        }
    });
    return makeUint8Array(out);
}

// drape(raster, name, rotate, parallels, centre, scale, translate, horizon, box, w, h, resampling):
// the raster as a projection shows it, one pixel for each of a sheet's.
Value drape(Value, std::span<const Value> a) {
    const Raster& r = geoRasterAt(a, 0);
    geo::Projection p;
    if (!geo::Projection::kindOf(geoTextAt(a, 1), p.kind)) ev::throwRangeError("bro.geo: there is no such projection");
    const auto read = [&](size_t i, double* to, size_t n) {
        const std::vector<double> v = geoNumbersAt(a, i);
        for (size_t k = 0; k < std::min(n, v.size()); ++k)
            if (std::isfinite(v[k])) to[k] = v[k];
    };
    double centre[2] = {0, 0}, at[2] = {0, 0};
    read(2, p.rotate, 3), read(3, p.parallels, 2), read(4, centre, 2), read(6, at, 2);
    p.centre = {centre[0], centre[1]}, p.at = {at[0], at[1]};
    p.scale = numAt(a, 5);
    p.horizon = std::clamp(numAt(a, 7), 0.0, 179.999);
    p.ready();
    const geo::Box box = geoBoxAt(a, 8);
    const geo::Pick pick = pickAt(a, 11, geo::Pick::Bilinear);
    Raster out;
    out.epsg = 0;
    out.size(u32At(a, 9), u32At(a, 10), r.bands);
    out.setBox(box);
    const bool plane = p.kind == geo::Projection::Kind::Plane || r.geographic() || !r.epsg;
    geo::Crs from, to;
    if (!plane && !geo::crsOf(r.epsg, to)) geo::fail("the raster's coordinate system is not known");
    geo::crsOf(4326, from);
    const geo::CrsPath path(from, plane ? from : to);
    util::parallelFor(out.h, 4, [&](size_t y) {
        for (uint32_t x = 0; x < out.w; ++x) {
            const Pt q{box.x0 + (x + 0.5) * (box.x1 - box.x0) / out.w, box.y0 + (static_cast<double>(y) + 0.5) * (box.y1 - box.y0) / out.h};
            Pt place = p.back(q);
            if (!std::isfinite(place.x)) continue;
            if (!plane) place = path(place);
            Pt at2 = r.pixel(place);
            if (at2.x < 0 && r.geographic()) at2 = r.pixel({place.x + 360, place.y});  // a grid from 0 to 360
            if (!std::isfinite(at2.x) || !std::isfinite(at2.y)) continue;
            for (uint32_t b = 0; b < r.bands; ++b) out.band(b)[y * out.w + x] = geo::sample(r, b, at2.x, at2.y, pick);
        }
    });
    return makeGeoRaster(std::move(out));
}

Value meshFn(Value, std::span<const Value> a) {
    geo::MeshOptions o;
    o.error = numAt(a, 1), o.steep = numAt(a, 2), o.skirt = numAt(a, 3), o.most = std::clamp(u32At(a, 4), 3u, 8193u);
    const geo::TerrainMesh m = geo::terrainMesh(geoRasterAt(a, 0), o);
    ObjectBuilder b;
    b.set("positions", makeFloat32Array(m.positions));
    b.set("normals", makeFloat32Array(m.normals));
    b.set("uvs", makeFloat32Array(m.uvs));
    b.set("indices", makeUint32Array(m.indices));
    b.set("origin", geoPair(m.origin));
    b.set("low", static_cast<double>(m.low)), b.set("high", static_cast<double>(m.high));
    return b.get();
}

}  // namespace

Value makeGeoRaster(Raster r) { return g_rasterClass.createInstance(std::make_unique<Raster>(std::move(r))); }

Raster& geoRasterAt(std::span<const Value> a, size_t i) {
    auto* p = hasArg(a, i) && ev::isObject(a[i]) ? static_cast<Raster*>(g_rasterClass.unwrap(a[i])) : nullptr;
    if (!p) ev::throwTypeError("bro.geo: a GeoRaster is needed (bro.geo.readRaster, bro.geo.raster)");
    return *p;
}

std::vector<std::string> geoTextsAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    if (ev::isString(v)) return {ev::toUtf8(v)};
    if (!ev::isArray(v)) return {};
    std::vector<std::string> out;
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length")));
    for (uint32_t k = 0; k < n; ++k) {
        const Value e = ev::getElement(v, k);
        if (!ev::isString(e)) ev::throwTypeError("bro.geo: argument " + std::to_string(i + 1) + " must be an array of strings");
        out.push_back(ev::toUtf8(e));
    }
    return out;
}

std::unique_ptr<office::ByteSource> geoSourceAt(std::span<const Value> a, size_t i) {
    if (!hasArg(a, i) || !ev::isString(a[i])) return office::memorySource(geoBytesAt(a, i));
    std::string err;
    auto s = office::fileSource(readableAssetPath(geoTextAt(a, i)), err);
    if (!s) geo::fail("there is no file '" + geoTextAt(a, i) + "'");
    return s;
}

void installGeoRaster(ObjectBuilder& b) {
    const auto noNew = [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("GeoRaster: use bro.geo.readRaster or bro.geo.raster"); };
    g_rasterClass.install("GeoRaster", 0, noNew, decorateRaster, /*global=*/false);
    g_drainageClass.install("GeoDrainage", 0, noNew, decorateDrainage, /*global=*/false);
    b.set("Raster", g_rasterClass.constructor());
    b.set("Drainage", g_drainageClass.constructor());
    b.def("rasterInfo", 1, rasterInfo);
    b.def("rasterRead", 5, rasterRead);
    b.def("rasterMake", 6, rasterMake);
    b.def("rasterWrite", 3, rasterWrite);
    b.def("rasterTile", 7, rasterTile);
    b.def("warp", 7, warpFn);
    b.def("mosaic", 3, mosaicFn);
    b.def("calculate", 4, calculateFn);
    b.def("terrain", 6, terrain);
    b.def("zones", 4, zonesFn);
    b.def("burn", 4, burnFn);
    b.def("patches", 3, patchesFn);
    b.def("drainage", 1, drainageFn);
    b.def("paint", 5, paint);
    b.def("drape", 12, drape);
    b.def("terrainMesh", 5, meshFn);
}

void installGeoMore(ObjectBuilder& b) {
    installGeoRaster(b);
    installGeoNet(b);
    installGeoMap(b);
    installGeoMesh(b);
}

void runGeoMore() {
    ev::runEntry(bro_geo_raster_main);
    ev::runEntry(bro_geo_net_main);
    ev::runEntry(bro_geo_map_main);
    ev::runEntry(bro_geo_mesh_main);
}

}  // namespace bro::bronze_host
