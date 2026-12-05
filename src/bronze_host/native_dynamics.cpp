// `bro.dynamics` (docs/dynamics-api.js): worlds of dynamics::World (src/dynamics/world.h).
// A world belongs to the thread that made it: the table is per thread, and a
// Worker's worlds are its own.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/native_dynamics_internal.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host {

namespace {

using bro::dynamics::World;

// A trivially-destructible thread_local pointer (never a thread_local
// vector/unique_ptr): destroying a World that owns Box3D scheduler threads
// joins those threads, which deadlocks on Windows if run inside dynamic TLS
// teardown under DllMain(DLL_THREAD_DETACH) while holding the OS loader lock.
static thread_local std::vector<std::unique_ptr<World>>* t_worlds = nullptr;

std::vector<std::unique_ptr<World>>& worlds() {
    if (!t_worlds) t_worlds = new std::vector<std::unique_ptr<World>>();
    return *t_worlds;
}

double readNumProp(ev::Value obj, const char* key, double fallback) {
    ev::Value v = ev::getProperty(obj, key);
    return ev::isUndefined(v) ? fallback : ev::toDouble(v);
}

int32_t readIntProp(ev::Value obj, const char* key, int32_t fallback) {
    ev::Value v = ev::getProperty(obj, key);
    return ev::isUndefined(v) ? fallback : static_cast<int32_t>(ev::toDouble(v));
}

int32_t made(const char* what, std::uint32_t raw) {
    const int32_t id = dynamics_detail::namedId(raw);
    if (id < 0) ev::throwRangeError(std::string("bro.dynamics: ") + what + ": the shape came to nothing");
    return id;
}

bro::dynamics::BodyDesc parseBodyDesc(const char* what, ev::Value obj, const float size[3],
                                      float sizeOut[3]) {
    if (ev::isNull(obj) || !ev::isObject(obj)) {
        ev::throwTypeError(std::string("bro.dynamics: ") + what + " takes an object");
    }
    ev::Persistent op(obj);

    bro::dynamics::BodyDesc d;
    d.pose.p[0] = 0.0f; d.pose.p[1] = 0.0f; d.pose.p[2] = 0.0f;
    dynamics_detail::readVec3(ev::getProperty(op.get(), "position"), d.pose.p);
    dynamics_detail::readQuat(ev::getProperty(op.get(), "rotation"), d.pose.q);
    d.velocity[0] = 0.0f; d.velocity[1] = 0.0f; d.velocity[2] = 0.0f;
    dynamics_detail::readVec3(ev::getProperty(op.get(), "velocity"), d.velocity);
    d.angular[0] = 0.0f; d.angular[1] = 0.0f; d.angular[2] = 0.0f;
    dynamics_detail::readVec3(ev::getProperty(op.get(), "angular"), d.angular);

    d.mass = static_cast<float>(readNumProp(op.get(), "mass", 1.0));
    d.friction = static_cast<float>(readNumProp(op.get(), "friction", 0.6));
    d.restitution = static_cast<float>(readNumProp(op.get(), "restitution", 0.0));
    d.linearDamping = static_cast<float>(readNumProp(op.get(), "linearDamping", 0.0));
    d.angularDamping = static_cast<float>(readNumProp(op.get(), "angularDamping", 0.0));
    d.gravityScale = static_cast<float>(readNumProp(op.get(), "gravityScale", 1.0));

    sizeOut[0] = size[0]; sizeOut[1] = size[1]; sizeOut[2] = size[2];

    const float check[22] = {
        d.pose.p[0], d.pose.p[1], d.pose.p[2],
        d.pose.q[0], d.pose.q[1], d.pose.q[2], d.pose.q[3],
        sizeOut[0], sizeOut[1], sizeOut[2],
        d.mass, d.friction, d.restitution,
        d.velocity[0], d.velocity[1], d.velocity[2],
        d.angular[0], d.angular[1], d.angular[2],
        d.linearDamping, d.angularDamping, d.gravityScale
    };
    for (float v : check) {
        if (!std::isfinite(v)) {
            ev::throwTypeError(std::string("bro.dynamics: ") + what + ": every number must be finite");
        }
    }
    if (d.mass < 0.0f) {
        ev::throwRangeError(std::string("bro.dynamics: ") + what + ": mass must be 0 (fixed) or more");
    }
    const int32_t flags = dynamics_detail::parseFlags(op.get());
    d.kinematic = (flags & 1) != 0;
    d.bullet = (flags & 2) != 0;
    d.planar = (flags & 4) != 0;
    d.layers = dynamics_detail::parseLayers(op.get());
    d.mask = dynamics_detail::parseMask(op.get());
    return d;
}

}  // namespace

namespace dynamics_detail {

bro::dynamics::World* worldInFlightOf(int32_t id) {
    if (!t_worlds) return nullptr;
    auto& t = *t_worlds;
    if (id < 0 || static_cast<std::size_t>(id) >= t.size()) return nullptr;
    return t[static_cast<std::size_t>(id)].get();
}

bro::dynamics::World* worldOf(int32_t id) {
    World* w = worldInFlightOf(id);
    if (w) w->join();
    return w;
}

bro::dynamics::Structure* structureOf(int32_t worldId, int32_t structureId) {
    World* w = worldOf(worldId);
    return w ? w->structure(rawId(structureId)) : nullptr;
}

ev::Value makeF32Array(const std::vector<float>& v) {
    ev::Value arr = ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(v.size()));
    if (!v.empty()) {
        ev::fillTypedArray(arr, {reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof(float)});
    }
    return arr;
}

ev::Value makeI32Array(const std::vector<int32_t>& v) {
    ev::Value arr = ev::createTypedArray(ev::elements::Int32, static_cast<uint32_t>(v.size()));
    if (!v.empty()) {
        ev::fillTypedArray(arr, {reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof(int32_t)});
    }
    return arr;
}

std::vector<float> readF32List(ev::Value v, const char* /*what*/) {
    std::vector<float> out;
    if (ev::isNull(v) || ev::isUndefined(v)) return out;
    if (ev::isTypedArray(v)) {
        auto info = ev::typedArrayInfo(v);
        if (info.data && info.elementKind == ev::elements::Float32) {
            const float* f = reinterpret_cast<const float*>(info.data);
            out.assign(f, f + info.elementCount);
            return out;
        }
        if (info.data && info.elementKind == ev::elements::Float64) {
            const double* d = reinterpret_cast<const double*>(info.data);
            out.resize(info.elementCount);
            for (uint32_t i = 0; i < info.elementCount; ++i) out[i] = static_cast<float>(d[i]);
            return out;
        }
        if (info.data && info.elementKind == ev::elements::Int32) {
            const int32_t* p = reinterpret_cast<const int32_t*>(info.data);
            out.resize(info.elementCount);
            for (uint32_t i = 0; i < info.elementCount; ++i) out[i] = static_cast<float>(p[i]);
            return out;
        }
    }
    if (!ev::isObject(v)) return out;
    ev::Persistent vp(v);
    ev::Value lenV = ev::getProperty(vp.get(), "length");
    if (!ev::isNumber(lenV)) return out;
    const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.resize(len);
    for (uint32_t i = 0; i < len; ++i) out[i] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), i)));
    return out;
}

std::vector<int32_t> readI32List(ev::Value v, const char* /*what*/) {
    std::vector<int32_t> out;
    if (ev::isNull(v) || ev::isUndefined(v)) return out;
    if (ev::isTypedArray(v)) {
        auto info = ev::typedArrayInfo(v);
        if (info.data && info.elementKind == ev::elements::Int32) {
            const int32_t* p = reinterpret_cast<const int32_t*>(info.data);
            out.assign(p, p + info.elementCount);
            return out;
        }
    }
    if (!ev::isObject(v)) return out;
    ev::Persistent vp(v);
    ev::Value lenV = ev::getProperty(vp.get(), "length");
    if (!ev::isNumber(lenV)) return out;
    const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.resize(len);
    for (uint32_t i = 0; i < len; ++i) out[i] = static_cast<int32_t>(ev::toDouble(ev::getElement(vp.get(), i)));
    return out;
}

bool readVec3(ev::Value v, float out[3]) {
    if (!ev::toBool(v) || !ev::isObject(v)) return false;
    ev::Persistent vp(v);
    out[0] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 0)));
    out[1] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 1)));
    out[2] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 2)));
    return true;
}

bool readQuat(ev::Value v, float out[4]) {
    if (!ev::toBool(v) || !ev::isObject(v)) {
        out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
        return false;
    }
    ev::Persistent vp(v);
    out[0] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 0)));
    out[1] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 1)));
    out[2] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 2)));
    out[3] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 3)));
    return true;
}

uint32_t parseLayers(ev::Value obj) { return static_cast<uint32_t>(readIntProp(obj, "layers", 1)); }
uint32_t parseMask(ev::Value obj) { return static_cast<uint32_t>(readIntProp(obj, "mask", -1)); }

int32_t parseFlags(ev::Value obj) {
    ev::Persistent op(obj);
    int32_t f = 0;
    if (ev::toBool(ev::getProperty(op.get(), "kinematic"))) f |= 1;
    if (ev::toBool(ev::getProperty(op.get(), "bullet"))) f |= 2;
    if (ev::toBool(ev::getProperty(op.get(), "planar"))) f |= 4;
    return f;
}

HostDynamicsWorld::HostDynamicsWorld(std::optional<ev::Value> options) {
    auto& t = worlds();
    for (std::size_t i = 0; i < t.size(); i++) {
        if (!t[i]) {
            t[i] = std::make_unique<World>();
            worldId = static_cast<int32_t>(i);
            break;
        }
    }
    if (worldId < 0) {
        t.push_back(std::make_unique<World>());
        worldId = static_cast<int32_t>(t.size() - 1);
    }
    if (options && !ev::isNull(*options) && ev::isObject(*options)) {
        ev::Persistent op(*options);
        ev::Value g = ev::getProperty(op.get(), "gravity");
        if (ev::toBool(g)) setGravity(g);
        ev::Value w = ev::getProperty(op.get(), "workers");
        if (!ev::isUndefined(w)) setWorkers(static_cast<int32_t>(ev::toDouble(w)));
    }
}

void HostDynamicsWorld::destroy() {
    if (worldId < 0 || !t_worlds) return;
    auto& t = *t_worlds;
    if (static_cast<std::size_t>(worldId) < t.size()) t[static_cast<std::size_t>(worldId)].reset();
    worldId = -1;
}

void HostDynamicsWorld::setGravity(ev::Value g) {
    float v[3] = {0.0f, 0.0f, 0.0f};
    readVec3(g, v);
    if (World* w = worldOf(worldId)) w->setGravity(v[0], v[1], v[2]);
}

int32_t HostDynamicsWorld::addBox(ev::Value o) {
    ev::Persistent op(o);
    float h[3] = {0.0f, 0.0f, 0.0f};
    if (ev::isNull(op.get()) || !ev::isObject(op.get()) ||
        !readVec3(ev::getProperty(op.get(), "half"), h) ||
        !(h[0] > 0.0f && h[1] > 0.0f && h[2] > 0.0f)) {
        ev::throwRangeError("bro.dynamics: addBox: half must be three lengths over 0");
    }
    float sizeOut[3];
    const auto d = parseBodyDesc("addBox", op.get(), h, sizeOut);
    World* w = worldOf(worldId);
    return w ? namedId(w->addBox(d, sizeOut)) : -1;
}

int32_t HostDynamicsWorld::addSphere(ev::Value o) {
    ev::Persistent op(o);
    const float r = (!ev::isNull(op.get()) && ev::isObject(op.get()))
        ? static_cast<float>(ev::toDouble(ev::getProperty(op.get(), "radius"))) : 0.0f;
    if (!(r > 0.0f)) ev::throwRangeError("bro.dynamics: addSphere: radius must be over 0");
    const float sz[3] = {r, 0.0f, 0.0f};
    float sizeOut[3];
    const auto d = parseBodyDesc("addSphere", op.get(), sz, sizeOut);
    World* w = worldOf(worldId);
    return w ? namedId(w->addSphere(d, sizeOut[0])) : -1;
}

int32_t HostDynamicsWorld::addCapsule(ev::Value o) {
    ev::Persistent op(o);
    float r = 0.0f, h = 0.0f;
    if (!ev::isNull(op.get()) && ev::isObject(op.get())) {
        r = static_cast<float>(ev::toDouble(ev::getProperty(op.get(), "radius")));
        h = static_cast<float>(ev::toDouble(ev::getProperty(op.get(), "halfHeight")));
    }
    if (!(r > 0.0f && h > 0.0f)) {
        ev::throwRangeError("bro.dynamics: addCapsule: radius and halfHeight must be over 0");
    }
    const float sz[3] = {r, h, 0.0f};
    float sizeOut[3];
    const auto d = parseBodyDesc("addCapsule", op.get(), sz, sizeOut);
    World* w = worldOf(worldId);
    return w ? namedId(w->addCapsule(d, sizeOut[0], sizeOut[1])) : -1;
}

int32_t HostDynamicsWorld::addHull(ev::Value o) {
    ev::Persistent op(o);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    float sizeOut[3];
    const auto d = parseBodyDesc("addHull", op.get(), zero, sizeOut);
    std::vector<float> pts = readF32List(ev::getProperty(op.get(), "points"), "addHull");
    if (pts.size() < 12 || (pts.size() % 3) != 0) {
        ev::throwRangeError("bro.dynamics: addHull: points is x y z of four points or more");
    }
    World* w = worldOf(worldId);
    return made("addHull", w ? w->addHull(d, pts.data(), static_cast<int>(pts.size() / 3)) : bro::dynamics::kWorld);
}

int32_t HostDynamicsWorld::addCylinder(ev::Value o) {
    ev::Persistent op(o);
    float r = 0.0f, h = 0.0f;
    if (!ev::isNull(op.get()) && ev::isObject(op.get())) {
        r = static_cast<float>(ev::toDouble(ev::getProperty(op.get(), "radius")));
        h = static_cast<float>(ev::toDouble(ev::getProperty(op.get(), "halfHeight")));
    }
    if (!(r > 0.0f && h > 0.0f)) {
        ev::throwRangeError("bro.dynamics: addCylinder: radius and halfHeight must be over 0");
    }
    const int segRaw = readIntProp(op.get(), "segments", 16);
    const int n = std::max(6, std::min(32, segRaw));
    std::vector<float> pts(static_cast<size_t>(n) * 6);
    for (int i = 0; i < n; ++i) {
        const double a = static_cast<double>(i) / n * 2.0 * std::numbers::pi;
        const float x = static_cast<float>(std::cos(a) * r);
        const float z = static_cast<float>(std::sin(a) * r);
        pts[i * 6 + 0] = x; pts[i * 6 + 1] = -h; pts[i * 6 + 2] = z;
        pts[i * 6 + 3] = x; pts[i * 6 + 4] = h;  pts[i * 6 + 5] = z;
    }
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    float sizeOut[3];
    const auto d = parseBodyDesc("addCylinder", op.get(), zero, sizeOut);
    World* w = worldOf(worldId);
    return made("addCylinder", w ? w->addHull(d, pts.data(), n * 2) : bro::dynamics::kWorld);
}

int32_t HostDynamicsWorld::addMesh(ev::Value o) {
    ev::Persistent op(o);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    float sizeOut[3];
    auto d = parseBodyDesc("addMesh", op.get(), zero, sizeOut);
    d.kinematic = false; d.bullet = false; d.planar = false;
    std::vector<float> xyz = readF32List(ev::getProperty(op.get(), "positions"), "addMesh");
    std::vector<int32_t> idx = readI32List(ev::getProperty(op.get(), "indices"), "addMesh");
    if (xyz.size() < 9 || (xyz.size() % 3) != 0 || idx.size() < 3 || (idx.size() % 3) != 0) {
        ev::throwRangeError("bro.dynamics: addMesh: positions is x y z per vertex, indices three per triangle");
    }
    World* w = worldOf(worldId);
    return made("addMesh", w ? w->addMesh(d, xyz.data(), static_cast<int>(xyz.size() / 3),
                                          idx.data(), static_cast<int>(idx.size() / 3))
                             : bro::dynamics::kWorld);
}

int32_t HostDynamicsWorld::addCompound(ev::Value o) {
    ev::Persistent op(o);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    float sizeOut[3];
    const auto d = parseBodyDesc("addCompound", op.get(), zero, sizeOut);
    ev::Value plistV = ev::getProperty(op.get(), "parts");
    if (ev::isNull(plistV) || !ev::isObject(plistV)) {
        ev::throwRangeError("bro.dynamics: addCompound: parts must be a non-empty array");
    }
    ev::Persistent plist(plistV);
    ev::Value lenV = ev::getProperty(plist.get(), "length");
    const uint32_t n = ev::isNumber(lenV) ? static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV))) : 0;
    if (n == 0) ev::throwRangeError("bro.dynamics: addCompound: parts must be a non-empty array");

    std::vector<bro::dynamics::Part> pv(n);
    for (uint32_t i = 0; i < n; ++i) {
        ev::Value partV = ev::getElement(plist.get(), i);
        if (ev::isNull(partV) || !ev::isObject(partV)) {
            ev::throwRangeError("bro.dynamics: addCompound: part " + std::to_string(i) + ": half must be > 0");
        }
        ev::Persistent p(partV);
        float h[3] = {0.0f, 0.0f, 0.0f};
        if (!readVec3(ev::getProperty(p.get(), "half"), h) ||
            !(h[0] > 0.0f && h[1] > 0.0f && h[2] > 0.0f)) {
            ev::throwRangeError("bro.dynamics: addCompound: part " + std::to_string(i) + ": half must be > 0");
        }
        ev::Value posV = ev::getProperty(p.get(), "center");
        if (!ev::toBool(posV)) posV = ev::getProperty(p.get(), "position");
        pv[i].c[0] = 0.0f; pv[i].c[1] = 0.0f; pv[i].c[2] = 0.0f;
        readVec3(posV, pv[i].c);
        readQuat(ev::getProperty(p.get(), "rotation"), pv[i].q);
        pv[i].h[0] = h[0]; pv[i].h[1] = h[1]; pv[i].h[2] = h[2];
        pv[i].mass = static_cast<float>(readNumProp(p.get(), "mass", 1.0));
    }
    World* w = worldOf(worldId);
    return made("addCompound", w ? w->addBoxes(d, pv.data(), static_cast<int>(n)) : bro::dynamics::kWorld);
}

int32_t HostDynamicsWorld::addHeightField(ev::Value o) {
    ev::Persistent op(o);
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    float sizeOut[3];
    auto d = parseBodyDesc("addHeightField", op.get(), zero, sizeOut);
    d.kinematic = false; d.bullet = false; d.planar = false;
    const int32_t cx = readIntProp(op.get(), "countX", 0);
    const int32_t cz = readIntProp(op.get(), "countZ", 0);
    std::vector<float> heights = readF32List(ev::getProperty(op.get(), "heights"), "addHeightField");
    if (cx < 2 || cz < 2 || heights.size() < static_cast<size_t>(cx) * static_cast<size_t>(cz)) {
        ev::throwRangeError("bro.dynamics: addHeightField: countX and countZ >= 2 with heights[countX * countZ]");
    }
    float sc[3] = {1.0f, 1.0f, 1.0f};
    readVec3(ev::getProperty(op.get(), "scale"), sc);
    const float minH = static_cast<float>(readNumProp(op.get(), "minHeight", -100.0));
    const float maxH = static_cast<float>(readNumProp(op.get(), "maxHeight", 500.0));
    World* w = worldOf(worldId);
    return made("addHeightField",
                w ? w->addHeightField(d, heights.data(), cx, cz, sc, minH, maxH) : bro::dynamics::kWorld);
}

void HostDynamicsWorld::removeBody(int32_t body) {
    if (World* w = worldOf(worldId)) w->removeBody(rawId(body));
}

bool HostDynamicsWorld::hasBody(int32_t body) {
    World* w = worldOf(worldId);
    return w && w->hasBody(rawId(body));
}

void HostDynamicsWorld::maxSpeedSet(double speed) {
    if (World* w = worldOf(worldId)) w->setMaxSpeed(static_cast<float>(speed));
}

void HostDynamicsWorld::hitSpeedSet(double speed) {
    if (World* w = worldOf(worldId)) w->setHitSpeed(static_cast<float>(speed));
}

void HostDynamicsWorld::setWorkers(int32_t n) {
    if (World* w = worldOf(worldId)) w->setWorkers(n);
}

int32_t HostDynamicsWorld::addJoint(ev::Value o) {
    if (ev::isNull(o) || !ev::isObject(o)) {
        ev::throwTypeError("bro.dynamics: addJoint takes an object");
    }
    ev::Persistent op(o);
    ev::Value kindV = ev::getProperty(op.get(), "kind");
    const std::string kindStr = ev::isUndefined(kindV) ? "weld" : ev::toUtf8(kindV);
    int kind = -1;
    if (kindStr == "weld") kind = 0;
    else if (kindStr == "hinge") kind = 1;
    else if (kindStr == "ball") kind = 2;
    else if (kindStr == "slider") kind = 3;
    else if (kindStr == "wheel") kind = 4;
    else if (kindStr == "distance") kind = 5;
    else if (kindStr == "filter") kind = 6;
    if (kind < 0 || !ev::isString(kindV) && !ev::isUndefined(kindV)) {
        ev::throwTypeError("bro.dynamics: addJoint: kind is 'weld', 'hinge', 'ball', 'slider', 'wheel', 'distance' or 'filter'");
    }

    bro::dynamics::JointDesc d;
    d.kind = static_cast<bro::dynamics::JointKind>(kind);
    d.anchor[0] = 0.0f; d.anchor[1] = 0.0f; d.anchor[2] = 0.0f;
    readVec3(ev::getProperty(op.get(), "anchor"), d.anchor);
    d.axis[0] = 0.0f; d.axis[1] = 1.0f; d.axis[2] = 0.0f;
    readVec3(ev::getProperty(op.get(), "axis"), d.axis);
    d.breakForce = static_cast<float>(readNumProp(op.get(), "breakForce", 0.0));
    d.breakTorque = static_cast<float>(readNumProp(op.get(), "breakTorque", 0.0));

    if (readVec3(ev::getProperty(op.get(), "anchorB"), d.anchorB)) d.hasAnchorB = true;
    d.axisB[0] = 0.0f; d.axisB[1] = 0.0f; d.axisB[2] = 1.0f;
    if (readVec3(ev::getProperty(op.get(), "axisB"), d.axisB)) d.hasAxisB = true;

    ev::Value lowV = ev::getProperty(op.get(), "lower");
    ev::Value upV = ev::getProperty(op.get(), "upper");
    ev::Value enLimV = ev::getProperty(op.get(), "enableLimit");
    if (!ev::isUndefined(lowV) || !ev::isUndefined(upV) || ev::toBool(enLimV)) {
        d.lower = ev::isUndefined(lowV) ? 0.0f : static_cast<float>(ev::toDouble(lowV));
        d.upper = ev::isUndefined(upV) ? 0.0f : static_cast<float>(ev::toDouble(upV));
        d.enableLimit = ev::isUndefined(enLimV) || ev::toBool(enLimV) || !ev::isBool(enLimV);
        if (ev::isBool(enLimV) && !ev::toBool(enLimV)) d.enableLimit = false;
        else d.enableLimit = true;
    }

    ev::Value msV = ev::getProperty(op.get(), "motorSpeed");
    ev::Value mmV = ev::getProperty(op.get(), "maxMotor");
    ev::Value enMotV = ev::getProperty(op.get(), "enableMotor");
    if (!ev::isUndefined(msV) || !ev::isUndefined(mmV) || ev::toBool(enMotV)) {
        d.motorSpeed = ev::isUndefined(msV) ? 0.0f : static_cast<float>(ev::toDouble(msV));
        d.maxMotorEffort = ev::isUndefined(mmV) ? 0.0f : static_cast<float>(ev::toDouble(mmV));
        d.enableMotor = !(ev::isBool(enMotV) && !ev::toBool(enMotV));
    }

    ev::Value tgtV = ev::getProperty(op.get(), "target");
    ev::Value hzV = ev::getProperty(op.get(), "hertz");
    ev::Value enSprV = ev::getProperty(op.get(), "enableSpring");
    if (!ev::isUndefined(tgtV) || !ev::isUndefined(hzV) || ev::toBool(enSprV)) {
        d.target = ev::isUndefined(tgtV) ? 0.0f : static_cast<float>(ev::toDouble(tgtV));
        d.hertz = ev::isUndefined(hzV) ? 0.0f : static_cast<float>(ev::toDouble(hzV));
        d.damping = static_cast<float>(readNumProp(op.get(), "damping", 1.0));
        d.maxSpringEffort = static_cast<float>(readNumProp(op.get(), "maxSpring", 0.0));
        d.enableSpring = !(ev::isBool(enSprV) && !ev::toBool(enSprV));
    }

    d.maxSpringPush = static_cast<float>(readNumProp(op.get(), "maxPush", -1.0));
    d.collide = ev::toBool(ev::getProperty(op.get(), "collide"));

    ev::Value aV = ev::getProperty(op.get(), "a");
    ev::Value bV = ev::getProperty(op.get(), "b");
    const int32_t a = (ev::isUndefined(aV) || ev::isNull(aV)) ? -1 : static_cast<int32_t>(ev::toDouble(aV));
    const int32_t b = (ev::isUndefined(bV) || ev::isNull(bV)) ? -1 : static_cast<int32_t>(ev::toDouble(bV));
    d.a = rawId(a);
    d.b = rawId(b);

    World* w = worldOf(worldId);
    const std::uint32_t id = w ? w->addJoint(d) : bro::dynamics::kWorld;
    if (id == bro::dynamics::kWorld) {
        ev::throwRangeError("bro.dynamics: addJoint: a and b must name bodies of this world, one of them at least");
    }
    return static_cast<int32_t>(id);
}

void HostDynamicsWorld::removeJoint(int32_t joint) {
    if (World* w = worldOf(worldId)) w->removeJoint(rawId(joint));
}

bool HostDynamicsWorld::hasJoint(int32_t joint) {
    World* w = worldOf(worldId);
    return w && w->hasJoint(rawId(joint));
}

ev::Value HostDynamicsWorld::jointLoad(int32_t joint) {
    float f[3] = {0.0f, 0.0f, 0.0f}, t[3] = {0.0f, 0.0f, 0.0f};
    if (World* w = worldOf(worldId)) w->jointLoad(rawId(joint), f, t);
    ev::ArrayBuilder fa, ta;
    for (int i = 0; i < 3; ++i) { fa.push(static_cast<double>(f[i])); ta.push(static_cast<double>(t[i])); }
    ev::ObjectBuilder o;
    o.set("force", fa.build());
    o.set("torque", ta.build());
    return o.build();
}

void HostDynamicsWorld::setJointMotor(int32_t joint, double speed, std::optional<double> maxEffort,
                                      std::optional<bool> enabled) {
    if (World* w = worldOf(worldId)) {
        w->setJointMotor(rawId(joint), static_cast<float>(speed),
                         static_cast<float>(maxEffort.value_or(1e6)), enabled.value_or(true));
    }
}

void HostDynamicsWorld::setJointTarget(int32_t joint, double target, std::optional<double> hertz,
                                       std::optional<double> damping, std::optional<double> maxEffort,
                                       std::optional<bool> enabled) {
    if (World* w = worldOf(worldId)) {
        w->setJointTarget(rawId(joint), static_cast<float>(target),
                          static_cast<float>(hertz.value_or(8.0)),
                          static_cast<float>(damping.value_or(1.0)),
                          static_cast<float>(maxEffort.value_or(0.0)), enabled.value_or(true));
    }
}

void HostDynamicsWorld::setJointRotation(int32_t joint, ev::Value rotation, std::optional<double> hertz,
                                         std::optional<double> damping, std::optional<double> maxTorque,
                                         std::optional<bool> enabled) {
    float q[4];
    if (!readQuat(rotation, q)) return;
    if (World* w = worldOf(worldId)) {
        w->setJointRotation(rawId(joint), q, static_cast<float>(hertz.value_or(8.0)),
                            static_cast<float>(damping.value_or(1.0)),
                            static_cast<float>(maxTorque.value_or(0.0)), enabled.value_or(true));
    }
}

void HostDynamicsWorld::setJointLimits(int32_t joint, double lower, double upper,
                                       std::optional<bool> enabled) {
    if (World* w = worldOf(worldId)) {
        w->setJointLimits(rawId(joint), static_cast<float>(lower), static_cast<float>(upper),
                          enabled.value_or(true));
    }
}

ev::Value HostDynamicsWorld::jointState(int32_t joint) {
    float v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (World* w = worldOf(worldId)) w->jointState(rawId(joint), v);
    ev::ObjectBuilder o;
    o.set("position", static_cast<double>(v[0]));
    o.set("speed", static_cast<double>(v[1]));
    o.set("motorEffort", static_cast<double>(v[2]));
    o.set("extra", static_cast<double>(v[3]));
    return o.build();
}

void HostDynamicsWorld::step(std::optional<double> dt, std::optional<int32_t> substeps) {
    if (World* w = worldOf(worldId)) {
        w->step(static_cast<float>(dt.value_or(1.0 / 60.0)), substeps.value_or(4));
    }
}

void HostDynamicsWorld::stepAsync(std::optional<double> dt, std::optional<int32_t> substeps) {
    if (World* w = worldOf(worldId)) {
        w->stepAsync(static_cast<float>(dt.value_or(1.0 / 60.0)), substeps.value_or(4));
    }
}

void HostDynamicsWorld::join() { (void)worldOf(worldId); }

bool HostDynamicsWorld::steppingGet() {
    World* w = worldInFlightOf(worldId);
    return w && w->stepping();
}

ev::Value HostDynamicsWorld::pose(int32_t body) {
    std::vector<float> v = {0, 0, 0, 0, 0, 0, 1};
    if (World* w = worldOf(worldId)) {
        const bro::dynamics::Pose p = w->pose(rawId(body));
        for (int i = 0; i < 3; ++i) v[i] = p.p[i];
        for (int i = 0; i < 4; ++i) v[3 + i] = p.q[i];
    }
    return makeF32Array(v);
}

void HostDynamicsWorld::setPose(int32_t body, ev::Value poseVal) {
    World* w = worldOf(worldId);
    const std::vector<float> pv = readF32List(poseVal, "setPose");
    if (!w || pv.size() < 7) return;
    bro::dynamics::Pose p;
    for (int i = 0; i < 3; ++i) p.p[i] = pv[i];
    for (int i = 0; i < 4; ++i) p.q[i] = pv[3 + i];
    w->setPose(rawId(body), p);
}

ev::Value HostDynamicsWorld::velocity(int32_t body) {
    std::vector<float> v(6, 0.0f);
    if (World* w = worldOf(worldId)) w->velocity(rawId(body), v.data(), v.data() + 3);
    return makeF32Array(v);
}

void HostDynamicsWorld::setVelocity(int32_t body, ev::Value linear, std::optional<ev::Value> angular) {
    ev::Persistent linP(linear), angP(angular.value_or(ev::undefined()));
    float v[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    readVec3(linP.get(), v);
    if (angular) readVec3(angP.get(), v + 3);
    if (World* w = worldOf(worldId)) w->setVelocity(rawId(body), v, v + 3);
}

void HostDynamicsWorld::applyImpulse(int32_t body, ev::Value impulse, ev::Value at) {
    ev::Persistent impP(impulse), atP(at);
    float imp[3] = {0, 0, 0}, pt[3] = {0, 0, 0};
    readVec3(impP.get(), imp);
    readVec3(atP.get(), pt);
    if (World* w = worldOf(worldId)) w->applyImpulse(rawId(body), imp, pt);
}

void HostDynamicsWorld::applyForce(int32_t body, ev::Value force, ev::Value at) {
    ev::Persistent fP(force), atP(at);
    float f[3] = {0, 0, 0}, pt[3] = {0, 0, 0};
    readVec3(fP.get(), f);
    readVec3(atP.get(), pt);
    if (World* w = worldOf(worldId)) w->applyForce(rawId(body), f, pt);
}

void HostDynamicsWorld::applyTorque(int32_t body, ev::Value torque) {
    float t[3] = {0, 0, 0};
    readVec3(torque, t);
    if (World* w = worldOf(worldId)) w->applyTorque(rawId(body), t);
}

double HostDynamicsWorld::mass(int32_t body) {
    World* w = worldOf(worldId);
    return w ? w->mass(rawId(body)) : 0.0;
}

void HostDynamicsWorld::moveTo(int32_t body, ev::Value poseVal, std::optional<double> dt) {
    World* w = worldOf(worldId);
    const std::vector<float> pv = readF32List(poseVal, "moveTo");
    if (!w || pv.size() < 7) return;
    bro::dynamics::Pose p;
    for (int i = 0; i < 3; ++i) p.p[i] = pv[i];
    for (int i = 0; i < 4; ++i) p.q[i] = pv[3 + i];
    w->moveTo(rawId(body), p, static_cast<float>(dt.value_or(1.0 / 60.0)));
}

void HostDynamicsWorld::wake(int32_t body) {
    if (World* w = worldOf(worldId)) w->wake(rawId(body));
}

void HostDynamicsWorld::setFilter(int32_t body, double layers, double mask) {
    if (World* w = worldOf(worldId)) {
        w->setFilter(rawId(body), static_cast<std::uint32_t>(layers), static_cast<std::uint32_t>(mask));
    }
}

ev::Value HostDynamicsWorld::moved() {
    std::vector<float> v;
    if (World* w = worldOf(worldId)) {
        const auto& m = w->moved();
        v.resize(m.size() * 9);
        for (std::size_t i = 0; i < m.size(); ++i) {
            float* r = v.data() + i * 9;
            r[0] = static_cast<float>(m[i].body);
            for (int k = 0; k < 3; ++k) r[1 + k] = m[i].pose.p[k];
            for (int k = 0; k < 4; ++k) r[4 + k] = m[i].pose.q[k];
            r[8] = m[i].asleep ? 1.0f : 0.0f;
        }
    }
    return makeF32Array(v);
}

ev::Value HostDynamicsWorld::broken() {
    std::vector<int32_t> v;
    if (World* w = worldOf(worldId)) {
        for (std::uint32_t j : w->broken()) v.push_back(static_cast<int32_t>(j));
    }
    return makeI32Array(v);
}

ev::Value HostDynamicsWorld::touched() {
    std::vector<int32_t> v;
    if (World* w = worldOf(worldId)) {
        for (const bro::dynamics::Touch& t : w->touched()) {
            v.push_back(static_cast<int32_t>(t.a));
            v.push_back(static_cast<int32_t>(t.b));
        }
    }
    return makeI32Array(v);
}

ev::Value HostDynamicsWorld::hits() {
    std::vector<float> v;
    if (World* w = worldOf(worldId)) {
        for (const bro::dynamics::Hit& h : w->hits()) {
            v.push_back(static_cast<float>(h.a));
            v.push_back(static_cast<float>(h.b));
            v.insert(v.end(), h.point, h.point + 3);
            v.insert(v.end(), h.normal, h.normal + 3);
            v.push_back(h.speed);
        }
    }
    return makeF32Array(v);
}

ev::Value HostDynamicsWorld::raycast(ev::Value origin, ev::Value direction,
                                     std::optional<double> maxDistance, std::optional<int32_t> mask) {
    ev::Persistent orgP(origin), dirP(direction);
    float ray[6] = {0, 0, 0, 0, 0, 0};
    readVec3(orgP.get(), ray);
    readVec3(dirP.get(), ray + 3);
    World* w = worldOf(worldId);
    if (!w) return ev::null();
    const bro::dynamics::RayHit h = w->raycast(
        ray, ray + 3, static_cast<float>(maxDistance.value_or(1000.0)),
        static_cast<std::uint32_t>(mask.value_or(-1)));
    if (!h.hit) return ev::null();
    ev::ArrayBuilder pt, norm;
    for (int i = 0; i < 3; ++i) {
        pt.push(static_cast<double>(h.point[i]));
        norm.push(static_cast<double>(h.normal[i]));
    }
    ev::ObjectBuilder o;
    o.set("body", static_cast<double>(static_cast<float>(h.body)));
    o.set("point", pt.build());
    o.set("normal", norm.build());
    o.set("distance", static_cast<double>(h.distance));
    return o.build();
}

namespace {

bro::dynamics::Capsule readCapsule(ev::Value c) {
    bro::dynamics::Capsule cap;
    dynamics_detail::readVec3(ev::getProperty(c, "a"), cap.a);
    dynamics_detail::readVec3(ev::getProperty(c, "b"), cap.b);
    cap.radius = static_cast<float>(readNumProp(c, "radius", 0.5));
    return cap;
}

ev::Value vec3Value(const float v[3]) {
    ev::ArrayBuilder a;
    for (int i = 0; i < 3; ++i) a.push(static_cast<double>(v[i]));
    return a.build();
}

ev::Value planesValue(const std::vector<bro::dynamics::MoverPlane>& planes) {
    ev::ArrayBuilder arr;
    for (const auto& p : planes) {
        ev::ObjectBuilder o;
        o.set("normal", vec3Value(p.normal));
        o.set("point", vec3Value(p.point));
        o.set("body", p.body == 0xFFFFFFFFu ? -1.0 : static_cast<double>(p.body));
        arr.push(o.build());
    }
    return arr.build();
}

}  // namespace

ev::Value HostDynamicsWorld::moveCapsule(ev::Value position, ev::Value capsule, ev::Value translation,
                                         std::optional<ev::Value> velocity, std::optional<int32_t> mask) {
    ev::Persistent posP(position), capP(capsule), trP(translation);
    float p[3] = {0, 0, 0}, t[3] = {0, 0, 0}, v[3] = {0, 0, 0};
    dynamics_detail::readVec3(posP.get(), p);
    dynamics_detail::readVec3(trP.get(), t);
    if (velocity) dynamics_detail::readVec3(*velocity, v);
    const bro::dynamics::Capsule cap = readCapsule(capP.get());
    World* w = worldOf(worldId);
    if (!w) return ev::null();
    const bro::dynamics::MoveResult r = w->moveCapsule(p, cap, t, v, static_cast<std::uint32_t>(mask.value_or(-1)));
    ev::ObjectBuilder o;
    o.set("position", vec3Value(r.position));
    o.set("velocity", vec3Value(r.velocity));
    o.set("planes", planesValue(r.planes));
    return o.build();
}

ev::Value HostDynamicsWorld::collideCapsule(ev::Value position, ev::Value capsule, std::optional<int32_t> mask) {
    ev::Persistent posP(position), capP(capsule);
    float p[3] = {0, 0, 0};
    dynamics_detail::readVec3(posP.get(), p);
    const bro::dynamics::Capsule cap = readCapsule(capP.get());
    World* w = worldOf(worldId);
    if (!w) return ev::null();
    return planesValue(w->collideCapsule(p, cap, static_cast<std::uint32_t>(mask.value_or(-1))));
}

ev::Value HostDynamicsWorld::countsGet() {
    bro::dynamics::Counts c{};
    if (World* w = worldOf(worldId)) c = w->counts();
    ev::ObjectBuilder o;
    o.set("bodies", static_cast<double>(c.bodies));
    o.set("joints", static_cast<double>(c.joints));
    o.set("awake", static_cast<double>(c.awake));
    o.set("stepMs", static_cast<double>(c.stepMs));
    o.set("beforeMs", static_cast<double>(c.beforeMs));
    o.set("solveMs", static_cast<double>(c.solveMs));
    o.set("afterMs", static_cast<double>(c.afterMs));
    return o.build();
}

}  // namespace dynamics_detail

// Host readers of a world: nav bakes, agent ground follow.
dynamics::World* dynamicsWorld(int32_t id) { return dynamics_detail::worldOf(id); }

int32_t dynamicsWorldId(bronze::Value world) {
    if (auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(
            dynamics_detail::g_dynamicsWorldClass.unwrap(world))) {
        return dynamics_detail::worldOf(hw->worldId) ? hw->worldId : -1;
    }
    if (!ev::isObject(world)) return -1;
    const bronze::Value id = ev::getProperty(world, "_id");
    if (!ev::isNumber(id)) return -1;
    const int32_t n = static_cast<int32_t>(ev::toDouble(id));
    return dynamics_detail::worldOf(n) ? n : -1;
}

void releaseDynamicsWorlds() {
    if (!t_worlds) return;
    auto* table = t_worlds;
    t_worlds = nullptr;
    delete table;
}

namespace {

std::unique_ptr<dynamics_detail::HostDynamicsWorld> createWorldFn(std::optional<ev::Value> options) {
    return std::make_unique<dynamics_detail::HostDynamicsWorld>(options);
}

}  // namespace

void installDynamicsApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value dynObj = ev::getProperty(root.get(), "dynamics");
    if (!ev::isObject(dynObj)) return;
    ev::Persistent dynP(dynObj);

    dynamics_detail::installDynamicsStructureClass();
    dynamics_detail::installStructurePlanClass();

    using W = dynamics_detail::HostDynamicsWorld;
    ev::Value worldCtor = ev::bindClass<W>(false)
        .ctor<std::optional<ev::Value>>()
        .readonlyField<&W::worldId>("_id")
        .method<&W::destroy>("destroy")
        .method<&W::setGravity>("setGravity")
        .method<&W::addBox>("addBox")
        .method<&W::addSphere>("addSphere")
        .method<&W::addCapsule>("addCapsule")
        .method<&W::addHull>("addHull")
        .method<&W::addCylinder>("addCylinder")
        .method<&W::addMesh>("addMesh")
        .method<&W::addCompound>("addCompound")
        .method<&W::addHeightField>("addHeightField")
        .method<&W::removeBody>("removeBody")
        .method<&W::hasBody>("hasBody")
        .prop<&W::maxSpeedGet, &W::maxSpeedSet>("maxSpeed")
        .prop<&W::hitSpeedGet, &W::hitSpeedSet>("hitSpeed")
        .method<&W::setWorkers>("setWorkers")
        .method<&W::addJoint>("addJoint")
        .method<&W::removeJoint>("removeJoint")
        .method<&W::hasJoint>("hasJoint")
        .method<&W::jointLoad>("jointLoad")
        .method<&W::setJointMotor>("setJointMotor")
        .method<&W::setJointTarget>("setJointTarget")
        .method<&W::setJointRotation>("setJointRotation")
        .method<&W::setJointLimits>("setJointLimits")
        .method<&W::jointState>("jointState")
        .method<&W::step>("step")
        .method<&W::stepAsync>("stepAsync")
        .method<&W::join>("join")
        .prop<&W::steppingGet>("stepping")
        .method<&W::pose>("pose")
        .method<&W::setPose>("setPose")
        .method<&W::velocity>("velocity")
        .method<&W::setVelocity>("setVelocity")
        .method<&W::applyImpulse>("applyImpulse")
        .method<&W::applyForce>("applyForce")
        .method<&W::applyTorque>("applyTorque")
        .method<&W::mass>("mass")
        .method<&W::moveTo>("moveTo")
        .method<&W::wake>("wake")
        .method<&W::setFilter>("setFilter")
        .method<&W::moved>("moved")
        .method<&W::broken>("broken")
        .method<&W::touched>("touched")
        .method<&W::hits>("hits")
        .method<&W::raycast>("raycast")
        .method<&W::moveCapsule>("moveCapsule")
        .method<&W::collideCapsule>("collideCapsule")
        .prop<&W::countsGet>("counts")
        .method<&W::addStructure>("addStructure")
        .install()
        .constructor();

    ev::setProperty(dynP.get(), "World", worldCtor);
    dynamics_detail::installSolidClass(dynP.get());
    ev::bindNamespace(dynP.get(), "bro.dynamics")
        .fn<&createWorldFn>("createWorld")
        .fn<&dynamics_detail::planStructureFn>("planStructure");
}

}  // namespace bro::bronze_host
