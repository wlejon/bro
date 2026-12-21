// Body builders, joints, and spatial queries for `bro.dynamics` World,
// split from native_dynamics.cpp to keep both files well under 1,000 lines.

#include "bronze_host/native_dynamics_internal.h"
#include "embed/embed_object_builder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

using bro::dynamics::World;

int32_t made(const char* what, std::uint32_t raw) {
    const int32_t id = namedId(raw);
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
    if (readVec3d(ev::getProperty(op.get(), "position"), d.posD)) {
        d.hasPosD = true;
        d.pose.p[0] = static_cast<float>(d.posD[0]);
        d.pose.p[1] = static_cast<float>(d.posD[1]);
        d.pose.p[2] = static_cast<float>(d.posD[2]);
    }
    readQuat(ev::getProperty(op.get(), "rotation"), d.pose.q);
    d.velocity[0] = 0.0f; d.velocity[1] = 0.0f; d.velocity[2] = 0.0f;
    readVec3(ev::getProperty(op.get(), "velocity"), d.velocity);
    d.angular[0] = 0.0f; d.angular[1] = 0.0f; d.angular[2] = 0.0f;
    readVec3(ev::getProperty(op.get(), "angular"), d.angular);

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
    const int32_t flags = parseFlags(op.get());
    d.kinematic = (flags & 1) != 0;
    d.bullet = (flags & 2) != 0;
    d.planar = (flags & 4) != 0;
    d.layers = parseLayers(op.get());
    d.mask = parseMask(op.get());
    const double sleepThresh = readNumProp(op.get(), "sleepThreshold", 0.0);
    if (std::isfinite(sleepThresh) && sleepThresh > 0.0) d.sleepThreshold = static_cast<float>(sleepThresh);
    ev::Value evV = ev::getProperty(op.get(), "events");
    if (!ev::isUndefined(evV)) d.events = ev::toBool(evV);
    ev::Value matV = ev::getProperty(op.get(), "material");
    if (ev::isString(matV)) d.material = ev::toUtf8(matV);
    return d;
}

bro::dynamics::Capsule readCapsule(ev::Value c) {
    bro::dynamics::Capsule cap;
    readVec3(ev::getProperty(c, "a"), cap.a);
    readVec3(ev::getProperty(c, "b"), cap.b);
    cap.radius = static_cast<float>(readNumProp(c, "radius", 0.5));
    return cap;
}

ev::Value vec3Value(const float v[3]) {
    ev::ArrayBuilder a;
    for (int i = 0; i < 3; ++i) a.push(static_cast<double>(v[i]));
    return a.build();
}

ev::Value vec3dValue(const double v[3]) {
    ev::ArrayBuilder a;
    for (int i = 0; i < 3; ++i) a.push(v[i]);
    return a.build();
}

ev::Value planesValue(const std::vector<bro::dynamics::MoverPlaneD>& planes) {
    ev::ArrayBuilder arr;
    for (const auto& p : planes) {
        ev::ObjectBuilder o;
        o.set("normal", vec3Value(p.normal));
        o.set("point", vec3dValue(p.point));
        o.set("body", p.body == 0xFFFFFFFFu ? -1.0 : static_cast<double>(p.body));
        arr.push(o.build());
    }
    return arr.build();
}

}  // namespace

// ---------------------------------------------------------------------------
// Shape builders
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// Joints
// ---------------------------------------------------------------------------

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
    if (kind < 0 || (!ev::isString(kindV) && !ev::isUndefined(kindV))) {
        ev::throwTypeError("bro.dynamics: addJoint: kind is 'weld', 'hinge', 'ball', 'slider', 'wheel', 'distance' or 'filter'");
    }

    bro::dynamics::JointDesc d;
    d.kind = static_cast<bro::dynamics::JointKind>(kind);
    d.anchor[0] = 0.0f; d.anchor[1] = 0.0f; d.anchor[2] = 0.0f;
    if (readVec3d(ev::getProperty(op.get(), "anchor"), d.anchorD)) {
        d.hasAnchorD = true;
        for (int k = 0; k < 3; ++k) d.anchor[k] = static_cast<float>(d.anchorD[k]);
    }
    d.axis[0] = 0.0f; d.axis[1] = 1.0f; d.axis[2] = 0.0f;
    readVec3(ev::getProperty(op.get(), "axis"), d.axis);
    d.breakForce = static_cast<float>(readNumProp(op.get(), "breakForce", 0.0));
    d.breakTorque = static_cast<float>(readNumProp(op.get(), "breakTorque", 0.0));
    d.holdHertz = static_cast<float>(readNumProp(op.get(), "hold", 0.0));
    d.holdDamping = static_cast<float>(readNumProp(op.get(), "holdDamping", -1.0));

    if (readVec3d(ev::getProperty(op.get(), "anchorB"), d.anchorBD)) {
        d.hasAnchorB = true;
        d.hasAnchorBD = true;
        for (int k = 0; k < 3; ++k) d.anchorB[k] = static_cast<float>(d.anchorBD[k]);
    }
    d.axisB[0] = 0.0f; d.axisB[1] = 0.0f; d.axisB[2] = 1.0f;
    if (readVec3(ev::getProperty(op.get(), "axisB"), d.axisB)) d.hasAxisB = true;

    ev::Value lowV = ev::getProperty(op.get(), "lower");
    ev::Value upV = ev::getProperty(op.get(), "upper");
    ev::Value enLimV = ev::getProperty(op.get(), "enableLimit");
    if (!ev::isUndefined(lowV) || !ev::isUndefined(upV) || ev::toBool(enLimV)) {
        d.lower = ev::isUndefined(lowV) ? 0.0f : static_cast<float>(ev::toDouble(lowV));
        d.upper = ev::isUndefined(upV) ? 0.0f : static_cast<float>(ev::toDouble(upV));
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

void HostDynamicsWorld::removeJoint(int32_t joint) noexcept {
    if (World* w = worldOf(worldId)) w->removeJoint(rawId(joint));
}

bool HostDynamicsWorld::hasJoint(int32_t joint) noexcept {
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
                                      std::optional<bool> enabled) noexcept {
    if (World* w = worldOf(worldId)) {
        w->setJointMotor(rawId(joint), static_cast<float>(speed),
                         static_cast<float>(maxEffort.value_or(1e6)), enabled.value_or(true));
    }
}

void HostDynamicsWorld::setJointTarget(int32_t joint, double target, std::optional<double> hertz,
                                       std::optional<double> damping, std::optional<double> maxEffort,
                                       std::optional<bool> enabled) noexcept {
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
                                       std::optional<bool> enabled) noexcept {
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

// ---------------------------------------------------------------------------
// Spatial queries
// ---------------------------------------------------------------------------

ev::Value HostDynamicsWorld::raycast(ev::Value origin, ev::Value direction,
                                     std::optional<double> maxDistance, std::optional<int32_t> mask) {
    ev::Persistent orgP(origin), dirP(direction);
    double o[3] = {0, 0, 0}, d[3] = {0, 0, 0};
    readVec3d(orgP.get(), o);
    readVec3d(dirP.get(), d);
    World* w = worldOf(worldId);
    if (!w) return ev::null();
    const bro::dynamics::RayHitD h = w->raycastD(
        o, d, maxDistance.value_or(1000.0),
        static_cast<std::uint32_t>(mask.value_or(-1)));
    if (!h.hit) return ev::null();
    ev::ArrayBuilder pt, norm;
    for (int i = 0; i < 3; ++i) {
        pt.push(h.point[i]);
        norm.push(static_cast<double>(h.normal[i]));
    }
    ev::ObjectBuilder out;
    out.set("body", h.body == bro::dynamics::kWorld ? -1.0 : static_cast<double>(h.body));
    out.set("instance", static_cast<double>(h.instance));
    out.set("structure", static_cast<double>(h.structure));
    out.set("cell", static_cast<double>(h.cell));
    out.set("point", pt.build());
    out.set("normal", norm.build());
    out.set("distance", h.distance);
    return out.build();
}

ev::Value HostDynamicsWorld::moveCapsule(ev::Value position, ev::Value capsule, ev::Value translation,
                                         std::optional<ev::Value> velocity, std::optional<int32_t> mask) {
    ev::Persistent posP(position), capP(capsule), trP(translation);
    double p[3] = {0, 0, 0}, t[3] = {0, 0, 0};
    float v[3] = {0, 0, 0};
    readVec3d(posP.get(), p);
    readVec3d(trP.get(), t);
    if (velocity) readVec3(*velocity, v);
    const bro::dynamics::Capsule cap = readCapsule(capP.get());
    World* w = worldOf(worldId);
    if (!w) return ev::null();
    const bro::dynamics::MoveResultD r = w->moveCapsuleD(p, cap, t, v, static_cast<std::uint32_t>(mask.value_or(-1)));
    ev::ObjectBuilder o;
    o.set("position", vec3dValue(r.position));
    o.set("velocity", vec3Value(r.velocity));
    o.set("planes", planesValue(r.planes));
    return o.build();
}

ev::Value HostDynamicsWorld::collideCapsule(ev::Value position, ev::Value capsule, std::optional<int32_t> mask) {
    ev::Persistent posP(position), capP(capsule);
    double p[3] = {0, 0, 0};
    readVec3d(posP.get(), p);
    const bro::dynamics::Capsule cap = readCapsule(capP.get());
    World* w = worldOf(worldId);
    if (!w) return ev::null();
    return planesValue(w->collideCapsuleD(p, cap, static_cast<std::uint32_t>(mask.value_or(-1))));
}

}  // namespace bro::bronze_host::dynamics_detail
