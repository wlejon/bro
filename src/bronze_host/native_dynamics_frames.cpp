// native_dynamics_frames.cpp — Bronze JS bindings for bro.dynamics.Frame (nested
// f64 6-DOF reference frames), World.setFrame, spatial GravityZones, and World.transferBody.

#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

using bro::dynamics::FrameCoupling;
using bro::dynamics::FrameStateD;
using bro::dynamics::GravityZoneBounds;
using bro::dynamics::GravityZoneDesc;
using bro::dynamics::GravityZoneKind;
using bro::dynamics::PoseD;
using bro::dynamics::ReferenceFrame;
using bro::dynamics::World;

bool readQuatD(ev::Value v, double out[4]) {
    if (ev::isTypedArray(v)) {
        const auto info = ev::typedArrayInfo(v);
        if (!info.data || info.elementCount < 4) return false;
        if (info.elementKind == ev::elements::Float64) {
            const auto* src = reinterpret_cast<const double*>(info.data);
            for (int k = 0; k < 4; ++k) out[k] = src[k];
            return true;
        }
        if (info.elementKind == ev::elements::Float32) {
            const auto* src = reinterpret_cast<const float*>(info.data);
            for (int k = 0; k < 4; ++k) out[k] = src[k];
            return true;
        }
        return false;
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent vp(v);
    const double len = ev::toDouble(ev::getProperty(vp.get(), "length"));
    if (!(len >= 4.0)) return false;
    for (int k = 0; k < 4; ++k) out[k] = ev::toDouble(ev::getElement(vp.get(), k));
    return true;
}

bool readPoseD(ev::Value v, PoseD& out) {
    if (ev::isTypedArray(v)) {
        const auto info = ev::typedArrayInfo(v);
        if (!info.data || info.elementCount < 7) return false;
        if (info.elementKind == ev::elements::Float64) {
            const auto* src = reinterpret_cast<const double*>(info.data);
            for (int k = 0; k < 3; ++k) out.p[k] = src[k];
            for (int k = 0; k < 4; ++k) out.q[k] = static_cast<float>(src[3 + k]);
            return true;
        }
        if (info.elementKind == ev::elements::Float32) {
            const auto* src = reinterpret_cast<const float*>(info.data);
            for (int k = 0; k < 3; ++k) out.p[k] = src[k];
            for (int k = 0; k < 4; ++k) out.q[k] = src[3 + k];
            return true;
        }
        return false;
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent vp(v);
    const ev::Value posV = ev::getProperty(vp.get(), "position");
    const ev::Value rotV = ev::getProperty(vp.get(), "rotation");
    if (!ev::isUndefined(posV) || !ev::isUndefined(rotV)) {
        readVec3d(posV, out.p);
        readQuat(rotV, out.q);
        return true;
    }
    const double len = ev::toDouble(ev::getProperty(vp.get(), "length"));
    if (!(len >= 7.0)) return false;
    for (int k = 0; k < 3; ++k) out.p[k] = ev::toDouble(ev::getElement(vp.get(), k));
    for (int k = 0; k < 4; ++k) out.q[k] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 3 + k)));
    return true;
}

ev::Value writeF64(const double* src, std::size_t count, std::optional<ev::Value> outVal, const char* what) {
    if (outVal.has_value() && !ev::isUndefined(*outVal) && !ev::isNull(*outVal)) {
        ev::Persistent op(*outVal);
        if (!ev::isTypedArray(op.get())) {
            ev::throwTypeError(std::string("bro.dynamics: ") + what + ": out must be Float64Array");
        }
        const auto oi = ev::typedArrayInfo(op.get());
        if (!oi.data || oi.elementKind != ev::elements::Float64 || oi.elementCount < count) {
            ev::throwRangeError(std::string("bro.dynamics: ") + what + ": out Float64Array too small");
        }
        auto* dst = reinterpret_cast<double*>(oi.data);
        for (std::size_t i = 0; i < count; ++i) dst[i] = src[i];
        return op.get();
    }
    ev::Value arr = ev::createTypedArray(ev::elements::Float64, count);
    const auto oi = ev::typedArrayInfo(arr);
    if (oi.data) {
        auto* dst = reinterpret_cast<double*>(oi.data);
        for (std::size_t i = 0; i < count; ++i) dst[i] = src[i];
    }
    return arr;
}

ev::Value writePoseD(const PoseD& p, std::optional<ev::Value> outVal, const char* what) {
    const double buf[7] = {p.p[0], p.p[1], p.p[2], p.q[0], p.q[1], p.q[2], p.q[3]};
    return writeF64(buf, 7, outVal, what);
}

ev::Value makeVelObj(const float lin[3], const float ang[3]) {
    ev::Persistent linV(makeF32Array({lin[0], lin[1], lin[2]}));
    ev::Persistent angV(makeF32Array({ang[0], ang[1], ang[2]}));
    ev::ObjectBuilder o;
    o.set("linear", linV.get());
    o.set("angular", angV.get());
    return o.build();
}

ev::Value makeRayObj(const double orig[3], const double dir[3]) {
    ev::Persistent oV(writeF64(orig, 3, std::nullopt, "ray.origin"));
    ev::Persistent dV(writeF64(dir, 3, std::nullopt, "ray.direction"));
    ev::ObjectBuilder o;
    o.set("origin", oV.get());
    o.set("direction", dV.get());
    return o.build();
}

void parseFrameStateProps(ev::Value obj, FrameStateD& s, bool& hasExplicitAcc) {
    if (!ev::isObject(obj)) return;
    ev::Persistent op(obj);
    readVec3d(ev::getProperty(op.get(), "position"), s.p);
    readQuatD(ev::getProperty(op.get(), "rotation"), s.q);
    readVec3d(ev::getProperty(op.get(), "velocity"), s.v);
    readVec3d(ev::getProperty(op.get(), "angular"), s.w);
    const bool hasLinA = readVec3d(ev::getProperty(op.get(), "linearAcc"), s.a);
    const bool hasAngA = readVec3d(ev::getProperty(op.get(), "angularAcc"), s.alpha);
    hasExplicitAcc = hasLinA || hasAngA;
    readVec3d(ev::getProperty(op.get(), "externalGravity"), s.extGravity);
}

FrameCoupling parseCoupling(ev::Value obj) {
    FrameCoupling c;
    if (!ev::isObject(obj)) return c;
    ev::Persistent op(obj);
    c.linearScale = static_cast<float>(readNumProp(op.get(), "linearScale", c.linearScale));
    c.angularScale = static_cast<float>(readNumProp(op.get(), "angularScale", c.angularScale));
    c.coriolisScale = static_cast<float>(readNumProp(op.get(), "coriolisScale", c.coriolisScale));
    c.maxLinearAcc = static_cast<float>(readNumProp(op.get(), "maxLinearAcc", c.maxLinearAcc));
    c.maxAngularAcc = static_cast<float>(readNumProp(op.get(), "maxAngularAcc", c.maxAngularAcc));
    c.maxCentrifugalAcc = static_cast<float>(readNumProp(op.get(), "maxCentrifugalAcc", c.maxCentrifugalAcc));
    c.wakeAccThreshold = static_cast<float>(readNumProp(op.get(), "wakeAccThreshold", c.wakeAccThreshold));
    return c;
}

GravityZoneDesc parseGravityZone(ev::Value obj) {
    GravityZoneDesc d;
    if (!ev::isObject(obj)) {
        ev::throwTypeError("bro.dynamics: addGravityZone expects an options object");
    }
    ev::Persistent op(obj);
    const ev::Value kindV = ev::getProperty(op.get(), "kind");
    if (ev::isString(kindV)) {
        const std::string ks = ev::toUtf8(kindV);
        if (ks == "directional") d.kind = GravityZoneKind::Directional;
        else if (ks == "radial") d.kind = GravityZoneKind::Radial;
        else if (ks == "spin") d.kind = GravityZoneKind::Spin;
        else if (ks == "zero") d.kind = GravityZoneKind::Zero;
        else ev::throwTypeError("bro.dynamics: GravityZone.kind must be 'directional', 'radial', 'spin', or 'zero'");
    }
    const ev::Value boundsV = ev::getProperty(op.get(), "bounds");
    if (ev::isString(boundsV)) {
        const std::string bs = ev::toUtf8(boundsV);
        if (bs == "infinite") d.bounds = GravityZoneBounds::Infinite;
        else if (bs == "box") d.bounds = GravityZoneBounds::Box;
        else if (bs == "sphere") d.bounds = GravityZoneBounds::Sphere;
        else if (bs == "cylinder") d.bounds = GravityZoneBounds::Cylinder;
        else ev::throwTypeError("bro.dynamics: GravityZone.bounds must be 'infinite', 'box', 'sphere', or 'cylinder'");
    }
    readVec3d(ev::getProperty(op.get(), "center"), d.center);
    readQuat(ev::getProperty(op.get(), "rotation"), d.rotation);
    readVec3(ev::getProperty(op.get(), "half"), d.half);
    d.outerRadius = readNumProp(op.get(), "radius", readNumProp(op.get(), "outerRadius", d.outerRadius));
    d.innerRadius = readNumProp(op.get(), "minRadius", readNumProp(op.get(), "innerRadius", d.innerRadius));
    d.halfHeight = static_cast<float>(readNumProp(op.get(), "halfHeight", d.halfHeight));
    d.falloff = static_cast<float>(std::max(0.0, readNumProp(op.get(), "falloff", d.falloff)));
    if (d.kind == GravityZoneKind::Spin) {
        d.gravity[0] = 0.0f; d.gravity[1] = 0.0f; d.gravity[2] = 0.0f;
        readVec3(ev::getProperty(op.get(), "axis"), d.gravity);
    } else {
        readVec3(ev::getProperty(op.get(), "gravity"), d.gravity);
    }
    d.surfaceGravity = readNumProp(op.get(), "surfaceGravity", d.surfaceGravity);
    d.surfaceRadius = readNumProp(op.get(), "surfaceRadius", d.surfaceRadius);
    d.omega = static_cast<float>(readNumProp(op.get(), "omega", d.omega));
    d.priority = readIntProp(op.get(), "priority", d.priority);
    const ev::Value isV = ev::getProperty(op.get(), "inertialScale");
    if (ev::isNumber(isV)) d.inertialScale = static_cast<float>(std::max(0.0, ev::toDouble(isV)));
    return d;
}

HostSceneNodeCell* unwrapAnySceneNodeCell(ev::Value target) {
    if (!ev::isObject(target)) return nullptr;
    auto* cell = static_cast<HostSceneNodeCell*>(ev::handleData(target));
    if (!cell || cell->tag != kHostSceneNodeTag) return nullptr;
    return cell;
}

}  // namespace

struct HostDynamicsFrame {
    std::shared_ptr<ReferenceFrame> frame;

    explicit HostDynamicsFrame(std::optional<ev::Value> options) : frame(std::make_shared<ReferenceFrame>()) {
        if (options && ev::isObject(*options)) {
            ev::Persistent op(*options);
            const ev::Value pv = ev::getProperty(op.get(), "parent");
            if (auto pf = frameOfValue(pv)) frame->setParent(std::move(pf));
            FrameStateD s = frame->state();
            bool hasAcc = false;
            parseFrameStateProps(op.get(), s, hasAcc);
            frame->setState(s);
        }
    }

    bool setParent(ev::Value parentVal) {
        if (ev::isNull(parentVal) || ev::isUndefined(parentVal)) return frame->setParent(nullptr);
        auto pf = frameOfValue(parentVal);
        if (!pf) ev::throwTypeError("bro.dynamics: Frame.setParent expects a Frame or null");
        return frame->setParent(std::move(pf));
    }

    void setMotion(ev::Value opts, std::optional<double> dtVal) {
        if (!ev::isObject(opts)) return;
        FrameStateD next = frame->state();
        bool hasExplicitAcc = false;
        parseFrameStateProps(opts, next, hasExplicitAcc);
        const double dt = dtVal.value_or(0.0);
        if (dt > 1e-6 && !hasExplicitAcc) {
            frame->advanceState(next, dt, true);
        } else {
            frame->setState(next);
        }
    }

    void syncFromBody(ev::Value worldVal, int32_t body, std::optional<double> dtVal) {
        World* w = worldOfValue(worldVal);
        if (!w || !w->hasBody(rawId(body))) return;
        const PoseD p = w->poseD(rawId(body));
        float lin[3], ang[3], grav[3];
        w->velocity(rawId(body), lin, ang);
        w->sampleGravity(p.p, grav);
        FrameStateD next = frame->state();
        for (int k = 0; k < 3; ++k) {
            next.p[k] = p.p[k];
            next.v[k] = lin[k];
            next.w[k] = ang[k];
            next.extGravity[k] = grav[k];
        }
        for (int k = 0; k < 4; ++k) next.q[k] = p.q[k];
        const double dt = dtVal.value_or(0.0);
        if (dt > 1e-6) frame->advanceState(next, dt, true);
        else frame->setState(next);
    }

    void syncToBody(ev::Value worldVal, int32_t body, std::optional<double> dtVal) {
        World* w = worldOfValue(worldVal);
        if (!w || !w->hasBody(rawId(body))) return;
        const FrameStateD& s = frame->state();
        PoseD p;
        for (int k = 0; k < 3; ++k) p.p[k] = s.p[k];
        for (int k = 0; k < 4; ++k) p.q[k] = static_cast<float>(s.q[k]);
        w->moveToD(rawId(body), p, static_cast<float>(dtVal.value_or(1.0 / 60.0)));
    }

    void syncSceneNode(ev::Value nodeVal, std::optional<ev::Value> cameraOriginVal) {
        HostSceneNodeCell* cell = unwrapAnySceneNodeCell(nodeVal);
        scene::SceneNode* n = cell ? cell->node() : nullptr;
        if (!n) ev::throwTypeError("bro.dynamics: Frame.syncSceneNode expects a bro.scene SceneNode");
        const FrameStateD rs = frame->rootState();
        if (cameraOriginVal && !ev::isUndefined(*cameraOriginVal) && !ev::isNull(*cameraOriginVal)) {
            double camOrig[3] = {0.0, 0.0, 0.0};
            readVec3d(*cameraOriginVal, camOrig);
            n->clearOrigin();
            n->setPosition(static_cast<float>(rs.p[0] - camOrig[0]),
                           static_cast<float>(rs.p[1] - camOrig[1]),
                           static_cast<float>(rs.p[2] - camOrig[2]));
        } else {
            n->setOrigin(rs.p[0], rs.p[1], rs.p[2]);
            const auto& pos = n->position();
            if (pos.x != 0.0f || pos.y != 0.0f || pos.z != 0.0f) {
                n->setPosition(0.0f, 0.0f, 0.0f);
            }
            if (auto* g = cell->graph()) n->rebaseOrigin(g->cameraOrigin());
        }
        const bromath::Quat nextQ{static_cast<float>(rs.q[0]), static_cast<float>(rs.q[1]),
                                  static_cast<float>(rs.q[2]), static_cast<float>(rs.q[3])};
        const auto& curQ = n->rotation();
        if (curQ.x != nextQ.x || curQ.y != nextQ.y || curQ.z != nextQ.z || curQ.w != nextQ.w) {
            n->setRotation(nextQ);
        }
    }

    ev::Value poseD(std::optional<ev::Value> outVal) {
        const FrameStateD& s = frame->state();
        const double buf[7] = {s.p[0], s.p[1], s.p[2], s.q[0], s.q[1], s.q[2], s.q[3]};
        return writeF64(buf, 7, outVal, "Frame.poseD");
    }

    ev::Value rootPoseD(std::optional<ev::Value> outVal) {
        const FrameStateD rs = frame->rootState();
        const double buf[7] = {rs.p[0], rs.p[1], rs.p[2], rs.q[0], rs.q[1], rs.q[2], rs.q[3]};
        return writeF64(buf, 7, outVal, "Frame.rootPoseD");
    }

    ev::Value velocity() {
        const FrameStateD& s = frame->state();
        const float lin[3] = {static_cast<float>(s.v[0]), static_cast<float>(s.v[1]), static_cast<float>(s.v[2])};
        const float ang[3] = {static_cast<float>(s.w[0]), static_cast<float>(s.w[1]), static_cast<float>(s.w[2])};
        return makeVelObj(lin, ang);
    }

    ev::Value rootVelocity() {
        const FrameStateD rs = frame->rootState();
        const float lin[3] = {static_cast<float>(rs.v[0]), static_cast<float>(rs.v[1]), static_cast<float>(rs.v[2])};
        const float ang[3] = {static_cast<float>(rs.w[0]), static_cast<float>(rs.w[1]), static_cast<float>(rs.w[2])};
        return makeVelObj(lin, ang);
    }

    ev::Value localToParentPoint(ev::Value pt, std::optional<ev::Value> outVal) {
        double p[3] = {0, 0, 0}, out[3];
        readVec3d(pt, p);
        frame->localToParentPoint(p, out);
        return writeF64(out, 3, outVal, "Frame.localToParentPoint");
    }

    ev::Value parentToLocalPoint(ev::Value pt, std::optional<ev::Value> outVal) {
        double p[3] = {0, 0, 0}, out[3];
        readVec3d(pt, p);
        frame->parentToLocalPoint(p, out);
        return writeF64(out, 3, outVal, "Frame.parentToLocalPoint");
    }

    ev::Value localToRootPoint(ev::Value pt, std::optional<ev::Value> outVal) {
        double p[3] = {0, 0, 0}, out[3];
        readVec3d(pt, p);
        frame->localToRootPoint(p, out);
        return writeF64(out, 3, outVal, "Frame.localToRootPoint");
    }

    ev::Value rootToLocalPoint(ev::Value pt, std::optional<ev::Value> outVal) {
        double p[3] = {0, 0, 0}, out[3];
        readVec3d(pt, p);
        frame->rootToLocalPoint(p, out);
        return writeF64(out, 3, outVal, "Frame.rootToLocalPoint");
    }

    ev::Value localToParentPose(ev::Value pv, std::optional<ev::Value> outVal) {
        PoseD p;
        readPoseD(pv, p);
        return writePoseD(frame->localToParentPose(p), outVal, "Frame.localToParentPose");
    }

    ev::Value parentToLocalPose(ev::Value pv, std::optional<ev::Value> outVal) {
        PoseD p;
        readPoseD(pv, p);
        return writePoseD(frame->parentToLocalPose(p), outVal, "Frame.parentToLocalPose");
    }

    ev::Value localToParentVelocity(ev::Value posV, ev::Value linV, std::optional<ev::Value> angV) {
        ev::Persistent pp(posV), lp(linV);
        double pos[3] = {0, 0, 0};
        float lin[3] = {0, 0, 0}, ang[3] = {0, 0, 0}, oLin[3], oAng[3];
        readVec3d(pp.get(), pos);
        readVec3(lp.get(), lin);
        if (angV) readVec3(*angV, ang);
        frame->localToParentVelocity(pos, lin, ang, oLin, oAng);
        return makeVelObj(oLin, oAng);
    }

    ev::Value parentToLocalVelocity(ev::Value posV, ev::Value linV, std::optional<ev::Value> angV) {
        ev::Persistent pp(posV), lp(linV);
        double pos[3] = {0, 0, 0};
        float lin[3] = {0, 0, 0}, ang[3] = {0, 0, 0}, oLin[3], oAng[3];
        readVec3d(pp.get(), pos);
        readVec3(lp.get(), lin);
        if (angV) readVec3(*angV, ang);
        frame->parentToLocalVelocity(pos, lin, ang, oLin, oAng);
        return makeVelObj(oLin, oAng);
    }

    ev::Value parentToLocalRay(ev::Value origV, ev::Value dirV) {
        ev::Persistent op(origV), dp(dirV);
        double o[3] = {0, 0, 0}, d[3] = {0, 0, 0}, oo[3], od[3];
        readVec3d(op.get(), o);
        readVec3d(dp.get(), d);
        frame->parentToLocalPoint(o, oo);
        frame->parentToLocalVector(d, od);
        return makeRayObj(oo, od);
    }

    ev::Value localToParentRay(ev::Value origV, ev::Value dirV) {
        ev::Persistent op(origV), dp(dirV);
        double o[3] = {0, 0, 0}, d[3] = {0, 0, 0}, oo[3], od[3];
        readVec3d(op.get(), o);
        readVec3d(dp.get(), d);
        frame->localToParentPoint(o, oo);
        frame->localToParentVector(d, od);
        return makeRayObj(oo, od);
    }

    ev::Value transformPoseTo(ev::Value targetFrameVal, ev::Value pv, std::optional<ev::Value> outVal) {
        ev::Persistent tp(targetFrameVal), pp(pv);
        auto tf = frameOfValue(tp.get());
        PoseD p;
        readPoseD(pp.get(), p);
        return writePoseD(ReferenceFrame::transformPose(frame.get(), tf.get(), p), outVal, "Frame.transformPoseTo");
    }

    ev::Value transformVelocityTo(ev::Value targetFrameVal, ev::Value posV, ev::Value linV,
                                  std::optional<ev::Value> angV) {
        ev::Persistent tp(targetFrameVal), pp(posV), lp(linV);
        auto tf = frameOfValue(tp.get());
        double pos[3] = {0, 0, 0};
        float lin[3] = {0, 0, 0}, ang[3] = {0, 0, 0}, oLin[3], oAng[3];
        readVec3d(pp.get(), pos);
        readVec3(lp.get(), lin);
        if (angV) readVec3(*angV, ang);
        ReferenceFrame::transformVelocity(frame.get(), tf.get(), pos, lin, ang, oLin, oAng);
        return makeVelObj(oLin, oAng);
    }
};

std::shared_ptr<ReferenceFrame> frameOfValue(ev::Value v) noexcept {
    if (auto* hf = static_cast<HostDynamicsFrame*>(g_dynamicsFrameClass.unwrap(v))) {
        return hf->frame;
    }
    return nullptr;
}

void HostDynamicsWorld::setFrame(ev::Value frameVal, std::optional<ev::Value> couplingVal) {
    World* w = worldOf(worldId);
    if (!w) return;
    ev::Persistent fp(frameVal);
    std::shared_ptr<ReferenceFrame> f;
    if (!ev::isNull(fp.get()) && !ev::isUndefined(fp.get())) {
        f = frameOfValue(fp.get());
        if (!f) ev::throwTypeError("bro.dynamics: World.setFrame expects a Frame or null");
    }
    if (couplingVal && ev::isObject(*couplingVal)) {
        w->setFrame(std::move(f), parseCoupling(*couplingVal));
    } else {
        w->setFrame(std::move(f));
    }
}

int32_t HostDynamicsWorld::addGravityZone(ev::Value o) {
    World* w = worldOf(worldId);
    if (!w) return -1;
    const GravityZoneDesc d = parseGravityZone(o);
    return static_cast<int32_t>(w->addGravityZone(d));
}

void HostDynamicsWorld::updateGravityZone(int32_t zone, ev::Value o) {
    World* w = worldOf(worldId);
    if (!w || zone <= 0) return;
    w->updateGravityZone(static_cast<std::uint32_t>(zone), parseGravityZone(o));
}

void HostDynamicsWorld::removeGravityZone(int32_t zone) noexcept {
    if (zone <= 0) return;
    if (World* w = worldOf(worldId)) w->removeGravityZone(static_cast<std::uint32_t>(zone));
}

ev::Value HostDynamicsWorld::sampleGravity(ev::Value point) {
    float g[3] = {0.0f, 0.0f, 0.0f};
    if (World* w = worldOf(worldId)) {
        double p[3] = {0.0, 0.0, 0.0};
        readVec3d(point, p);
        w->sampleGravity(p, g);
    }
    return makeF32Array({g[0], g[1], g[2]});
}

int32_t HostDynamicsWorld::transferBody(int32_t body, ev::Value targetWorldVal,
                                        std::optional<ev::Value> optionsVal) {
    World* src = worldOf(worldId);
    World* dst = worldOfValue(targetWorldVal);
    if (!src || !dst) return -1;
    std::shared_ptr<ReferenceFrame> fromF, toF;
    if (optionsVal && ev::isObject(*optionsVal)) {
        ev::Persistent op(*optionsVal);
        fromF = frameOfValue(ev::getProperty(op.get(), "fromFrame"));
        toF = frameOfValue(ev::getProperty(op.get(), "toFrame"));
    }
    const std::uint32_t nb = src->transferBody(rawId(body), *dst, fromF.get(), toF.get());
    return namedId(nb);
}

namespace {

std::unique_ptr<HostDynamicsFrame> createFrameFn(std::optional<ev::Value> options) {
    return std::make_unique<HostDynamicsFrame>(options);
}

}  // namespace

void installFrameClass(ev::Value dynamics) {
    ev::Persistent dynP(dynamics);
    using F = HostDynamicsFrame;
    ev::Value ctor = ev::bindClass<F>(false)
        .ctor<std::optional<ev::Value>>()
        .method<&F::setParent>("setParent")
        .method<&F::setMotion>("setMotion")
        .method<&F::syncFromBody>("syncFromBody")
        .method<&F::syncToBody>("syncToBody")
        .method<&F::syncSceneNode>("syncSceneNode")
        .method<&F::poseD>("poseD")
        .method<&F::rootPoseD>("rootPoseD")
        .method<&F::velocity>("velocity")
        .method<&F::rootVelocity>("rootVelocity")
        .method<&F::localToParentPoint>("localToParentPoint")
        .method<&F::parentToLocalPoint>("parentToLocalPoint")
        .method<&F::localToRootPoint>("localToRootPoint")
        .method<&F::rootToLocalPoint>("rootToLocalPoint")
        .method<&F::localToParentPose>("localToParentPose")
        .method<&F::parentToLocalPose>("parentToLocalPose")
        .method<&F::localToParentVelocity>("localToParentVelocity")
        .method<&F::parentToLocalVelocity>("parentToLocalVelocity")
        .method<&F::parentToLocalRay>("parentToLocalRay")
        .method<&F::localToParentRay>("localToParentRay")
        .method<&F::transformPoseTo>("transformPoseTo")
        .method<&F::transformVelocityTo>("transformVelocityTo")
        .install()
        .constructor();

    ev::setProperty(dynP.get(), "Frame", ctor);
    ev::bindNamespace(dynP.get(), "bro.dynamics")
        .fn<&createFrameFn>("createFrame");
}

}  // namespace bro::bronze_host::dynamics_detail
