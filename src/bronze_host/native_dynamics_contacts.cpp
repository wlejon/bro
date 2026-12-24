// What presses on what in a bro.dynamics world (docs/dynamics-api.js, World.contacts), and a picture
// of it in a scene (World.showContacts).

#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/host_values.h"
#include "embed/embed_object_builder.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

using bro::dynamics::ContactPoint;
using bro::dynamics::World;

namespace {

ev::Value triple(const auto* v) {
    return ev::hostArrayOf(3, [&](std::size_t i) { return ev::fromDouble(static_cast<double>(v[i])); });
}

ev::Value sideOf(const ContactPoint::Side& s) {
    ev::ObjectBuilder o;
    if (s.thin == bro::dynamics::kWorld) {
        o.set("body", static_cast<double>(namedId(s.body)));
        return o.build();
    }
    o.set("thin", static_cast<double>(namedId(s.thin)));
    o.set("points", ev::hostArrayOf(static_cast<std::size_t>(s.count), [&](std::size_t i) { return ev::fromDouble(s.points[i]); }));
    return o.build();
}

// Those of `of`: a body's number, a Thin, or nothing for all there are.
std::vector<ContactPoint> gather(int32_t worldId, std::optional<ev::Value> of, const char* what) {
    std::vector<ContactPoint> list;
    World* w = worldOf(worldId);
    if (!of || ev::isUndefined(*of) || ev::isNull(*of)) {
        if (w) w->contacts(list);
        return list;
    }
    if (ev::isNumber(*of)) {
        const std::uint32_t body = rawId(static_cast<int32_t>(ev::toDouble(*of)));
        if (w && !w->hasBody(body)) ev::throwRangeError(std::string("bro.dynamics: ") + what + ": no such body");
        if (w) w->contactsOf(body, list);
        return list;
    }
    auto* t = static_cast<HostDynamicsThin*>(g_dynamicsThinClass.unwrap(*of));
    if (!t || t->worldId != worldId) {
        ev::throwTypeError(std::string("bro.dynamics: ") + what + ": of a body (its number), a Thin of this world, or left out for all");
    }
    if (w) w->contactsOfThin(rawId(t->thinId), list);
    return list;
}

// self.name(arg), or nothing when it has no such method or that throws.
std::optional<ev::Value> callOn(ev::Value self, const char* name, ev::Value arg) {
    ev::Persistent on(self), with(arg);
    ev::Persistent fn(ev::getProperty(on.get(), name));
    if (!ev::isFunction(fn.get())) return std::nullopt;
    const ev::Value args[] = {with.get()};
    const ev::CallResult r = ev::call(fn.get(), on.get(), args);
    if (r.thrown) return std::nullopt;
    return r.value;
}

}  // namespace

ev::Value HostDynamicsWorld::contacts(std::optional<ev::Value> of) {
    const std::vector<ContactPoint> list = gather(worldId, of, "contacts");
    return ev::hostArrayOf(list.size(), [&](std::size_t i) {
        const ContactPoint& c = list[i];
        ev::ObjectBuilder o;
        o.set("a", sideOf(c.a));
        o.set("b", sideOf(c.b));
        o.set("at", triple(c.at));
        o.set("normal", triple(c.normal));
        o.set("press", static_cast<double>(c.press));
        o.set("friction", triple(c.friction));
        o.set("grip", static_cast<double>(c.grip));
        o.set("slide", static_cast<double>(c.slide));
        o.set("gap", static_cast<double>(c.gap));
        return o.build();
    });
}

ev::Value HostDynamicsWorld::warnings() {
    const World* w = worldOf(worldId);
    if (!w) return makeEmptyArray();
    return ev::hostArrayOf(w->warnings().size(), [&](std::size_t i) {
        const bro::dynamics::Warning& g = w->warnings()[i];
        ev::ObjectBuilder o;
        o.set("kind", g.kind);
        o.set("text", g.text);
        if (g.body != bro::dynamics::kWorld) o.set("body", static_cast<double>(g.body));
        if (g.thin != bro::dynamics::kWorld) o.set("thin", static_cast<double>(g.thin));
        o.set("times", static_cast<double>(g.times));
        return o.build();
    });
}

ev::Value HostDynamicsWorld::showContacts(ev::Value scene, std::optional<ev::Value> options) {
    if (!ev::isObject(scene)) ev::throwTypeError("bro.dynamics: showContacts: a scene to show them in comes first");
    ev::Persistent into(scene), opts(options ? *options : ev::undefined());
    std::optional<ev::Value> of;
    double size = 0.1;
    if (ev::isObject(opts.get())) {
        size = readNumProp(opts.get(), "size", size);
        if (!(size > 0) || !std::isfinite(size)) ev::throwRangeError("bro.dynamics: showContacts: size is metres, more than 0");
        of = ev::getProperty(opts.get(), "of");
    }
    const std::vector<ContactPoint> list = gather(worldId, of, "showContacts");
    float most = 0;
    for (const ContactPoint& c : list) most = std::max(most, c.press);
    std::vector<float> x, colours;
    std::vector<uint32_t> tri;
    // A three-sided spike from `at` along `d`, its length by the root of the force and never under a
    // fifth of the longest, so that a cloth's show beside a stone's.
    const auto spike = [&](const double at[3], const float d[3], float r, float g, float b) {
        const double f = std::sqrt(double(d[0]) * d[0] + double(d[1]) * d[1] + double(d[2]) * d[2]);
        if (!(f > 1e-9) || !(most > 0)) return;
        const double l = size * (0.2 + 0.8 * std::sqrt(std::min(1.0, f / most))), wide = 0.04 * size;
        const double n[3] = {d[0] / f, d[1] / f, d[2] / f};
        const int e = std::abs(n[0]) < std::abs(n[1]) ? (std::abs(n[0]) < std::abs(n[2]) ? 0 : 2) : std::abs(n[1]) < std::abs(n[2]) ? 1 : 2;
        double u[3] = {0, 0, 0};
        u[e] = 1;
        double v[3] = {n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0]};
        const double lv = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        for (double& k : v) k /= lv;
        const double o[3] = {n[1] * v[2] - n[2] * v[1], n[2] * v[0] - n[0] * v[2], n[0] * v[1] - n[1] * v[0]};
        const auto first = static_cast<uint32_t>(x.size() / 3);
        for (int i = 0; i < 4; i++) {
            const double turn = i * 2 * 3.14159265358979 / 3, c = i < 3 ? wide * std::cos(turn) : 0, s = i < 3 ? wide * std::sin(turn) : 0;
            for (int k = 0; k < 3; k++) x.push_back(static_cast<float>(at[k] + v[k] * c + o[k] * s + (i == 3 ? n[k] * l : 0)));
            colours.insert(colours.end(), {r, g, b, 1.0f});
        }
        for (uint32_t i : {0u, 1u, 3u, 1u, 2u, 3u, 2u, 0u, 3u, 0u, 2u, 1u}) tri.push_back(first + i);
    };
    for (const ContactPoint& c : list) {
        const float n[3] = {c.normal[0] * c.press, c.normal[1] * c.press, c.normal[2] * c.press};
        const bool slips = c.grip > 0.98f || (c.grip == 0 && c.slide > 1e-3f);
        if (slips) spike(c.at, n, 1.0f, 0.05f, 0.02f);
        else spike(c.at, n, c.grip, 0.8f - 0.3f * c.grip, 0.05f);
        spike(c.at, c.friction, 0.05f, 0.25f, 1.0f);
    }
    const bool any = !tri.empty();
    if (!any) {   // (a mesh of nothing is not one)
        x.assign(9, 0);
        colours.assign(12, 0);
        tri = {0, 1, 2};
    }
    ev::ObjectBuilder build;
    build.set("positions", makeFloat32Array(x));
    build.set("colors", makeFloat32Array(colours));
    build.set("indices", makeUint32Array(tri));
    build.set("unlit", true);
    build.set("twoSided", true);
    build.set("castsShadow", false);
    build.set("depthBias", -1e7);   // before what would hide it
    const ev::Persistent mesh(build.build());
    // The node there is, unless it has been destroyed or this is another scene.
    if (!shownIn || !(shownIn->get() == into.get()) || !callOn(shown->get(), "updateMesh", mesh.get())) {
        const std::optional<ev::Value> made = callOn(into.get(), "createMesh", mesh.get());
        if (!made) ev::throwTypeError("bro.dynamics: showContacts: a scene to show them in comes first");
        shown = std::make_shared<ev::Persistent>(*made);
        shownIn = std::make_shared<ev::Persistent>(into.get());
    }
    ev::setProperty(shown->get(), "visible", ev::fromBool(any));
    return shown->get();
}

}  // namespace bro::bronze_host::dynamics_detail
