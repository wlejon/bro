// `bro.dynamics.createSolid` (docs/dynamics-api.js): a Solid (src/dynamics/solid.h), the
// world of boxes and the joints that bend, stay bent and break.

#include "bronze_host/host_runtime.h"
#include "bronze_host/native_dynamics_internal.h"
#include "dynamics/solid.h"
#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "engine/engine.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

using bro::dynamics::Solid;

double num(ev::Value o, const char* k, double d) {
    if (!ev::isObject(o)) return d;
    const ev::Value v = ev::getProperty(o, k);
    return ev::isNumber(v) ? ev::toDouble(v) : d;
}

void finite(const char* what, std::initializer_list<float> vs) {
    for (const float v : vs)
        if (!std::isfinite(v)) ev::throwTypeError(std::string("Solid.") + what + ": every number must be finite");
}

}  // namespace

struct HostSolid {
    std::unique_ptr<Solid> solid;

    explicit HostSolid(std::optional<ev::Value> options) {
        bro::dynamics::SolidDesc d;
        if (options && ev::isObject(*options)) {
            readVec3(ev::getProperty(*options, "gravity"), d.gravity);
            const ev::Value gv = ev::getProperty(*options, "ground");
            if (ev::isNull(gv) || (ev::isBool(gv) && !ev::toBool(gv))) {
                d.hasGround = false;
            } else if (ev::isNumber(gv)) {
                d.groundY = static_cast<float>(ev::toDouble(gv));
            }
            d.substeps = static_cast<int>(num(*options, "substeps", d.substeps));
            d.workers = static_cast<int>(num(*options, "workers", d.workers));
        }
        solid = std::make_unique<Solid>(d);
    }

    Solid& get(const char* what) {
        if (!solid) ev::throwTypeError(std::string("Solid.") + what + ": the solid is destroyed");
        return *solid;
    }

    ~HostSolid() { destroy(); }

    void destroy() noexcept {
        if (solid) {
            if (auto* eng = hostEngine()) {
                if (auto* wa = eng->existingWorldAudio()) wa->dynamicsBridge().unbindSolid(wa, solid.get());
            }
            solid.reset();
        }
    }

    int32_t groundGet() noexcept { return static_cast<int32_t>(Solid::kGround); }

    int32_t addBox(ev::Value o) {
        Solid& s = get("addBox");
        if (!ev::isObject(o)) ev::throwTypeError("Solid.addBox takes an object");
        bro::dynamics::SolidBoxDesc d;
        readVec3(ev::getProperty(o, "position"), d.p);
        readQuat(ev::getProperty(o, "rotation"), d.q);
        readVec3(ev::getProperty(o, "half"), d.half);
        readVec3(ev::getProperty(o, "velocity"), d.v);
        readVec3(ev::getProperty(o, "angular"), d.w);
        d.mass = static_cast<float>(num(o, "mass", 1));
        d.friction = static_cast<float>(num(o, "friction", 0.6));
        const ev::Value asleep = ev::getProperty(o, "asleep");
        d.asleep = ev::isBool(asleep) && ev::toBool(asleep);
        const ev::Value matV = ev::getProperty(o, "material");
        if (ev::isString(matV)) d.material = ev::toUtf8(matV);
        finite("addBox", {d.p[0], d.p[1], d.p[2], d.q[0], d.q[1], d.q[2], d.q[3], d.half[0], d.half[1], d.half[2],
                          d.v[0], d.v[1], d.v[2], d.w[0], d.w[1], d.w[2], d.mass, d.friction});
        if (d.mass < 0) ev::throwRangeError("Solid.addBox: mass must be 0 (fixed) or more");
        return static_cast<int32_t>(s.addBox(d));
    }

    int32_t addJoint(ev::Value o) {
        Solid& s = get("addJoint");
        if (!ev::isObject(o)) ev::throwTypeError("Solid.addJoint takes an object");
        bro::dynamics::SolidJointDesc d;
        d.a = static_cast<std::uint32_t>(num(o, "a", -1));
        d.b = static_cast<std::uint32_t>(num(o, "b", -1));
        readVec3(ev::getProperty(o, "at"), d.at);
        // (`strength`: all three ways at once; each named one over it.)
        const double strength = num(o, "strength", 1e30);
        d.compression = static_cast<float>(num(o, "compression", strength));
        d.tension = static_cast<float>(num(o, "tension", strength));
        d.shear = static_cast<float>(num(o, "shear", strength));
        d.torque = static_cast<float>(num(o, "torque", d.torque));
        d.give = static_cast<float>(num(o, "give", d.give));
        d.bend = static_cast<float>(num(o, "bend", d.bend));
        finite("addJoint", {d.at[0], d.at[1], d.at[2], d.compression, d.tension, d.shear, d.torque, d.give, d.bend});
        const std::uint32_t id = s.addJoint(d);
        if (id == ~0u) ev::throwRangeError("Solid.addJoint: a and b are two bodies of the solid");
        return static_cast<int32_t>(id);
    }

    // addBoxes(rows, {asleep, friction}?): a box a row of 11 floats (position 3, rotation 4,
    // half 3, mass); the first's body (the rest follow it, one apart).
    int32_t addBoxes(ev::Value rows, std::optional<ev::Value> options) {
        Solid& s = get("addBoxes");
        if (!ev::isTypedArray(rows)) ev::throwTypeError("Solid.addBoxes: rows is a Float32Array");
        const auto info = ev::typedArrayInfo(rows);
        if (!info.data || info.elementKind != ev::elements::Float32 || info.elementCount % 11)
            ev::throwTypeError("Solid.addBoxes: rows is a Float32Array of 11 floats a box");
        const float* r = reinterpret_cast<const float*>(info.data);
        const std::size_t n = info.elementCount / 11;
        bro::dynamics::SolidBoxDesc d;
        d.friction = options ? static_cast<float>(num(*options, "friction", 0.6)) : 0.6f;
        if (options && ev::isObject(*options)) {
            const ev::Value asleep = ev::getProperty(*options, "asleep");
            d.asleep = ev::isBool(asleep) && ev::toBool(asleep);
            const ev::Value matV = ev::getProperty(*options, "material");
            if (ev::isString(matV)) d.material = ev::toUtf8(matV);
        }
        for (std::size_t i = 0; i < n * 11; i++)
            if (!std::isfinite(r[i])) ev::throwTypeError("Solid.addBoxes: every number must be finite");
        for (std::size_t i = 0; i < n; i++)
            if (r[i * 11 + 10] < 0) ev::throwRangeError("Solid.addBoxes: mass must be 0 (fixed) or more");
        int32_t first = static_cast<int32_t>(s.bodyCount());
        for (std::size_t i = 0; i < n; i++, r += 11) {
            std::copy(r, r + 3, d.p);
            std::copy(r + 3, r + 7, d.q);
            std::copy(r + 7, r + 10, d.half);
            d.mass = r[10];
            s.addBox(d);
        }
        return first;
    }

    // addJoints(pairs, params, {stride, base}?): a joint a pair of bodies (pairs: an
    // Int32Array, `stride` ints a joint, a and b first, each plus `base`) and a row of
    // params (a Float32Array, 9 a joint: at 3, compression, tension, shear, torque, give,
    // bend); the first's id (the rest follow it, one apart).
    int32_t addJoints(ev::Value pairs, ev::Value params, std::optional<ev::Value> options) {
        Solid& s = get("addJoints");
        if (!ev::isTypedArray(pairs) || !ev::isTypedArray(params)) ev::throwTypeError("Solid.addJoints: an Int32Array of pairs and a Float32Array of params");
        const auto pi = ev::typedArrayInfo(pairs), qi = ev::typedArrayInfo(params);
        const int stride = options ? static_cast<int>(num(*options, "stride", 2)) : 2;
        const double base = options ? num(*options, "base", 0) : 0;
        if (stride < 2) ev::throwRangeError("Solid.addJoints: stride is 2 or more");
        if (!pi.data || pi.elementKind != ev::elements::Int32 || !qi.data || qi.elementKind != ev::elements::Float32 ||
            pi.elementCount % stride || qi.elementCount != pi.elementCount / stride * 9)
            ev::throwTypeError("Solid.addJoints: `stride` ints and 9 floats a joint");
        const auto* p = reinterpret_cast<const int32_t*>(pi.data);
        const float* q = reinterpret_cast<const float*>(qi.data);
        const std::size_t n = pi.elementCount / stride, bodies = s.bodyCount();
        for (std::size_t i = 0; i < n * 9; i++)
            if (!std::isfinite(q[i])) ev::throwTypeError("Solid.addJoints: every number must be finite");
        for (std::size_t i = 0; i < n; i++) {
            const double a = p[i * stride] + base, b = p[i * stride + 1] + base;
            if (!(a >= 0 && b >= 0 && a < static_cast<double>(bodies) && b < static_cast<double>(bodies) && a != b))
                ev::throwRangeError("Solid.addJoints: a and b are two bodies of the solid");
        }
        int32_t first = -1;
        for (std::size_t i = 0; i < n; i++, q += 9) {
            bro::dynamics::SolidJointDesc d;
            d.a = static_cast<std::uint32_t>(p[i * stride] + base);
            d.b = static_cast<std::uint32_t>(p[i * stride + 1] + base);
            std::copy(q, q + 3, d.at);
            d.compression = q[3];
            d.tension = q[4];
            d.shear = q[5];
            d.torque = q[6];
            d.give = q[7];
            d.bend = q[8];
            const auto id = static_cast<int32_t>(s.addJoint(d));
            if (first < 0) first = id;
        }
        return first < 0 ? static_cast<int32_t>(s.jointCount()) : first;
    }

    void step(double dt) { get("step").step(static_cast<float>(dt)); }

    // poses(out?, first = 0, count = all from first)
    ev::Value poses(std::optional<ev::Value> out, std::optional<ev::Value> firstV, std::optional<ev::Value> countV) {
        Solid& s = get("poses");
        const std::size_t bodies = s.bodyCount();
        const double f = firstV && ev::isNumber(*firstV) ? ev::toDouble(*firstV) : 0;
        if (!(f >= 0 && f <= static_cast<double>(bodies))) ev::throwRangeError("Solid.poses: first is a body of the solid");
        const auto first = static_cast<std::size_t>(f);
        const double c = countV && ev::isNumber(*countV) ? ev::toDouble(*countV) : static_cast<double>(bodies - first);
        const auto count = static_cast<std::size_t>(std::clamp(c, 0.0, static_cast<double>(bodies - first)));
        const std::size_t n = count * 7;
        if (out && ev::isTypedArray(*out)) {
            const auto info = ev::typedArrayInfo(*out);
            if (!info.data || info.elementKind != ev::elements::Float32 || info.elementCount < n)
                ev::throwTypeError("Solid.poses: the Float32Array must hold 7 floats a body");
            s.poses(reinterpret_cast<float*>(info.data), static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(count));
            return *out;
        }
        std::vector<float> v(n);
        s.poses(v.data(), static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(count));
        return makeF32Array(v);
    }

    ev::Value awakeBodies() {
        const auto& a = get("awakeBodies").awakeBodies();
        return makeI32Array(std::vector<int32_t>(a.begin(), a.end()));
    }

    // addGround({ origin: [x0, z0], dim: [nx, nz], cell, heights })
    void addGround(ev::Value o) {
        Solid& s = get("addGround");
        if (!ev::isObject(o)) ev::throwTypeError("Solid.addGround takes an object");
        bro::dynamics::SolidGroundDesc d;
        const ev::Value origin = ev::getProperty(o, "origin"), dim = ev::getProperty(o, "dim"), h = ev::getProperty(o, "heights");
        if (!ev::isObject(origin) || !ev::isObject(dim)) ev::throwTypeError("Solid.addGround: origin [x0, z0] and dim [nx, nz]");
        d.x0 = static_cast<float>(num(origin, "0", 0));
        d.z0 = static_cast<float>(num(origin, "1", 0));
        d.nx = static_cast<int>(num(dim, "0", 0));
        d.nz = static_cast<int>(num(dim, "1", 0));
        d.cell = static_cast<float>(num(o, "cell", 1));
        if (d.nx < 2 || d.nz < 2 || !(d.cell > 0)) ev::throwRangeError("Solid.addGround: dim of 2 or more each way, and a cell over 0");
        if (!ev::isTypedArray(h)) ev::throwTypeError("Solid.addGround: heights is a Float32Array");
        const auto info = ev::typedArrayInfo(h);
        if (!info.data || info.elementKind != ev::elements::Float32 ||
            info.elementCount < static_cast<std::size_t>(d.nx) * static_cast<std::size_t>(d.nz))
            ev::throwTypeError("Solid.addGround: heights is a Float32Array of nx * nz");
        finite("addGround", {d.x0, d.z0, d.cell});
        d.heights = reinterpret_cast<const float*>(info.data);
        s.addGround(d);
    }

    // [height, nx, ny, nz]
    ev::Value groundAt(double x, double z) {
        std::vector<float> v(4);
        v[0] = get("groundAt").groundAt(static_cast<float>(x), static_cast<float>(z), v.data() + 1);
        return makeF32Array(v);
    }

    ev::Value pose(int32_t body) {
        std::vector<float> v(7, 0.0f);
        v[6] = 1;
        get("pose").pose(static_cast<std::uint32_t>(body), v.data(), v.data() + 3);
        return makeF32Array(v);
    }

    ev::Value velocity(int32_t body) {
        std::vector<float> v(6, 0.0f);
        get("velocity").velocity(static_cast<std::uint32_t>(body), v.data(), v.data() + 3);
        return makeF32Array(v);
    }

    void setVelocity(int32_t body, ev::Value lin, std::optional<ev::Value> ang) {
        float v[3] = {0, 0, 0}, w[3] = {0, 0, 0};
        readVec3(lin, v);
        if (ang) readVec3(*ang, w);
        finite("setVelocity", {v[0], v[1], v[2], w[0], w[1], w[2]});
        get("setVelocity").setVelocity(static_cast<std::uint32_t>(body), v, w);
    }

    bool awake(int32_t body) { return get("awake").awake(static_cast<std::uint32_t>(body)); }
    void wake(int32_t body) { get("wake").wake(static_cast<std::uint32_t>(body)); }

    ev::Value joint(int32_t j) {
        const auto s = get("joint").joint(static_cast<std::uint32_t>(j));
        ev::ObjectBuilder o;
        o.set("broken", s.broken);
        o.set("slip", static_cast<double>(s.slip));
        o.set("turn", static_cast<double>(s.turn));
        o.set("force", static_cast<double>(s.force));
        o.set("moment", static_cast<double>(s.moment));
        return o.build();
    }

    ev::Value broken() {
        const auto& b = get("broken").broken();
        return makeI32Array(std::vector<int32_t>(b.begin(), b.end()));
    }

    ev::Value countsGet() {
        const auto c = get("counts").counts();
        ev::ObjectBuilder o;
        o.set("bodies", static_cast<double>(c.bodies));
        o.set("awake", static_cast<double>(c.awake));
        o.set("joints", static_cast<double>(c.joints));
        o.set("broken", static_cast<double>(c.broken));
        o.set("contacts", static_cast<double>(c.contacts));
        o.set("islands", static_cast<double>(c.islands));
        o.set("largest", static_cast<double>(c.largest));
        o.set("workers", static_cast<double>(c.workers));
        o.set("stepMs", c.stepMs);
        o.set("collideMs", c.collideMs);
        o.set("islandsMs", c.islandsMs);
        o.set("solveMs", c.solveMs);
        o.set("afterMs", c.afterMs);
        return o.build();
    }
};

namespace {

std::unique_ptr<HostSolid> createSolidFn(std::optional<ev::Value> options) {
    return std::make_unique<HostSolid>(options);
}

}  // namespace

bro::dynamics::Solid* solidOfValue(ev::Value v) noexcept {
    auto* hs = static_cast<HostSolid*>(g_dynamicsSolidClass.unwrap(v));
    return hs ? hs->solid.get() : nullptr;
}

void installSolidClass(ev::Value dynamics) {
    ev::Persistent dyn(dynamics);
    using S = HostSolid;
    ev::Value ctor = ev::bindClass<S>(false)
        .ctor<std::optional<ev::Value>>()
        .method<&S::destroy>("destroy")
        .prop<&S::groundGet>("ground")
        .method<&S::addBox>("addBox")
        .method<&S::addJoint>("addJoint")
        .method<&S::addBoxes>("addBoxes")
        .method<&S::addJoints>("addJoints")
        .method<&S::step>("step")
        .method<&S::poses>("poses")
        .method<&S::awakeBodies>("awakeBodies")
        .method<&S::addGround>("addGround")
        .method<&S::groundAt>("groundAt")
        .method<&S::pose>("pose")
        .method<&S::velocity>("velocity")
        .method<&S::setVelocity>("setVelocity")
        .method<&S::awake>("awake")
        .method<&S::wake>("wake")
        .method<&S::joint>("joint")
        .method<&S::broken>("broken")
        .prop<&S::countsGet>("counts")
        .install()
        .constructor();
    ev::setProperty(dyn.get(), "Solid", ctor);
    ev::bindNamespace(dyn.get(), "bro.dynamics").fn<&createSolidFn>("createSolid");
}

}  // namespace bro::bronze_host::dynamics_detail
