// Networks, rounds, OpenStreetMap and NMEA for script (docs/geo-net-api.js).

#include "geo/bind/geo_more.h"

#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"
#include "geo/roads.h"

#include <algorithm>

namespace bro::bronze_host {

using geo::Network;
using geo::Pt;
using geo::Snap;

namespace {

HostClass g_networkClass;

const Network& selfNetwork(Value v) {
    const auto* p = static_cast<const Network*>(g_networkClass.unwrap(v));
    if (!p) ev::throwTypeError("bro.geo: not a GeoNetwork");
    return *p;
}
std::vector<Pt> placesAt(std::span<const Value> a, size_t i) {
    const std::vector<double> xy = geoNumbersAt(a, i);
    std::vector<Pt> out(xy.size() / 2);
    for (size_t k = 0; k < out.size(); ++k) out[k] = {xy[k * 2], xy[k * 2 + 1]};
    return out;
}
std::vector<Snap> snapAll(const Network& n, const std::vector<Pt>& places, double reach) {
    std::vector<Snap> out(places.size());
    for (size_t i = 0; i < places.size(); ++i)
        if (const auto s = n.snap(places[i], reach, 1); !s.empty()) out[i] = s[0];
    return out;
}
double reachAt(std::span<const Value> a, size_t i) { return hasArg(a, i) ? numAt(a, i) : 1000; }

Value snapValue(const Snap& s) {
    if (s.road == geo::kNever) return ev::null();
    ObjectBuilder o;
    o.set("point", geoPair(s.at));
    o.set("distance", s.away);
    o.set("road", s.road);
    o.set("t", s.t);
    return o.get();
}

// route(places, reach): through all of them, or null.
Value routeFn(Value v, std::span<const Value> a) {
    const Network& n = selfNetwork(v);
    const std::vector<Pt> places = placesAt(a, 0);
    if (places.size() < 2) ev::throwTypeError("GeoNetwork.route: two places or more are needed");
    const std::vector<Snap> at = snapAll(n, places, reachAt(a, 1));
    std::vector<double> xy, legSeconds, legMetres, stepSeconds, stepMetres, turns;
    std::vector<uint32_t> points, legOf;
    std::vector<std::string> names;
    double seconds = 0, metres = 0;
    for (size_t i = 0; i + 1 < at.size(); ++i) {
        if (at[i].road == geo::kNever || at[i + 1].road == geo::kNever) return ev::null();
        const geo::Route r = n.route(at[i], at[i + 1]);
        if (!r.found) return ev::null();
        const auto base = static_cast<uint32_t>(xy.size() / 2);
        for (const Pt& p : r.line) xy.push_back(p.x), xy.push_back(p.y);
        for (const auto& s : r.steps) {
            names.push_back(n.name(s.name));
            stepSeconds.push_back(s.seconds), stepMetres.push_back(s.metres), turns.push_back(s.turn);
            points.push_back(base + s.point);
            legOf.push_back(static_cast<uint32_t>(i));
        }
        legSeconds.push_back(r.seconds), legMetres.push_back(r.metres);
        seconds += r.seconds, metres += r.metres;
    }
    ObjectBuilder o;
    o.set("seconds", seconds);
    o.set("metres", metres);
    o.set("xy", geoFloat64(xy));
    o.set("legs", hostArrayOf(legSeconds.size(), [&](size_t i) -> Value {
        ObjectBuilder leg;
        leg.set("seconds", legSeconds[i]);
        leg.set("metres", legMetres[i]);
        return leg.get();
    }));
    o.set("steps", hostArrayOf(names.size(), [&](size_t i) -> Value {
        ObjectBuilder s;
        s.set("name", ev::fromUtf8(names[i]));
        s.set("seconds", stepSeconds[i]);
        s.set("metres", stepMetres[i]);
        s.set("turn", turns[i]);
        s.set("point", points[i]);
        s.set("leg", legOf[i]);
        return s.get();
    }));
    return o.get();
}

// matrix(from, to, reach)
Value matrixFn(Value v, std::span<const Value> a) {
    const Network& n = selfNetwork(v);
    const auto from = snapAll(n, placesAt(a, 0), reachAt(a, 2)), to = snapAll(n, placesAt(a, 1), reachAt(a, 2));
    const std::vector<geo::Leg> legs = n.matrix(from, to);
    std::vector<double> seconds(legs.size()), metres(legs.size());
    for (size_t i = 0; i < legs.size(); ++i) seconds[i] = legs[i].seconds, metres[i] = std::isfinite(legs[i].seconds) ? legs[i].metres : geo::kInf;
    ObjectBuilder o;
    o.set("seconds", geoFloat64(seconds));
    o.set("metres", geoFloat64(metres));
    o.set("rows", static_cast<double>(from.size()));
    o.set("columns", static_cast<double>(to.size()));
    return o.get();
}

void decorateNetwork(ObjectBuilder& b) {
    b.accessor("roads", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(selfNetwork(v).roads())); }, nullptr);
    b.accessor("junctions", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(selfNetwork(v).junctions())); }, nullptr);
    b.accessor("shortcuts", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(static_cast<double>(selfNetwork(v).shortcuts())); }, nullptr);
    b.accessor("bounds", [](Value v, std::span<const Value>) -> Value {
        const geo::Box x = selfNetwork(v).box();
        const double n[4] = {x.x0, x.y0, x.x1, x.y1};
        return hostArrayOf(4, [&](size_t i) -> Value { return ev::fromDouble(n[i]); });
    }, nullptr);
    b.def("_route", 2, routeFn);
    b.def("_matrix", 3, matrixFn);
    b.def("_snap", 3, [](Value v, std::span<const Value> a) -> Value {
        const Network& n = selfNetwork(v);
        const auto s = n.snap(geoPointAt(a, 0), reachAt(a, 1), 1);
        return s.empty() ? ev::null() : snapValue(s[0]);
    });
    // _isochrones(place, seconds, off-road km/h, reach)
    b.def("_isochrones", 4, [](Value v, std::span<const Value> a) -> Value {
        const Network& n = selfNetwork(v);
        const auto s = n.snap(geoPointAt(a, 0), reachAt(a, 3), 1);
        const std::vector<double> limits = geoNumbersAt(a, 1);
        for (const double t : limits)
            if (!(t > 0 && t < 4e7)) ev::throwRangeError("GeoNetwork.isochrones: the times are minutes above 0");
        return s.empty() ? ev::null() : makeGeoLayer(n.isochrones(s[0], limits, numAt(a, 2)));
    });
    // _reached(place, seconds, reach)
    b.def("_reached", 3, [](Value v, std::span<const Value> a) -> Value {
        const Network& n = selfNetwork(v);
        const auto s = n.snap(geoPointAt(a, 0), reachAt(a, 2), 1);
        return s.empty() ? ev::null() : makeGeoLayer(n.reachedLines(n.within(s[0], numAt(a, 1)), numAt(a, 1)));
    });
    // _match(places, sigma, reach)
    b.def("_match", 3, [](Value v, std::span<const Value> a) -> Value {
        const Network& n = selfNetwork(v);
        const std::vector<Pt> track = placesAt(a, 0);
        std::vector<Snap> placed;
        geo::Layer l = n.match(track, numAt(a, 1), numAt(a, 2), placed);
        std::vector<double> xy, away;
        std::vector<int32_t> road;
        for (const Snap& s : placed) {
            const bool on = s.road != geo::kNever;
            xy.push_back(on ? s.at.x : geo::kNaN), xy.push_back(on ? s.at.y : geo::kNaN);
            away.push_back(on ? s.away : geo::kNaN);
            road.push_back(on ? static_cast<int32_t>(s.road) : -1);
        }
        ObjectBuilder o;
        o.set("layer", makeGeoLayer(std::move(l)));
        o.set("points", geoFloat64(xy));
        o.set("distances", geoFloat64(away));
        o.set("roads", makeInt32Array(road));
        return o.get();
    });
    b.def("layer", 0, [](Value v, std::span<const Value>) -> Value { return makeGeoLayer(selfNetwork(v).layer()); });
    b.def("bytes", 0, [](Value v, std::span<const Value>) -> Value { return makeUint8Array(selfNetwork(v).save()); });
}

Value made(std::unique_ptr<Network> n) { return g_networkClass.createInstance(std::move(n)); }

// networkOfOsm(source, mode, speed names, speeds, top, signal seconds)
Value networkOfOsm(Value, std::span<const Value> a) {
    geo::TravelProfile p;
    const std::string mode = geoTextAt(a, 1);
    if (mode == "bike") p.mode = geo::TravelProfile::Mode::Bike;
    else if (mode == "foot") p.mode = geo::TravelProfile::Mode::Foot;
    else if (mode != "car") ev::throwTypeError("bro.geo.network: by is 'car', 'bike' or 'foot'");
    const auto names = geoTextsAt(a, 2);
    const auto speeds = geoNumbersAt(a, 3);
    for (size_t i = 0; i < std::min(names.size(), speeds.size()); ++i) p.speeds[names[i]] = speeds[i];
    p.top = numAt(a, 4);
    p.signal = numAt(a, 5);
    const geo::OsmFile file(geoSourceAt(a, 0));
    return made(std::make_unique<Network>(geo::roadsOfOsm(file, p)));
}
// networkOfLayer(layer, speed, oneway, km/h)
Value networkOfLayer(Value, std::span<const Value> a) {
    return made(std::make_unique<Network>(geo::roadsOfLayer(geoLayerAt(a, 0).l, geoTextAt(a, 1), geoTextAt(a, 2), numAt(a, 3))));
}
Value networkOfBytes(Value, std::span<const Value> a) {
    const auto s = geoSourceAt(a, 0);
    std::vector<uint8_t> b(static_cast<size_t>(s->size()));
    if (!b.empty() && !s->read(0, b.data(), b.size())) geo::fail("the file could not be read");
    return made(std::make_unique<Network>(std::span<const uint8_t>(b)));
}

// osm(source, rules ("key" or "key=value"), tags, points, lines, areas, box)
Value osmFn(Value, std::span<const Value> a) {
    geo::OsmQuery q;
    for (const std::string& r : geoTextsAt(a, 1)) {
        const size_t eq = r.find('=');
        const std::string key = r.substr(0, eq);
        auto it = std::find_if(q.any.begin(), q.any.end(), [&](const auto& x) { return x.key == key; });
        if (it == q.any.end()) it = q.any.insert(q.any.end(), geo::OsmQuery::Rule{key, {}});
        if (eq != std::string::npos) it->values.push_back(r.substr(eq + 1));
    }
    q.tags = geoTextsAt(a, 2);
    q.points = boolAt(a, 3), q.lines = boolAt(a, 4), q.areas = boolAt(a, 5);
    q.box = geoBoxAt(a, 6);
    const geo::OsmFile file(geoSourceAt(a, 0));
    return makeGeoLayer(geo::readOsm(file, q));
}

// tours(cost, n, stops [row, load, service, opens, closes], vehicles [capacity,
// starts, ends, most, depot, home], open, cost of a vehicle, steps, seed)
Value toursFn(Value, std::span<const Value> a) {
    geo::TourProblem p;
    p.cost = geoNumbersAt(a, 0);
    p.n = u32At(a, 1);
    const auto stops = geoNumbersAt(a, 2), vehicles = geoNumbersAt(a, 3);
    for (size_t i = 0; i + 4 < stops.size(); i += 5) {
        p.row.push_back(satCast<uint32_t>(stops[i]));
        p.stops.push_back({stops[i + 1], stops[i + 2], stops[i + 3], stops[i + 4]});
    }
    for (size_t i = 0; i + 5 < vehicles.size(); i += 6)
        p.vehicles.push_back({vehicles[i], vehicles[i + 1], vehicles[i + 2], vehicles[i + 3], satCast<uint32_t>(vehicles[i + 4]), satCast<uint32_t>(vehicles[i + 5])});
    p.open = boolAt(a, 4);
    p.vehicleCost = std::max(0.0, numAt(a, 5));
    p.steps = u32At(a, 6);
    p.seed = u32At(a, 7);
    const geo::TourPlan plan = geo::planTours(p);
    ObjectBuilder o;
    o.set("rounds", hostArrayOf(plan.rounds.size(), [&](size_t i) -> Value { return makeUint32Array(plan.rounds[i]); }));
    o.set("left", makeUint32Array(plan.left));
    o.set("cost", plan.cost);
    return o.get();
}

Value nmea(Value, std::span<const Value> a) {
    const auto b = geoBytesAt(a, 0);
    return makeGeoLayer(geo::readNmea({reinterpret_cast<const char*>(b.data()), b.size()}));
}

}  // namespace

void installGeoNet(ObjectBuilder& b) {
    g_networkClass.install("GeoNetwork", 0, [](Value, std::span<const Value>) -> Value { return ev::throwTypeError("GeoNetwork: use bro.geo.network"); }, decorateNetwork, /*global=*/false);
    b.set("Network", g_networkClass.constructor());
    b.def("networkOfOsm", 6, networkOfOsm);
    b.def("networkOfLayer", 4, networkOfLayer);
    b.def("networkOfBytes", 1, networkOfBytes);
    b.def("osm", 7, osmFn);
    b.def("tours", 8, toursFn);
    b.def("nmea", 1, nmea);
}

}  // namespace bro::bronze_host
