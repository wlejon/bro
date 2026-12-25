// Triangles between edges for script (docs/geo-mesh-api.js).

#include "geo/bind/geo_more.h"

#include "bronze_host/host_values.h"
#include "geo/triangulate.h"

#include <cmath>
#include <optional>

namespace bro::bronze_host {

namespace {

// What a `size` function threw, carried past the mesher and thrown again after it.
struct Thrown : std::runtime_error {
    Thrown() : std::runtime_error("bro.geo.triangulate: size") {}
};

std::vector<uint32_t> indicesAt(std::span<const Value> a, size_t i) {
    std::vector<uint32_t> v;
    if (!readU32Vector(argAt(a, i), v)) ev::throwTypeError("bro.geo.triangulate: edges are pairs of point numbers");
    return v;
}

// triangulate(xy, edges, markers, holes, regions, [angle, area, size, most], hull, size function)
// regions: x, y, marker and area in turn.
Value triangulateFn(Value, std::span<const Value> a) {
    geo::MeshInput in;
    const std::vector<double> xy = geoNumbersAt(a, 0), markers = geoNumbersAt(a, 2), holes = geoNumbersAt(a, 3), regions = geoNumbersAt(a, 4), o = geoNumbersAt(a, 5);
    const std::vector<uint32_t> edges = indicesAt(a, 1);
    if (o.size() < 4) ev::throwTypeError("bro.geo.triangulate: the options are missing");
    if (xy.size() / 2 > 500'000'000) ev::throwRangeError("bro.geo.triangulate: too many points");
    for (size_t i = 0; i + 1 < xy.size(); i += 2) in.points.push_back({xy[i], xy[i + 1]});
    for (size_t e = 0; 2 * e + 1 < edges.size(); ++e) in.edges.push_back({edges[2 * e], edges[2 * e + 1], e < markers.size() && std::isfinite(markers[e]) ? satCast<int32_t>(markers[e]) : 0});
    for (size_t i = 0; i + 1 < holes.size(); i += 2) in.holes.push_back({holes[i], holes[i + 1]});
    for (size_t i = 0; i + 3 < regions.size(); i += 4) in.regions.push_back({{regions[i], regions[i + 1]}, satCast<int32_t>(regions[i + 2]), regions[i + 3]});
    in.angle = o[0], in.area = o[1], in.most = satCast<uint32_t>(o[3]);
    in.hull = boolAt(a, 6);
    if (const double s = o[2]; s > 0) in.size = [s](geo::Pt) { return s; };
    ev::Persistent size(argAt(a, 7)), thrown;
    if (ev::isFunction(size.get()))
        in.size = [&](geo::Pt p) {
            const Value at[2] = {ev::fromDouble(p.x), ev::fromDouble(p.y)};
            const ev::CallResult r = ev::call(size.get(), ev::undefined(), std::span<const Value>(at, 2));
            if (r.thrown) {
                thrown.set(r.value);
                throw Thrown();
            }
            return ev::isNumber(r.value) ? ev::toDouble(r.value) : geo::kNaN;
        };
    std::optional<geo::TriangleMesh> m;
    bool rethrow = false;
    try {
        m = geo::triangulate(in);
    } catch (const Thrown&) {
        rethrow = true;
    }
    if (rethrow) return ev::throwValue(thrown.get());

    std::vector<double> points;
    points.reserve(m->points.size() * 2);
    for (const geo::Pt& p : m->points) points.push_back(p.x), points.push_back(p.y);
    std::vector<uint32_t> ends;
    std::vector<int32_t> marks;
    for (const geo::MeshEdge& e : m->edges) ends.push_back(e.a), ends.push_back(e.b), marks.push_back(e.marker);
    ObjectBuilder b;
    b.set("points", geoFloat64(points));
    b.set("triangles", makeUint32Array(m->corner));
    b.set("twins", makeInt32Array(m->twin));
    b.set("regions", makeInt32Array(m->region));
    b.set("edges", makeUint32Array(ends));
    b.set("markers", makeInt32Array(marks));
    b.set("smallestAngle", m->smallestAngle);
    b.set("thin", m->thin);
    b.set("complete", m->complete);
    return b.get();
}

}  // namespace

void installGeoMesh(ObjectBuilder& b) { b.def("triangulate", 8, triangulateFn); }

}  // namespace bro::bronze_host
