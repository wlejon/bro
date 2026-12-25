// Ropes and cloth of a bro.dynamics world (docs/dynamics-api.js, class Thin) over dynamics/thin.h.

#include "bronze_host/native_dynamics_internal.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

using bro::dynamics::kWorld;
using bro::dynamics::Thin;
using bro::dynamics::World;

namespace {

// Into `out` when it is a Float32Array long enough, else into a new one.
template <typename At>
ev::Value give(std::size_t n, std::optional<ev::Value>& out, At at) {
    if (out && ev::isTypedArray(*out)) {
        auto info = ev::typedArrayInfo(*out);
        if (info.data && info.elementKind == ev::elements::Float32 && info.elementCount >= n) {
            auto* f = reinterpret_cast<float*>(info.data);
            for (std::size_t i = 0; i < n; i++) f[i] = static_cast<float>(at(i));
            return *out;
        }
        ev::throwRangeError("bro.dynamics: Thin: out is a Float32Array long enough");
    }
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; i++) v[i] = static_cast<float>(at(i));
    return makeF32Array(v);
}

bool flag(ev::Value obj, const char* key, bool otherwise) {
    ev::Value v = ev::getProperty(obj, key);
    return ev::isUndefined(v) ? otherwise : ev::toBool(v);
}

bool finite(const std::vector<float>& v) {
    for (float f : v) if (!std::isfinite(f)) return false;
    return true;
}

}  // namespace

std::unique_ptr<HostDynamicsThin> HostDynamicsWorld::addThin(ev::Value o) {
    if (!ev::isObject(o)) ev::throwTypeError("bro.dynamics: addThin: a description is an object");
    ev::Persistent op(o);
    bro::dynamics::ThinDesc d;
    d.points = readF32List(ev::getProperty(op.get(), "points"), "addThin");
    d.triangles = readI32List(ev::getProperty(op.get(), "triangles"), "addThin");
    const auto num = [&](const char* key, float& to) { to = static_cast<float>(readNumProp(op.get(), key, to)); };
    num("radius", d.radius);
    num("mass", d.mass);
    num("friction", d.friction);
    num("stretch", d.stretch);
    num("bend", d.bend);
    num("damping", d.damping);
    num("drag", d.drag);
    num("density", d.density);
    num("strength", d.strength);
    d.closed = flag(op.get(), "closed", false);
    d.keepShape = flag(op.get(), "keepShape", false);
    d.touchSelf = flag(op.get(), "touchSelf", true);
    d.layers = parseLayers(op.get());
    d.mask = parseMask(op.get());
    World* w = worldOf(worldId);
    const std::uint32_t id = w ? w->addThin(std::move(d)) : kWorld;
    if (id == kWorld) {
        ev::throwRangeError("bro.dynamics: addThin: points is x y z per point, each apart from the next, triangles three "
                            "points each with every point in one, radius and mass over 0, the rest 0 or more");
    }
    return std::make_unique<HostDynamicsThin>(worldId, namedId(id));
}

void HostDynamicsWorld::thinRateSet(double hertz) noexcept {
    if (World* w = worldOf(worldId)) w->setThinRate(static_cast<float>(hertz));
}

Thin* HostDynamicsThin::get() const noexcept {
    World* w = thinId < 0 ? nullptr : worldOf(worldId);
    return w ? w->thin(rawId(thinId)) : nullptr;
}

void HostDynamicsThin::destroy() noexcept {
    if (World* w = thinId < 0 ? nullptr : worldOf(worldId)) w->removeThin(rawId(thinId));
    thinId = -1;
}

double HostDynamicsThin::countGet() noexcept {
    const Thin* t = get();
    return t ? static_cast<double>(t->count()) : 0;
}

ev::Value HostDynamicsThin::positions(std::optional<ev::Value> out) {
    const Thin* t = get();
    return give(t ? t->x.size() : 0, out, [&](std::size_t i) { return t->x[i]; });
}

ev::Value HostDynamicsThin::velocities(std::optional<ev::Value> out) {
    const Thin* t = get();
    return give(t ? t->v.size() : 0, out, [&](std::size_t i) { return t->v[i]; });
}

ev::Value HostDynamicsThin::pulls(std::optional<ev::Value> out) {
    const Thin* t = get();
    return give(t ? t->edges.size() : 0, out, [&](std::size_t i) { return t->edges[i].pull; });
}

void HostDynamicsThin::place(ev::Value positions, std::optional<ev::Value> velocities) {
    ev::Persistent vel(velocities ? *velocities : ev::undefined());
    const std::vector<float> x = readF32List(positions, "place"), v = readF32List(vel.get(), "place");
    Thin* t = get();
    if (!t) return;
    if (x.size() != t->x.size() || (!v.empty() && v.size() != x.size()) || !finite(x) || !finite(v)) {
        ev::throwRangeError("bro.dynamics: Thin.place: x y z for every point");
    }
    t->x.assign(x.begin(), x.end());
    if (v.empty()) t->v.assign(x.size(), 0.0);
    else t->v.assign(v.begin(), v.end());
}

void HostDynamicsThin::hold(int32_t point, std::optional<ev::Value> where) {
    Thin::Hold h;
    h.point = point;
    double at[3];
    bool given = false;
    if (where && ev::isObject(*where)) {
        ev::Persistent wp(*where);
        ev::Value body = ev::getProperty(wp.get(), "body");
        if (ev::isUndefined(body)) {
            given = readVec3d(wp.get(), at);
        } else {
            h.body = rawId(static_cast<int32_t>(ev::toDouble(body)));
            given = readVec3d(ev::getProperty(wp.get(), "at"), at);
        }
    }
    World* w = worldOf(worldId);
    Thin* t = get();
    if (!w || !t) return;
    if (point < 0 || static_cast<std::size_t>(point) >= t->count()) ev::throwRangeError("bro.dynamics: Thin.hold: no such point");
    const double* here = &t->x[3 * static_cast<std::size_t>(point)];
    for (int k = 0; k < 3; k++) {
        if (!given) at[k] = here[k];
        if (!std::isfinite(at[k])) ev::throwRangeError("bro.dynamics: Thin.hold: a place is three numbers");
        h.from[k] = here[k];
        h.at[k] = at[k];
    }
    if (h.body != kWorld) {
        if (!w->hasBody(h.body)) ev::throwRangeError("bro.dynamics: Thin.hold: no such body");
        // Where that is on the body.
        const auto p = w->poseD(h.body);
        const double q[4] = {-p.q[0], -p.q[1], -p.q[2], p.q[3]};
        const double d[3] = {at[0] - p.p[0], at[1] - p.p[1], at[2] - p.p[2]};
        const double c[3] = {2 * (q[1] * d[2] - q[2] * d[1]), 2 * (q[2] * d[0] - q[0] * d[2]), 2 * (q[0] * d[1] - q[1] * d[0])};
        h.at[0] = d[0] + q[3] * c[0] + q[1] * c[2] - q[2] * c[1];
        h.at[1] = d[1] + q[3] * c[1] + q[2] * c[0] - q[0] * c[2];
        h.at[2] = d[2] + q[3] * c[2] + q[0] * c[1] - q[1] * c[0];
    }
    t->hold(h);
}

void HostDynamicsThin::lead(ev::Value positions) {
    const std::vector<float> to = readF32List(positions, "lead");
    Thin* t = get();
    if (!t) return;
    if (to.size() != t->x.size() || !finite(to)) ev::throwRangeError("bro.dynamics: Thin.lead: x y z for every point");
    t->lead(to);
}

void HostDynamicsThin::letGo(int32_t point) noexcept {
    if (Thin* t = get()) t->letGo(point);
}

void HostDynamicsThin::setWind(ev::Value wind) {
    std::vector<float> v = readF32List(wind, "setWind");
    Thin* t = get();
    if (!t) return;
    if ((!v.empty() && v.size() != 3 && v.size() != t->x.size()) || !finite(v)) {
        ev::throwRangeError("bro.dynamics: Thin.setWind: x y z, or x y z for every point");
    }
    t->wind = std::move(v);
}

bool HostDynamicsThin::cut(int32_t edge) noexcept {
    Thin* t = get();
    return t && t->cut(edge);
}

// Cords as an InstancedMesh draws tubes: from and to with their radii, and which way each end is cut.
ev::Value HostDynamicsWorld::cordTubes(std::optional<ev::Value> cords) {
    World* w = worldOf(worldId);
    std::vector<const Thin*> all;
    if (w && cords && !ev::isUndefined(*cords) && !ev::isNull(*cords)) {
        ev::Persistent list(*cords);
        if (!ev::isArray(list.get())) ev::throwTypeError("bro.dynamics: cordTubes: an array of cords (addThin), or none for all there are");
        const auto n = static_cast<std::uint32_t>(ev::toDouble(ev::getProperty(list.get(), "length")));
        for (std::uint32_t i = 0; i < n; i++) {
            ev::Persistent one(ev::getElement(list.get(), i));
            const double id = ev::isObject(one.get()) ? ev::toDouble(ev::getProperty(one.get(), "id")) : -1;
            const Thin* t = id >= 0 ? w->thin(static_cast<std::uint32_t>(id)) : nullptr;
            if (t && t->sheet()) ev::throwRangeError("bro.dynamics: cordTubes: a cloth is drawn by its triangles, not as a tube");
            if (t) all.push_back(t);
        }
    } else if (w) {
        for (std::uint32_t i = 0; i < w->thinCount(); i++) if (const Thin* t = w->thin(i); t && !t->sheet()) all.push_back(t);
    }
    std::vector<float> segments, tangents;
    for (const Thin* t : all) {
        const std::size_t n = t->edges.size();
        std::vector<std::array<double, 3>> way(n);
        for (std::size_t i = 0; i < n; i++) {
            double l = 0;
            for (std::size_t k = 0; k < 3; k++) {
                way[i][k] = t->x[3 * static_cast<std::size_t>(t->edges[i].b) + k] - t->x[3 * static_cast<std::size_t>(t->edges[i].a) + k];
                l += way[i][k] * way[i][k];
            }
            for (double& c : way[i]) c /= std::max(1e-12, std::sqrt(l));
        }
        const auto cut = [&](std::size_t i, std::ptrdiff_t by) {   // between an edge and the one before or after it
            std::array<double, 3> d = way[i];
            const bool first = by < 0 ? i == 0 : i + 1 == n;
            if (!first || t->desc.closed) {
                const std::size_t j = (i + n + static_cast<std::size_t>(by)) % n;
                double l = 0;
                if (!t->edges[j].cut) for (std::size_t k = 0; k < 3; k++) d[k] += way[j][k];
                for (double c : d) l += c * c;
                if (l > 1e-6) for (double& c : d) c /= std::sqrt(l);
                else d = way[i];
            }
            for (double c : d) tangents.push_back(static_cast<float>(c));
        };
        for (std::size_t i = 0; i < n; i++) {
            if (t->edges[i].cut) continue;
            for (const std::int32_t p : {t->edges[i].a, t->edges[i].b}) {
                for (std::size_t k = 0; k < 3; k++) segments.push_back(static_cast<float>(t->x[3 * static_cast<std::size_t>(p) + k]));
                segments.push_back(t->desc.radius);
            }
            cut(i, -1);
            cut(i, 1);
        }
    }
    ev::ObjectBuilder out;
    out.set("segments", makeF32Array(segments));
    out.set("tangents", makeF32Array(tangents));
    return out.build();
}

void HostDynamicsThin::haul(double speed) {
    Thin* t = get();
    if (!t) return;
    if (!std::isfinite(speed)) ev::throwRangeError("bro.dynamics: Thin.haul: a speed is a number (m/s)");
    if (!t->winds()) ev::throwRangeError("bro.dynamics: Thin.haul: only a cord that is not closed and keeps no shape is wound in");
    t->hauls = speed;
}

double HostDynamicsThin::lengthGet() const noexcept {
    const Thin* t = get();
    return t && !t->sheet() ? t->length() : 0;
}

ev::Value HostDynamicsThin::triangles() {
    const Thin* t = get();
    return makeI32Array(t ? t->desc.triangles : std::vector<std::int32_t>{});
}

ev::Value HostDynamicsThin::sources() {
    const Thin* t = get();
    return makeI32Array(t ? t->source : std::vector<std::int32_t>{});
}

double HostDynamicsThin::tornGet() const noexcept {
    const Thin* t = get();
    return t ? t->torn : 0;
}

void installDynamicsThinClass() {
    using T = HostDynamicsThin;
    ev::bindClass<T>(false)
        .nonConstructible()
        .method<&T::destroy>("destroy")
        .prop<&T::idGet>("id")
        .prop<&T::countGet>("count")
        .method<&T::positions>("positions")
        .method<&T::velocities>("velocities")
        .method<&T::place>("place")
        .method<&T::hold>("hold")
        .method<&T::lead>("lead")
        .method<&T::letGo>("letGo")
        .method<&T::setWind>("setWind")
        .method<&T::pulls>("pulls")
        .method<&T::cut>("cut")
        .method<&T::haul>("haul")
        .prop<&T::lengthGet>("length")
        .method<&T::triangles>("triangles")
        .method<&T::sources>("sources")
        .prop<&T::tornGet>("torn")
        .install();
}

}  // namespace bro::bronze_host::dynamics_detail
