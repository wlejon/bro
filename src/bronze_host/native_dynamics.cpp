// `bro.dynamics` (docs/dynamics-api.js): worlds of dynamics::World (src/dynamics/world.h).
// A world belongs to the thread that made it: the table is per thread, and a
// Worker's worlds are its own.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/native_dynamics_internal.h"
#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "engine/engine.h"
#include "util/log.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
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

}  // namespace

namespace dynamics_detail {

double readNumProp(ev::Value obj, const char* key, double fallback) {
    ev::Value v = ev::getProperty(obj, key);
    return ev::isUndefined(v) ? fallback : ev::toDouble(v);
}

int32_t readIntProp(ev::Value obj, const char* key, int32_t fallback) {
    ev::Value v = ev::getProperty(obj, key);
    return ev::isUndefined(v) ? fallback : static_cast<int32_t>(ev::toDouble(v));
}

bro::dynamics::World* worldInFlightOf(int32_t id) noexcept {
    if (!t_worlds) return nullptr;
    auto& t = *t_worlds;
    if (id < 0 || static_cast<std::size_t>(id) >= t.size()) return nullptr;
    return t[static_cast<std::size_t>(id)].get();
}

// Each of a world's warnings to the log, once.
thread_local std::unordered_map<int32_t, std::size_t> t_said;
void sayWarnings(int32_t id, const World& w) noexcept {
    const auto& all = w.warnings();
    if (all.empty()) return;
    std::size_t& n = t_said[id];
    for (; n < all.size(); n++) LOG_WARN("bro.dynamics: %s", all[n].text.c_str());
}

bro::dynamics::World* worldOf(int32_t id) noexcept {
    World* w = worldInFlightOf(id);
    if (w) {
        w->join();
        followKernelFields(id, *w);
        sayWarnings(id, *w);
    }
    return w;
}

bro::dynamics::Structure* structureOf(int32_t worldId, int32_t structureId) noexcept {
    World* w = worldOf(worldId);
    return w ? w->structure(rawId(structureId)) : nullptr;
}

bro::dynamics::World* worldOfValue(ev::Value v) noexcept {
    auto* hw = static_cast<HostDynamicsWorld*>(g_dynamicsWorldClass.unwrap(v));
    return hw ? worldOf(hw->worldId) : nullptr;
}

bro::dynamics::Structure* structureOfValue(ev::Value v) noexcept {
    auto* hs = static_cast<HostDynamicsStructure*>(g_dynamicsStructureClass.unwrap(v));
    return hs ? structureOf(hs->worldId, hs->structureId) : nullptr;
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

bool readVec3d(ev::Value v, double out[3]) {
    if (!ev::toBool(v) || !ev::isObject(v)) return false;
    ev::Persistent vp(v);
    out[0] = ev::toDouble(ev::getElement(vp.get(), 0));
    out[1] = ev::toDouble(ev::getElement(vp.get(), 1));
    out[2] = ev::toDouble(ev::getElement(vp.get(), 2));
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

uint32_t parseLayers(ev::Value obj) {
    ev::Value v = ev::getProperty(obj, "layers");
    return ev::isUndefined(v) ? 1u : static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(v)));
}
uint32_t parseMask(ev::Value obj) {
    ev::Value v = ev::getProperty(obj, "mask");
    return ev::isUndefined(v) ? 0xFFFFFFFFu : static_cast<uint32_t>(static_cast<int64_t>(ev::toDouble(v)));
}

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
        ev::Value det = ev::getProperty(op.get(), "deterministic");
        if (ev::isBool(det) && ev::toBool(det)) {
            if (World* wp = worldOf(worldId)) {
                wp->setWorkers(1);
                wp->setWarmStarting(false);
                wp->setContactRecycleDistance(0.0f);
            }
        }
        ev::Value w = ev::getProperty(op.get(), "workers");
        if (!ev::isUndefined(w)) setWorkers(w);
        ev::Value ws = ev::getProperty(op.get(), "warmStarting");
        if (ev::isBool(ws)) {
            if (World* wp = worldOf(worldId)) wp->setWarmStarting(ev::toBool(ws));
        }
        ev::Value crd = ev::getProperty(op.get(), "contactRecycleDistance");
        if (ev::isNumber(crd)) {
            if (World* wp = worldOf(worldId)) {
                wp->setContactRecycleDistance(static_cast<float>(ev::toDouble(crd)));
            }
        }
    }
}

void HostDynamicsWorld::destroy() noexcept {
    if (worldId < 0 || !t_worlds) return;
    auto& t = *t_worlds;
    if (static_cast<std::size_t>(worldId) < t.size()) {
        if (World* w = t[static_cast<std::size_t>(worldId)].get()) {
            if (auto* eng = hostEngine()) {
                if (auto* wa = eng->existingWorldAudio()) wa->dynamicsBridge().unbindWorld(wa, w);
            }
        }
        t[static_cast<std::size_t>(worldId)].reset();
    }
    forgetKernelFields(worldId);
    forgetVoxelColliders(worldId);
    t_said.erase(worldId);
    shown.reset();
    shownIn.reset();
    worldId = -1;
}

void HostDynamicsWorld::setGravity(ev::Value g) {
    float v[3] = {0.0f, 0.0f, 0.0f};
    readVec3(g, v);
    if (World* w = worldOf(worldId)) w->setGravity(v[0], v[1], v[2]);
}

void HostDynamicsWorld::removeBody(int32_t body) noexcept {
    if (World* w = worldOf(worldId)) w->removeBody(rawId(body));
    forgetKernelField(worldId, rawId(body));
}

bool HostDynamicsWorld::hasBody(int32_t body) noexcept {
    World* w = worldOf(worldId);
    return w && w->hasBody(rawId(body));
}

void HostDynamicsWorld::maxSpeedSet(double speed) noexcept {
    if (World* w = worldOf(worldId)) w->setMaxSpeed(static_cast<float>(speed));
}

void HostDynamicsWorld::contactHertzSet(double hertz) noexcept {
    if (World* w = worldOf(worldId)) w->setContactHertz(static_cast<float>(hertz));
}

void HostDynamicsWorld::hitSpeedSet(double speed) noexcept {
    if (World* w = worldOf(worldId)) w->setHitSpeed(static_cast<float>(speed));
}

void HostDynamicsWorld::setWorkers(ev::Value n) noexcept {
    World* w = worldOf(worldId);
    if (!w) return;
    if (ev::isUndefined(n) || ev::isNull(n)) {
        w->setWorkers(0);
        return;
    }
    if (ev::isString(n)) {
        if (ev::toUtf8(n) == "auto") {
            w->setWorkers(0);
            return;
        }
    }
    const double d = ev::toDouble(n);
    w->setWorkers(std::isfinite(d) ? static_cast<int32_t>(d) : 0);
}

void HostDynamicsWorld::step(double dt, double substeps) noexcept {
    if (World* w = worldOf(worldId)) {
        const float stepDt = (!std::isfinite(dt) || dt <= 0.0) ? (1.0f / 60.0f) : static_cast<float>(dt);
        const int stepSub = (!std::isfinite(substeps) || substeps < 1.0) ? 4 : satCast<int>(substeps);
        w->step(stepDt, stepSub);
        sayWarnings(worldId, *w);
    }
}

void HostDynamicsWorld::stepAsync(double dt, double substeps) noexcept {
    if (World* w = worldOf(worldId)) {
        const float stepDt = (!std::isfinite(dt) || dt <= 0.0) ? (1.0f / 60.0f) : static_cast<float>(dt);
        const int stepSub = (!std::isfinite(substeps) || substeps < 1.0) ? 4 : satCast<int>(substeps);
        w->stepAsync(stepDt, stepSub);
    }
}

void HostDynamicsWorld::join() noexcept { (void)worldOf(worldId); }

bool HostDynamicsWorld::steppingGet() noexcept {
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

static void wrongPose(const char* what) {
    ev::throwTypeError(std::string("bro.dynamics: ") + what + ": a pose is [x, y, z, qx, qy, qz, qw]");
}

static bro::dynamics::PoseD readPose(ev::Value poseVal, const char* what) {
    if (!ev::isObject(poseVal)) wrongPose(what);
    ev::Persistent vp(poseVal);
    const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(vp.get(), "length"))));
    if (len < 7) wrongPose(what);
    bro::dynamics::PoseD p;
    for (int i = 0; i < 3; ++i) p.p[i] = ev::toDouble(ev::getElement(vp.get(), i));
    for (int i = 0; i < 4; ++i) p.q[i] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 3 + i)));
    return p;
}

void HostDynamicsWorld::setPose(int32_t body, ev::Value poseVal) {
    World* w = worldOf(worldId);
    if (w) w->setPoseD(rawId(body), readPose(poseVal, "setPose"));
}

ev::Value HostDynamicsWorld::overlaps(int32_t body, std::optional<ev::Value> poseVal, std::optional<ev::Value> options) {
    ev::Persistent at(poseVal.value_or(ev::undefined())), o(options.value_or(ev::undefined()));
    ev::ArrayBuilder out;
    World* w = worldOf(worldId);
    if (!w) return out.build();
    if (body < 0 || !w->hasBody(rawId(body))) ev::throwRangeError("bro.dynamics: overlaps: there is no such body");
    const bool here = ev::isUndefined(at.get()) || ev::isNull(at.get());
    const bro::dynamics::PoseD pose = here ? w->poseD(rawId(body)) : readPose(at.get(), "overlaps");
    double gap = -0.01, mask = -1;
    if (!ev::isUndefined(o.get()) && !ev::isNull(o.get())) {
        if (!ev::isObject(o.get())) ev::throwTypeError("bro.dynamics: overlaps: { gap, mask }");
        gap = readNumProp(o.get(), "gap", gap);
        mask = readNumProp(o.get(), "mask", mask);
    }
    if (!std::isfinite(gap)) ev::throwRangeError("bro.dynamics: overlaps: gap is in m");
    std::vector<std::uint32_t> met;
    if (!w->overlaps(rawId(body), pose, gap, static_cast<std::uint32_t>(static_cast<std::int64_t>(mask)), met))
        ev::throwTypeError("bro.dynamics: overlaps: the body is a mesh or a height field, which only others can be asked about");
    for (const std::uint32_t b : met) out.push(b == bro::dynamics::kWorld ? -1.0 : static_cast<double>(b));
    return out.build();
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

// What pushes a body, and where: at its centre of mass when that is left out.
static void readPush(World* w, int32_t body, const char* what, ev::Value push, std::optional<ev::Value> at, float out[3], double where[3]) {
    ev::Persistent pushP(push), atP(at.value_or(ev::undefined()));
    if (!readVec3(pushP.get(), out)) ev::throwTypeError(std::string("bro.dynamics: ") + what + ": what it pushes with is [x, y, z]");
    if (ev::isUndefined(atP.get()) || ev::isNull(atP.get())) {
        if (w) w->centerD(rawId(body), where);
    } else if (!readVec3d(atP.get(), where)) {
        ev::throwTypeError(std::string("bro.dynamics: ") + what + ": where it pushes is [x, y, z], or left out for the body's centre");
    }
}

void HostDynamicsWorld::applyImpulse(int32_t body, ev::Value impulse, std::optional<ev::Value> at) {
    World* w = worldOf(worldId);
    float imp[3] = {0, 0, 0};
    double pt[3] = {0, 0, 0};
    readPush(w, body, "applyImpulse", impulse, at, imp, pt);
    if (w) w->applyImpulseD(rawId(body), imp, pt);
}

void HostDynamicsWorld::applyForce(int32_t body, ev::Value force, std::optional<ev::Value> at) {
    World* w = worldOf(worldId);
    float f[3] = {0, 0, 0};
    double pt[3] = {0, 0, 0};
    readPush(w, body, "applyForce", force, at, f, pt);
    if (w) w->applyForceD(rawId(body), f, pt);
}

void HostDynamicsWorld::applyTorque(int32_t body, ev::Value torque) {
    float t[3] = {0, 0, 0};
    readVec3(torque, t);
    if (World* w = worldOf(worldId)) w->applyTorque(rawId(body), t);
}

double HostDynamicsWorld::mass(int32_t body) noexcept {
    World* w = worldOf(worldId);
    return w ? w->mass(rawId(body)) : 0.0;
}

void HostDynamicsWorld::moveTo(int32_t body, ev::Value poseVal, std::optional<double> dt) {
    World* w = worldOf(worldId);
    if (!w) return;
    ev::Persistent pv(poseVal);
    bro::dynamics::PoseD p;
    if (ev::isTypedArray(pv.get())) {
        const auto info = ev::typedArrayInfo(pv.get());
        if (!info.data || info.elementCount < 7) wrongPose("moveTo");
        if (info.elementKind == ev::elements::Float64) {
            const auto* src = reinterpret_cast<const double*>(info.data);
            for (int i = 0; i < 3; ++i) p.p[i] = src[i];
            for (int i = 0; i < 4; ++i) p.q[i] = static_cast<float>(src[3 + i]);
        } else if (info.elementKind == ev::elements::Float32) {
            const auto* src = reinterpret_cast<const float*>(info.data);
            for (int i = 0; i < 3; ++i) p.p[i] = src[i];
            for (int i = 0; i < 4; ++i) p.q[i] = src[3 + i];
        } else {
            wrongPose("moveTo");
        }
    } else if (ev::isObject(pv.get())) {
        const double len = ev::toDouble(ev::getProperty(pv.get(), "length"));
        if (!(len >= 7.0)) wrongPose("moveTo");
        for (int i = 0; i < 3; ++i) p.p[i] = ev::toDouble(ev::getElement(pv.get(), i));
        for (int i = 0; i < 4; ++i) p.q[i] = static_cast<float>(ev::toDouble(ev::getElement(pv.get(), 3 + i)));
    } else {
        wrongPose("moveTo");
    }
    w->moveToD(rawId(body), p, static_cast<float>(dt.value_or(1.0 / 60.0)));
}

void HostDynamicsWorld::wake(int32_t body) noexcept {
    if (World* w = worldOf(worldId)) w->wake(rawId(body));
}

void HostDynamicsWorld::setFilter(int32_t body, double layers, double mask) noexcept {
    if (World* w = worldOf(worldId)) {
        w->setFilter(rawId(body), jsToUint32(layers), jsToUint32(mask));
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

ev::Value HostDynamicsWorld::countsGet() {
    bro::dynamics::Counts c{};
    if (World* w = worldOf(worldId)) c = w->counts();
    ev::ObjectBuilder o;
    o.set("bodies", static_cast<double>(c.bodies));
    o.set("joints", static_cast<double>(c.joints));
    o.set("awake", static_cast<double>(c.awake));
    o.set("workers", static_cast<double>(c.workers));
    o.set("stepMs", static_cast<double>(c.stepMs));
    o.set("beforeMs", static_cast<double>(c.beforeMs));
    o.set("solveMs", static_cast<double>(c.solveMs));
    o.set("afterMs", static_cast<double>(c.afterMs));
    o.set("thinMs", c.thinMs);
    o.set("publishMs", static_cast<double>(c.publishMs));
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
    dynamics_detail::releaseKernelFields();
    dynamics_detail::releaseVoxelColliders();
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
    dynamics_detail::installDynamicsThinClass();

    using W = dynamics_detail::HostDynamicsWorld;
    ev::Value worldCtor = ev::bindClass<W>(false)
        .ctor<std::optional<ev::Value>>()
        .readonlyField<&W::worldId>("_id")
        .method<&W::destroy>("destroy")
        .method<&W::setGravity>("setGravity")
        .method<&W::setWater>("setWater")
        .method<&W::waterHeight>("waterHeight")
        .method<&W::waterHeights>("waterHeights")
        .method<&W::waterMesh>("waterMesh")
        .method<&W::waterIn>("waterIn")
        .method<&W::setWaterIn>("setWaterIn")
        .method<&W::setSkin>("setSkin")
        .method<&W::addBox>("addBox")
        .method<&W::addSphere>("addSphere")
        .method<&W::addCapsule>("addCapsule")
        .method<&W::addHull>("addHull")
        .method<&W::addCylinder>("addCylinder")
        .method<&W::addMesh>("addMesh")
        .method<&W::addCompound>("addCompound")
        .method<&W::addHeightField>("addHeightField")
        .method<&W::addThin>("addThin")
        .method<&W::cordTubes>("cordTubes")
        .prop<&W::thinRateGet, &W::thinRateSet>("thinRate")
        .method<&W::removeBody>("removeBody")
        .method<&W::hasBody>("hasBody")
        .prop<&W::maxSpeedGet, &W::maxSpeedSet>("maxSpeed")
        .prop<&W::hitSpeedGet, &W::hitSpeedSet>("hitSpeed")
        .prop<&W::contactHertzGet, &W::contactHertzSet>("contactHertz")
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
        .method<&W::poseD>("poseD")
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
        .method<&W::contacts>("contacts")
        .method<&W::warnings>("warnings")
        .method<&W::showContacts>("showContacts")
        .method<&W::raycast>("raycast")
        .method<&W::overlaps>("overlaps")
        .method<&W::raycastBatch>("raycastBatch")
        .method<&W::moveCapsule>("moveCapsule")
        .method<&W::collideCapsule>("collideCapsule")
        .method<&W::addKernelField>("addKernelField")
        .method<&W::updateKernelField>("updateKernelField")
        .method<&W::sampleField>("sampleField")
        .method<&W::sampleFieldNormal>("sampleFieldNormal")
        .method<&W::sampleFieldBatch>("sampleFieldBatch")
        .method<&W::addInstanceTable>("addInstanceTable")
        .method<&W::updateInstanceTable>("updateInstanceTable")
        .method<&W::setInstanceActive>("setInstanceActive")
        .method<&W::syncInstances>("syncInstances")
        .method<&W::syncColliders>("syncColliders")
        .method<&W::applyImpulsesBatch>("applyImpulsesBatch")
        .method<&W::syncVoxelWorld>("syncVoxelWorld")
        .method<&W::removeVoxelWorld>("removeVoxelWorld")
        .method<&W::syncGaussianSplat>("syncGaussianSplat")
        .method<&W::removeGaussianSplat>("removeGaussianSplat")
        .method<&W::syncToTable>("syncToTable")
        .method<&W::syncFromTable>("syncFromTable")
        .method<&W::scrubTimeline>("scrubTimeline")
        .method<&W::updateHeightField>("updateHeightField")
        .prop<&W::snapshotStatsGet>("snapshotStats")
        .method<&W::poseSnapshot>("poseSnapshot")
        .method<&W::raycastSnapshot>("raycastSnapshot")
        .method<&W::raycastBatchSnapshot>("raycastBatchSnapshot")
        .method<&W::queryInstanceTable>("queryInstanceTable")
        .method<&W::awakeInstanceOverlaps>("awakeInstanceOverlaps")
        .method<&W::harvestDebris>("harvestDebris")
        .method<&W::setFrame>("setFrame")
        .method<&W::addGravityZone>("addGravityZone")
        .method<&W::updateGravityZone>("updateGravityZone")
        .method<&W::removeGravityZone>("removeGravityZone")
        .method<&W::sampleGravity>("sampleGravity")
        .method<&W::transferBody>("transferBody")
        .prop<&W::countsGet>("counts")
        .method<&W::addStructure>("addStructure")
        .install()
        .constructor();

    ev::setProperty(dynP.get(), "World", worldCtor);
    dynamics_detail::installFrameClass(dynP.get());
    ev::bindNamespace(dynP.get(), "bro.dynamics")
        .fn<&createWorldFn>("createWorld")
        .fn<&dynamics_detail::planStructureFn>("planStructure");
}

}  // namespace bro::bronze_host
