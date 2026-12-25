// bro.geo's layers, and the files they are read from and written to.

#include "bronze_host/native_geo.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "geo/bind/geo_more.h"
#include "geo/crs.h"
#include "geo/formats.h"
#include "office/archive.h"
#include "office/xml.h"
#include "util/asset_path.h"

#include <algorithm>
#include <cstring>

extern "C" void bro_geo_main();
extern "C" void bro_geo_view_main();

namespace bro::bronze_host {

using geo::Cell;
using geo::Column;
using geo::Layer;
using geo::Part;
using geo::Pt;

namespace {

HostClass g_layerClass;

constexpr uint64_t kMaxUnpacked = 2ull << 30;

GeoLayer& selfLayer(Value v) {
    auto* p = static_cast<GeoLayer*>(g_layerClass.unwrap(v));
    if (!p) ev::throwTypeError("bro.geo: not a GeoLayer");
    return *p;
}

size_t featureAt(const GeoLayer& g, std::span<const Value> a, size_t i) {
    const double d = hasArg(a, i) && ev::isNumber(a[i]) ? ev::toDouble(a[i]) : -1;
    if (!(d >= 0) || d >= static_cast<double>(g.l.size()) || d != std::floor(d))
        ev::throwRangeError("bro.geo: there is no such feature; the layer has " + std::to_string(g.l.size()));
    return static_cast<size_t>(d);
}

Value valueOf(const Cell& c) {
    switch (c.kind) {
        case Cell::Null: return ev::null();
        case Cell::Number: return ev::fromDouble(c.num);
        case Cell::Bool: return ev::fromBool(c.num != 0);
        case Cell::Text: return ev::fromUtf8(c.text);
        case Cell::Json: break;
    }
    const ev::CallResult r = ev::parseJson(c.text);
    return r.thrown ? ev::fromUtf8(c.text) : r.value;
}

Cell cellOf(Value v) {
    if (ev::isUndefined(v) || ev::isNull(v)) return {};
    if (ev::isNumber(v)) return Cell::number(ev::toDouble(v));
    if (ev::isBool(v)) return Cell::boolean(ev::toBool(v));
    if (ev::isString(v)) return Cell::string(ev::toUtf8(v));
    const Value iso = ev::isObject(v) ? ev::getProperty(v, "toISOString") : ev::undefined();
    if (ev::isFunction(iso)) {
        const ev::CallResult r = ev::call(iso, v, {});
        return r.thrown ? Cell{} : Cell::string(ev::toUtf8(r.value));
    }
    const Value json = ev::globalValue("JSON").value;
    const ev::CallResult r = ev::call(ev::getProperty(json, "stringify"), json, std::span<const Value>(&v, 1));
    return r.thrown || !ev::isString(r.value) ? Cell{} : Cell::json(ev::toUtf8(r.value));
}

Column& columnFor(Layer& l, const std::string& name) {
    for (Column& c : l.cols)
        if (c.name == name) return c;
    l.cols.emplace_back();
    l.cols.back().name = name;
    l.cols.back().pad(l.size());
    return l.cols.back();
}

const char* kindName(Cell::Kind k) {
    return k == Cell::Number ? "number" : k == Cell::Bool ? "boolean" : k == Cell::Text ? "string" : k == Cell::Json ? "json" : "null";
}

void decorateLayer(ObjectBuilder& b) {
    b.accessor("name", [](Value self, std::span<const Value>) -> Value { return ev::fromUtf8(selfLayer(self).l.name); },
               [](Value self, std::span<const Value> a) -> Value {
                   selfLayer(self).l.name = geoTextAt(a, 0);
                   return ev::undefined();
               });
    b.accessor("length", [](Value self, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(selfLayer(self).l.size())); }, nullptr);
    b.accessor("crs", [](Value self, std::span<const Value>) -> Value { return ev::fromDouble(selfLayer(self).l.epsg); }, nullptr);
    b.accessor("vertices", [](Value self, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(selfLayer(self).l.pts.size())); }, nullptr);
    b.accessor("byteLength", [](Value self, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(selfLayer(self).l.bytes())); }, nullptr);
    b.accessor("bounds", [](Value self, std::span<const Value>) -> Value {
        const geo::Box x = selfLayer(self).l.box();
        if (x.empty()) return ev::null();
        const double v[4] = {x.x0, x.y0, x.x1, x.y1};
        return hostArrayOf(4, [&](size_t i) -> Value { return ev::fromDouble(v[i]); });
    }, nullptr);
    b.accessor("columns", [](Value self, std::span<const Value>) -> Value {
        const Layer& l = selfLayer(self).l;
        return hostArrayOf(l.cols.size(), [&](size_t i) -> Value {
            ObjectBuilder o;
            o.set("name", ev::fromUtf8(l.cols[i].name));
            o.set("type", ev::fromUtf8(kindName(l.cols[i].common())));
            return o.get();
        });
    }, nullptr);

    b.def("type", 1, [](Value self, std::span<const Value> a) -> Value {
        const GeoLayer& g = selfLayer(self);
        const char* t = g.l.type(featureAt(g, a, 0));
        return *t ? ev::fromUtf8(t) : ev::null();
    });
    b.def("properties", 1, [](Value self, std::span<const Value> a) -> Value {
        const GeoLayer& g = selfLayer(self);
        const size_t f = featureAt(g, a, 0);
        ObjectBuilder o;
        for (const Column& c : g.l.cols) o.set(c.name.c_str(), valueOf(c.at(f)));
        return o.get();
    });
    b.def("geometry", 1, [](Value self, std::span<const Value> a) -> Value {
        const GeoLayer& g = selfLayer(self);
        std::string s;
        geo::putGeometry(s, g.l, featureAt(g, a, 0), -1);
        return ev::parseJson(s).value;
    });
    b.def("get", 2, [](Value self, std::span<const Value> a) -> Value {
        const GeoLayer& g = selfLayer(self);
        const size_t f = featureAt(g, a, 0);
        const Column* c = g.l.find(geoTextAt(a, 1));
        return c ? valueOf(c->at(f)) : ev::undefined();
    });
    b.def("set", 3, [](Value self, std::span<const Value> a) -> Value {
        GeoLayer& g = selfLayer(self);
        const size_t f = featureAt(g, a, 0);
        const std::string name = geoTextAt(a, 1);
        const Cell c = cellOf(argAt(a, 2));
        columnFor(g.l, name).set(f, c);
        return self;
    });
    // Numbers as a Float64Array, NaN where there is none; anything else as an array.
    b.def("column", 1, [](Value self, std::span<const Value> a) -> Value {
        const Layer& l = selfLayer(self).l;
        const Column* c = l.find(geoTextAt(a, 0));
        if (!c) return ev::undefined();
        if (c->common() != Cell::Number) return hostArrayOf(c->size(), [&](size_t i) -> Value { return valueOf(c->at(i)); });
        std::vector<double> v(c->size());
        for (size_t i = 0; i < v.size(); ++i) v[i] = c->kind(i) == Cell::Null ? geo::kNaN : c->num(i);
        return geoFloat64(v);
    });
    b.def("setColumn", 2, [](Value self, std::span<const Value> a) -> Value {
        GeoLayer& g = selfLayer(self);
        const std::string name = geoTextAt(a, 0);
        const Value list = argAt(a, 1);
        if (!ev::isArray(list) && !ev::isTypedArray(list)) ev::throwTypeError("GeoLayer.setColumn: an array of values is needed");
        const double n = ev::toDouble(ev::getProperty(list, "length"));
        if (n != static_cast<double>(g.l.size()))
            ev::throwRangeError("GeoLayer.setColumn: a value for each of the " + std::to_string(g.l.size()) + " features is needed");
        std::vector<Cell> cells;
        cells.reserve(g.l.size());
        for (uint32_t i = 0; i < g.l.size(); ++i) cells.push_back(cellOf(ev::getElement(list, i)));
        Column& c = columnFor(g.l, name);
        for (size_t i = 0; i < cells.size(); ++i) c.set(i, cells[i]);
        return self;
    });
    b.def("arrays", 0, [](Value self, std::span<const Value>) -> Value {
        const Layer& l = selfLayer(self).l;
        std::vector<double> xy(l.pts.size() * 2);
        if (!xy.empty()) std::memcpy(xy.data(), l.pts.data(), xy.size() * 8);
        ObjectBuilder o;
        o.set("xy", geoFloat64(xy));
        o.set("z", l.z.empty() ? ev::null() : geoFloat64(l.z));
        o.set("parts", makeUint32Array(l.partAt));
        o.set("kinds", makeUint8Array(reinterpret_cast<const uint8_t*>(l.kinds.data()), l.kinds.size()));
        o.set("features", makeUint32Array(l.featAt));
        return o.get();
    });
    b.def("take", 1, [](Value self, std::span<const Value> a) -> Value {
        std::vector<uint32_t> which;
        if (!readU32Vector(argAt(a, 0), which)) ev::throwTypeError("bro.geo: an array of feature numbers is needed");
        return makeGeoLayer(selfLayer(self).l.select(which));
    });
    b.def("wkt", 2, [](Value self, std::span<const Value> a) -> Value {
        const GeoLayer& g = selfLayer(self);
        return ev::fromUtf8(geo::writeWkt(g.l, featureAt(g, a, 0), hasArg(a, 1) ? satCast<int>(numAt(a, 1)) : -1));
    });
    b.def("wkb", 1, [](Value self, std::span<const Value> a) -> Value {
        const GeoLayer& g = selfLayer(self);
        geo::Bytes out;
        geo::writeWkb(out, g.l, featureAt(g, a, 0));
        return makeUint8Array(out);
    });
}

// ---- files -------------------------------------------------------------------------

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
std::string extension(const std::string& path) {
    const size_t dot = path.find_last_of("./\\");
    return dot == std::string::npos || path[dot] != '.' ? std::string() : lower(path.substr(dot + 1));
}
std::string stem(const std::string& path) {
    const size_t from = path.find_last_of("/\\") + 1, dot = path.rfind('.');
    return path.substr(from, dot == std::string::npos || dot < from ? std::string::npos : dot - from);
}

bool readWhole(const std::string& path, geo::Bytes& out) {
    std::string err;
    const auto src = office::fileSource(path, err);
    if (!src) return false;
    if (src->size() > (4ull << 30)) geo::fail("the file is larger than 4 GB");
    out.resize(static_cast<size_t>(src->size()));
    if (!out.empty() && !src->read(0, out.data(), out.size())) geo::fail("the file could not be read: " + path);
    return true;
}

std::string_view textOf(const geo::Bytes& b) {
    std::string_view s(reinterpret_cast<const char*>(b.data()), b.size());
    if (s.starts_with("\xEF\xBB\xBF")) s.remove_prefix(3);
    return s;
}

std::vector<Layer> decode(geo::Bytes b, const std::string& ext, const std::string& name);

// What is in a .kmz, or a shapefile's files (or any others) in a .zip.
std::vector<Layer> decodeZip(geo::Bytes b) {
    std::string err;
    const auto zip = office::openZip(office::memorySource(std::move(b)), office::ArchiveLimits{}, err);
    if (!zip) geo::fail(err);
    const auto& entries = zip->entries();
    const auto read = [&](const std::string& want) {
        geo::Bytes out;
        for (size_t i = 0; i < entries.size(); ++i)
            if (lower(entries[i].name) == lower(want)) {
                if (!zip->readAll(i, out, err)) geo::fail(err);
                break;
            }
        return out;
    };
    std::vector<Layer> all;
    for (const auto& e : entries) {
        const std::string ext = extension(e.name);
        if (e.name.starts_with("__MACOSX/")) continue;
        if (ext == "shp") {
            const std::string base = e.name.substr(0, e.name.size() - 3);
            const geo::Bytes shp = read(e.name), dbf = read(base + "dbf"), prj = read(base + "prj"), cpg = read(base + "cpg");
            all.push_back(geo::readShapefile(shp, dbf, textOf(prj), textOf(cpg)));
            all.back().name = stem(e.name);
        } else if (ext == "kml" || ext == "geojson" || ext == "json" || ext == "topojson" || ext == "gpx" || ext == "fgb") {
            for (Layer& l : decode(read(e.name), ext, stem(e.name))) all.push_back(std::move(l));
        }
    }
    if (all.empty()) geo::fail("there is no map in the zip file");
    return all;
}

std::vector<Layer> decode(geo::Bytes b, const std::string& ext, const std::string& name) {
    geoUnzip(b);
    const auto one = [&](Layer l) {
        if (l.name.empty()) l.name = name;
        std::vector<Layer> v;
        v.push_back(std::move(l));
        return v;
    };
    if (b.size() >= 4 && std::memcmp(b.data(), "PK\x03\x04", 4) == 0) return decodeZip(std::move(b));
    if (b.size() >= 4 && std::memcmp(b.data(), "fgb\x03", 4) == 0) return one(geo::readFlatGeobuf(b));
    if (b.size() >= 4 && std::memcmp(b.data(), "\x00\x00\x27\x0A", 4) == 0) return one(geo::readShapefile(b, {}, {}, {}));
    if (ext == "mvt" || ext == "pbf") return geo::readTile(b);
    if (ext == "wkb") return one(geo::readWkb(b));
    std::string wide;
    std::string_view s = textOf(b);
    if (b.size() > 1 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF) || (b[0] == '<' && b[1] == 0))) s = wide = office::xmlText(std::move(b));
    const size_t at = s.find_first_not_of(" \t\r\n\x1E");
    if (at == std::string_view::npos) geo::fail("the file is empty");
    if (s[at] == '<') {
        if (s.substr(at, 4096).find("<gpx") != std::string_view::npos) return geo::readGpx(s);
        return one(geo::readKml(s));
    }
    if (s[at] == '{' || s[at] == '[') {
        if (s.find("\"Topology\"") != std::string_view::npos && s.find("\"arcs\"") != std::string_view::npos) return geo::readTopoJson(s);
        return one(geo::readGeoJson(s));
    }
    if (b.size() > 4 && b[0] <= 1) return one(geo::readWkb(b));
    if ((s[at] | 32) >= 'a' && (s[at] | 32) <= 'z') return one(geo::readWkt(s));
    geo::fail("the file is in no format that is read");
}

Value layersValue(std::vector<Layer> v) {
    return hostArrayOf(v.size(), [&](size_t i) -> Value { return makeGeoLayer(std::move(v[i])); });
}

Value readFile(Value, std::span<const Value> a) {
    const std::string path = readableAssetPath(geoTextAt(a, 0)), ext = extension(path);
    geo::Bytes b;
    if (!readWhole(path, b)) geo::fail("there is no file '" + geoTextAt(a, 0) + "'");
    if (ext != "shp") return layersValue(decode(std::move(b), ext, stem(path)));
    const auto beside = [&](const char* lowerExt, const char* upperExt) {
        geo::Bytes out;
        const std::string base = path.substr(0, path.size() - 3);
        for (const char* e : {lowerExt, upperExt})
            if (readWhole(readableAssetPath(base + e), out)) break;
        return out;
    };
    const geo::Bytes dbf = beside("dbf", "DBF"), prj = beside("prj", "PRJ"), cpg = beside("cpg", "CPG");
    std::vector<Layer> v;
    v.push_back(geo::readShapefile(b, dbf, textOf(prj), textOf(cpg)));
    v[0].name = stem(path);
    return layersValue(std::move(v));
}

Value readBytes(Value, std::span<const Value> a) { return layersValue(decode(geoBytesAt(a, 0), hasArg(a, 1) ? lower(geoTextAt(a, 1)) : "", "")); }

// encode(layers, format, digits, grid): a string, or bytes.
Value encode(Value, std::span<const Value> a) {
    const auto layers = geoLayersAt(a, 0);
    const std::string format = geoTextAt(a, 1);
    const int digits = hasArg(a, 2) ? satCast<int>(numAt(a, 2)) : -1;
    if (format == "topojson") return ev::fromUtf8(geo::writeTopoJson(layers, satCast<int>(numAt(a, 3))));
    if (layers.size() != 1) ev::throwTypeError("bro.geo: only TopoJSON holds several layers");
    const Layer& l = *layers[0];
    if (format == "geojson") return ev::fromUtf8(geo::writeGeoJson(l, digits));
    if (format == "kml") return ev::fromUtf8(geo::writeKml(l));
    if (format == "gpx") return ev::fromUtf8(geo::writeGpx(l));
    if (format == "fgb") return makeUint8Array(geo::writeFlatGeobuf(l));
    if (format == "wkt") {
        std::string s;
        for (size_t f = 0; f < l.size(); ++f) (s += geo::writeWkt(l, f, digits)) += '\n';
        return ev::fromUtf8(s);
    }
    if (format == "wkb") {
        geo::Bytes out;
        for (size_t f = 0; f < l.size(); ++f) geo::writeWkb(out, l, f);
        return makeUint8Array(out);
    }
    if (format == "shp") {
        const geo::Shapefile s = geo::writeShapefile(l);
        ObjectBuilder o;
        o.set("shp", makeUint8Array(s.shp));
        o.set("shx", makeUint8Array(s.shx));
        o.set("dbf", makeUint8Array(s.dbf));
        o.set("prj", ev::fromUtf8(s.prj));
        o.set("cpg", ev::fromUtf8("UTF-8"));
        return o.get();
    }
    return ev::throwTypeError("bro.geo: '" + format + "' is not a format that is written");
}

Value writeFile(Value, std::span<const Value> a) {
    const std::string path = util::resolveAssetWritePath(geoTextAt(a, 0));
    requirePathAccess(path, true);
    const geo::Bytes b = geoBytesAt(a, 1);
    std::string err;
    const auto sink = office::fileSink(path, err);
    if (!sink || !sink->write(b.data(), b.size()) || !sink->close()) geo::fail("'" + geoTextAt(a, 0) + "' could not be written" + (err.empty() ? "" : ": " + err));
    return ev::undefined();
}

// readRange(path, offset, length): what there is of it, or null without a file.
Value readRange(Value, std::span<const Value> a) {
    std::string err;
    const auto src = office::fileSource(readableAssetPath(geoTextAt(a, 0)), err);
    if (!src) return ev::null();
    const auto from = static_cast<uint64_t>(std::clamp(numAt(a, 1), 0.0, 9e15));
    if (from >= src->size()) return makeUint8Array(nullptr, 0);
    const uint64_t n = std::min<uint64_t>(static_cast<uint64_t>(std::clamp(numAt(a, 2), 0.0, 1e9)), src->size() - from);
    geo::Bytes b(static_cast<size_t>(n));
    if (n && !src->read(from, b.data(), b.size())) geo::fail("the file could not be read");
    return makeUint8Array(b);
}

// build(xy, z, parts, kinds, features, crs), the arrays of `arrays()`.
Value build(Value, std::span<const Value> a) {
    Layer l;
    const std::vector<double> xy = geoNumbersAt(a, 0);
    std::vector<uint32_t> parts, kinds, features;
    if (!readU32Vector(argAt(a, 2), parts) || !readU32Vector(argAt(a, 3), kinds) || !readU32Vector(argAt(a, 4), features))
        ev::throwTypeError("bro.geo.fromArrays: parts, kinds and features are arrays of numbers");
    if (hasArg(a, 1) && !ev::isNull(a[1])) l.z = geoNumbersAt(a, 1);
    const size_t n = xy.size() / 2;
    const bool rising = std::is_sorted(parts.begin(), parts.end()) && std::is_sorted(features.begin(), features.end());
    if (!rising || parts.size() != kinds.size() + 1 || features.empty() || parts[0] || features[0] || parts.back() != n || features.back() != kinds.size() ||
        (!l.z.empty() && l.z.size() != n))
        ev::throwRangeError("bro.geo.fromArrays: the arrays do not fit together");
    std::vector<double> z;
    z.swap(l.z);
    for (size_t f = 0; f + 1 < features.size(); ++f) {
        bool outline = false;
        for (uint32_t p = features[f]; p < features[f + 1]; ++p) {
            if (kinds[p] > 3) ev::throwRangeError("bro.geo.fromArrays: a kind is 0 (points), 1 (line), 2 (outline) or 3 (hole)");
            const auto kind = static_cast<Part>(kinds[p]);
            if (kind == Part::Hole && !outline) continue;  // of an outline that was too small
            for (uint32_t i = parts[p]; i < parts[p + 1]; ++i) l.point({xy[i * 2], xy[i * 2 + 1]}, z.empty() ? geo::kNaN : z[i]);
            const bool kept = l.closePart(kind);
            if (kind != Part::Hole) outline = kind == Part::Outer && kept;
        }
        l.closeFeature();
    }
    l.epsg = hasArg(a, 5) ? satCast<int>(numAt(a, 5)) : 4326;
    return makeGeoLayer(std::move(l));
}

// points(xy, crs): a feature for each.
Value points(Value, std::span<const Value> a) {
    const std::vector<double> xy = geoNumbersAt(a, 0);
    Layer l;
    l.epsg = hasArg(a, 1) ? satCast<int>(numAt(a, 1)) : 4326;
    for (size_t i = 0; i + 1 < xy.size(); i += 2) {
        if (std::isfinite(xy[i]) && std::isfinite(xy[i + 1])) l.point({xy[i], xy[i + 1]}), l.closePart(Part::Points);
        l.closeFeature();
    }
    return makeGeoLayer(std::move(l));
}

// merge(layers): one layer of all their features.
Value merge(Value, std::span<const Value> a) {
    const auto layers = geoLayersAt(a, 0);
    Layer out;
    for (size_t i = 0; i < layers.size(); ++i) {
        if (!i) out.name = layers[0]->name, out.epsg = layers[0]->epsg;
        else if (layers[i]->epsg != out.epsg) geo::fail("the layers are in different coordinate systems");
        for (size_t f = 0; f < layers[i]->size(); ++f) out.copyFeature(*layers[i], f);
    }
    return makeGeoLayer(std::move(out));
}

// withCrs(layer, code): the same numbers, said to be of another system.
Value withCrs(Value, std::span<const Value> a) {
    Layer l = geoLayerAt(a, 0).l;
    l.epsg = satCast<int>(numAt(a, 1));
    return makeGeoLayer(std::move(l));
}

}  // namespace

Value makeGeoLayer(Layer l) { return g_layerClass.createInstance(std::make_unique<GeoLayer>(std::move(l))); }

GeoLayer& geoLayerAt(std::span<const Value> a, size_t i) {
    auto* p = hasArg(a, i) && ev::isObject(a[i]) ? static_cast<GeoLayer*>(g_layerClass.unwrap(a[i])) : nullptr;
    if (!p) ev::throwTypeError("bro.geo: a GeoLayer is needed (bro.geo.read, bro.geo.from)");
    return *p;
}

std::vector<const Layer*> geoLayersAt(std::span<const Value> a, size_t i) {
    std::vector<const Layer*> out;
    const Value v = argAt(a, i);
    if (!ev::isArray(v)) {
        out.push_back(&geoLayerAt(a, i).l);
        return out;
    }
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length")));
    for (uint32_t k = 0; k < n; ++k) {
        const Value e = ev::getElement(v, k);
        out.push_back(&geoLayerAt(std::span<const Value>(&e, 1), 0).l);
    }
    return out;
}

Pt geoPointAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    if (ev::isArray(v) || ev::isTypedArray(v)) {
        const Value x = ev::getElement(v, 0), y = ev::getElement(v, 1);
        if (ev::isNumber(x) && ev::isNumber(y)) return {ev::toDouble(x), ev::toDouble(y)};
    } else if (ev::isObject(v)) {
        for (const auto& [xn, yn] : {std::pair{"lon", "lat"}, std::pair{"x", "y"}}) {
            const Value x = ev::getProperty(v, xn), y = ev::getProperty(v, yn);
            if (ev::isNumber(x) && ev::isNumber(y)) return {ev::toDouble(x), ev::toDouble(y)};
        }
    }
    ev::throwTypeError("bro.geo: a place is [lon, lat] or { lon, lat }");
}

geo::Box geoBoxAt(std::span<const Value> a, size_t i) {
    if (!hasArg(a, i) || ev::isNull(a[i])) return {};
    const std::vector<double> v = geoNumbersAt(a, i);
    if (v.size() < 4 || !(v[0] <= v[2]) || !(v[1] <= v[3])) ev::throwTypeError("bro.geo: a box is [x0, y0, x1, y1]");
    return {v[0], v[1], v[2], v[3]};
}

std::string geoTextAt(std::span<const Value> a, size_t i) {
    if (!hasArg(a, i) || !ev::isString(a[i])) ev::throwTypeError("bro.geo: argument " + std::to_string(i + 1) + " must be a string");
    return ev::toUtf8(a[i]);
}

std::vector<double> geoNumbersAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    std::vector<double> out;
    if (const auto info = ev::typedArrayInfo(v)) {
        if (info.elementKind == ev::elements::Float64) {
            out.resize(info.elementCount);
            if (!out.empty()) std::memcpy(out.data(), info.data, out.size() * 8);
            return out;
        }
        if (info.elementKind == ev::elements::Float32) {
            const auto* f = reinterpret_cast<const float*>(info.data);
            out.assign(f, f + info.elementCount);
            return out;
        }
    }
    if (!ev::isArray(v) && !ev::isTypedArray(v)) ev::throwTypeError("bro.geo: argument " + std::to_string(i + 1) + " must be an array of numbers");
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length")));
    if (n > kMaxHostListLength) ev::throwRangeError("bro.geo: the array is too long; a Float64Array may be longer");
    out.reserve(n);
    for (uint32_t k = 0; k < n; ++k) {
        const Value e = ev::getElement(v, k);
        out.push_back(ev::isNumber(e) ? ev::toDouble(e) : geo::kNaN);
    }
    return out;
}

std::vector<uint8_t> geoBytesAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        return {s.begin(), s.end()};
    }
    if (const auto t = ev::typedArrayInfo(v)) return {t.data, t.data + t.byteLength};
    if (const auto b = ev::arrayBufferInfo(v)) return {b.data, b.data + b.byteLength};
    if (!ev::isTypedArray(v) && !ev::isArrayBuffer(v)) ev::throwTypeError("bro.geo: bytes (a Uint8Array or an ArrayBuffer) or a string are needed");
    return {};
}

void geoUnzip(std::vector<uint8_t>& b) {
    if (b.size() < 18 || b[0] != 0x1F || b[1] != 0x8B) return;
    std::vector<uint8_t> out;
    std::string err;
    if (!office::gunzipBytes(b.data(), b.size(), kMaxUnpacked, out, err)) geo::fail(err);
    b.swap(out);
}

Value geoFloat64(const std::vector<double>& v) {
    const Value arr = ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(v.size()));
    if (!v.empty()) ev::fillTypedArray(arr, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(v.data()), v.size() * 8));
    return arr;
}

Value geoPair(Pt p) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) return ev::null();
    return hostArrayOf(2, [&](size_t i) -> Value { return ev::fromDouble(i ? p.y : p.x); });
}

void installGeoModule() {
    g_layerClass.install("GeoLayer", 0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError("GeoLayer: use bro.geo.read or bro.geo.from");
    }, decorateLayer, /*global=*/false);
    ObjectBuilder b;
    b.set("Layer", g_layerClass.constructor());
    b.def("readFile", 1, readFile);
    b.def("readBytes", 2, readBytes);
    b.def("encode", 4, encode);
    b.def("writeFile", 2, writeFile);
    b.def("readRange", 3, readRange);
    b.def("build", 6, build);
    b.def("points", 2, points);
    b.def("merge", 1, merge);
    b.def("withCrs", 2, withCrs);
    installGeoOps(b);
    installGeoDraw(b);
    installGeoMore(b);
    ev::setProperty(ev::globalValue("globalThis").value, "__bro_geo", b.get());
    ev::runEntry(bro_geo_main);
    ev::runEntry(bro_geo_view_main);
    runGeoMore();
}

}  // namespace bro::bronze_host
