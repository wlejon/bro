// native_scene_env.cpp — SceneGraph post-processing, environment, effects,
// raycasting, inspection, ready events, and capture helpers.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"
#include "scene/debug_views.h"
#include "scene/vulkan/frame/scene_inspect_record.h"
#include "engine/scene_audio_sync.h"
#include "util/asset_path.h"
#include <bromesh/analysis/raycast.h>
#include <bromesh/analysis/bvh.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {
namespace {

struct PickFrame {
    bromath::Vec3 bx, by, bz, bt;
    bromath::Vec3 r0, r1, r2;
    bool ok = false;

    bromath::Vec3 pointToWorld(const bromath::Vec3& v) const {
        return bx * v.x + by * v.y + bz * v.z + bt;
    }
    bromath::Vec3 dirToLocal(const bromath::Vec3& v) const {
        return {bromath::vdot(v, r0), bromath::vdot(v, r1), bromath::vdot(v, r2)};
    }
    bromath::Vec3 pointToLocal(const bromath::Vec3& v) const {
        bromath::Vec3 d = v - bt;
        return {bromath::vdot(d, r0), bromath::vdot(d, r1), bromath::vdot(d, r2)};
    }
    bromath::Vec3 normalToWorld(const bromath::Vec3& n) const {
        return r0 * n.x + r1 * n.y + r2 * n.z;
    }
};

PickFrame pickFrameOf(const bromath::Mat4& m) {
    PickFrame f;
    const float* a = m.data;
    f.bx = {a[0], a[1], a[2]};
    f.by = {a[4], a[5], a[6]};
    f.bz = {a[8], a[9], a[10]};
    f.bt = {a[12], a[13], a[14]};

    float det = bromath::vdot(f.bx, bromath::vcross(f.by, f.bz));
    if (std::abs(det) < 1e-12f) {
        f.ok = false;
        return f;
    }
    float inv = 1.0f / det;
    f.r0 = bromath::vcross(f.by, f.bz) * inv;
    f.r1 = bromath::vcross(f.bz, f.bx) * inv;
    f.r2 = bromath::vcross(f.bx, f.by) * inv;
    f.ok = true;
    return f;
}

bool slabHit(const bromath::AABB3& b, const bromath::Vec3& ro,
             const bromath::Vec3& rd, float& tNearOut) {
    float tmin = -1e30f;
    float tmax = 1e30f;
    const float bmin[3] = {b.min.x, b.min.y, b.min.z};
    const float bmax[3] = {b.max.x, b.max.y, b.max.z};
    const float roA[3] = {ro.x, ro.y, ro.z};
    const float rdA[3] = {rd.x, rd.y, rd.z};

    for (int i = 0; i < 3; ++i) {
        if (std::abs(rdA[i]) < 1e-12f) {
            if (roA[i] < bmin[i] || roA[i] > bmax[i]) return false;
        } else {
            float inv = 1.0f / rdA[i];
            float t1 = (bmin[i] - roA[i]) * inv;
            float t2 = (bmax[i] - roA[i]) * inv;
            if (t1 > t2) std::swap(t1, t2);
            tmin = std::max(tmin, t1);
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    if (tmax < 0.0f) return false;
    tNearOut = tmin > 0.0f ? tmin : 0.0f;
    return true;
}

std::vector<std::string> ownObjectKeys(Value objIn) {
    std::vector<std::string> keys;
    ev::Persistent obj(objIn);
    ev::Persistent objCtor(ev::globalValue("Object").value);
    if (!ev::isObject(objCtor.get())) return keys;
    ev::Persistent keysFn(ev::getProperty(objCtor.get(), "keys"));
    if (!ev::isFunction(keysFn.get())) return keys;
    Value arg = obj.get();
    ev::CallResult r = ev::call(keysFn.get(), objCtor.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) return keys;
    ev::Persistent arr(r.value);
    Value lenVal = ev::getProperty(arr.get(), "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenVal) || !lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) return keys;
    keys.reserve(len);
    for (uint32_t k = 0; k < len; ++k) {
        keys.push_back(ev::toUtf8(ev::getElement(arr.get(), k)));
    }
    return keys;
}

constexpr const char* kInspectStatNames[] = {
    "width", "height", "compared", "same", "rose", "sank", "appeared", "vanished",
    "newView", "sky", "normalDeg", "normalMoved", "luma", "lumaMoved", "skyLuma",
    "turnDeg", "rollDeg", "travel", "medianDist", "nearDist", "lumaSpread"
};
constexpr size_t kInspectBaseCount = std::size(kInspectStatNames);
constexpr size_t kInspectStatStride = kInspectBaseCount + 12;

Value buildInspectStats(const std::vector<double>& s, size_t at) {
    ev::ObjectBuilder out;
    for (size_t i = 0; i < kInspectBaseCount; ++i) {
        if (i == 2) out.set(kInspectStatNames[i], ev::fromBool(s[at + i] != 0.0));
        else out.set(kInspectStatNames[i], ev::fromDouble(s[at + i]));
    }
    ev::ArrayBuilder bands;
    for (size_t i = at + kInspectBaseCount; i + 2 < at + kInspectStatStride; i += 3) {
        ev::ObjectBuilder band;
        band.set("moved", ev::fromDouble(s[i]));
        band.set("normalMoved", ev::fromDouble(s[i + 1]));
        band.set("lumaMoved", ev::fromDouble(s[i + 2]));
        bands.push(band.get());
    }
    out.set("bands", bands.get());
    return out.get();
}

int inspectImageKindOf(Value opts) {
    if (!ev::isObject(opts)) return 0;
    Value imgV = ev::getProperty(opts, "image");
    if (!ev::isString(imgV)) return 0;
    std::string img = ev::toUtf8(imgV);
    if (img == "change") return 1;
    if (img == "normals") return 2;
    return 0;
}

// ---- 'ready' event listener watch -------------------------------------------

struct ReadyWatch {
    ev::Realm* realm = nullptr;
    scene::SceneGraph* graphKey = nullptr;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    std::vector<ev::Persistent> listeners;
    int wasCount = -1;
    bool watching = false;
    ev::Persistent tickFn;
};

std::unordered_map<scene::SceneGraph*, std::shared_ptr<ReadyWatch>>* readyWatches() {
    thread_local auto* map = new std::unordered_map<scene::SceneGraph*, std::shared_ptr<ReadyWatch>>();
    return map;
}

void dropRealmReadyWatches(ev::Realm* realm) {
    auto* map = readyWatches();
    for (auto it = map->begin(); it != map->end();) {
        if (it->second->realm == realm) {
            it->second->listeners.clear();
            it->second->watching = false;
            it = map->erase(it);
        } else {
            ++it;
        }
    }
}

void scheduleReadyTick(const std::shared_ptr<ReadyWatch>& w) {
    ev::GlobalValue raf = ev::globalValue("requestAnimationFrame");
    if (!raf.found || !ev::isFunction(raf.value)) return;
    ev::Persistent rafFn(raf.value);
    if (!ev::isFunction(w->tickFn.get())) {
        std::weak_ptr<ReadyWatch> weakW = w;
        w->tickFn.set(ev::makeFunction([weakW](Value, std::span<const Value>) -> Value {
            auto watch = weakW.lock();
            if (!watch) return ev::undefined();
            auto tok = watch->token.lock();
            if (!tok || !tok->graph || watch->listeners.empty()) {
                watch->watching = false;
                readyWatches()->erase(watch->graphKey);
                return ev::undefined();
            }
            std::vector<std::string> pending;
            tok->graph->renderer().pendingWork(pending);
            int nowCount = static_cast<int>(pending.size());
            if (nowCount == 0 && watch->wasCount != 0) {
                ev::ObjectBuilder evt;
                evt.set("type", ev::fromUtf8("ready"));
                evt.set("pending", makeEmptyArray());
                const ev::Persistent evtP(evt.get());
                std::vector<ev::Persistent> copy = watch->listeners;
                for (const auto& l : copy) {
                    if (ev::isFunction(l.get())) {
                        const Value arg = evtP.get();
                        ev::call(l.get(), ev::undefined(), std::span<const Value>(&arg, 1));
                    }
                }
            }
            watch->wasCount = nowCount;
            if (!watch->listeners.empty() && watch->token.lock()) {
                scheduleReadyTick(watch);
            } else {
                watch->watching = false;
                readyWatches()->erase(watch->graphKey);
            }
            return ev::undefined();
        }, 0));
    }
    const Value arg = w->tickFn.get();
    ev::call(rafFn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
}

Value sgAddEventListener(Value self, std::span<const Value> a) {
    if (a.size() < 2 || !ev::isFunction(a[1])) return ev::undefined();
    const ev::Persistent selfP(self);
    const ev::Persistent listenerP(a[1]);
    std::string type = ev::toUtf8(a[0]);
    if (type != "ready") return ev::undefined();

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    auto tok = g->livenessToken();
    if (!tok) return ev::undefined();

    static std::once_flag s_hookOnce;
    std::call_once(s_hookOnce, [] { ev::addRealmDestroyHook(&dropRealmReadyWatches); });

    auto* map = readyWatches();
    auto& w = (*map)[g];
    if (!w) {
        w = std::make_shared<ReadyWatch>();
        w->realm = ev::currentRealm();
        w->graphKey = g;
        w->token = std::move(tok);
    }
    const uint64_t bits = ev::toBits(listenerP.get());
    for (const auto& existing : w->listeners) {
        if (ev::toBits(existing.get()) == bits) return ev::undefined();
    }
    w->listeners.push_back(listenerP);
    if (!w->watching) {
        w->watching = true;
        scheduleReadyTick(w);
    }
    return ev::undefined();
}

Value sgRemoveEventListener(Value self, std::span<const Value> a) {
    if (a.size() < 2) return ev::undefined();
    const ev::Persistent selfP(self);
    const ev::Persistent listenerP(a[1]);
    if (ev::toUtf8(a[0]) != "ready") return ev::undefined();

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    auto* map = readyWatches();
    auto it = map->find(g);
    if (it == map->end()) return ev::undefined();

    const uint64_t bits = ev::toBits(listenerP.get());
    auto& ls = it->second->listeners;
    for (size_t i = 0; i < ls.size(); ++i) {
        if (ev::toBits(ls[i].get()) == bits) {
            ls.erase(ls.begin() + static_cast<ptrdiff_t>(i));
            break;
        }
    }
    return ev::undefined();
}

// ---- Post-processing & rendering setters -----------------------------------

bool readFloatOpt(Value opts, const char* key, float& dst) {
    Value v = ev::getProperty(opts, key);
    if (ev::isUndefined(v)) return false;
    dst = static_cast<float>(ev::toDouble(v));
    return true;
}

Value sgSetTiltShift(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float blur = 1.0f, focus = 0.5f, range = 0.2f;
    bool enabled = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        enabled |= readFloatOpt(opts.get(), "blur", blur);
        enabled |= readFloatOpt(opts.get(), "focus", focus);
        enabled |= readFloatOpt(opts.get(), "range", range);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setTiltShift(enabled, focus, range, 0.1f, blur, 1.0f, 1.0f);
    return ev::undefined();
}

Value sgSetBloom(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float thresh = 1.0f, inten = 1.0f, radius = 1.0f;
    bool enabled = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        enabled |= readFloatOpt(opts.get(), "threshold", thresh);
        enabled |= readFloatOpt(opts.get(), "intensity", inten);
        enabled |= readFloatOpt(opts.get(), "radius", radius);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setBloom(enabled, thresh, inten, radius);
    return ev::undefined();
}

Value sgSetSSAO(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float radius = 0.5f, bias = 0.025f, inten = 1.0f;
    bool enabled = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        enabled |= readFloatOpt(opts.get(), "radius", radius);
        enabled |= readFloatOpt(opts.get(), "bias", bias);
        enabled |= readFloatOpt(opts.get(), "intensity", inten);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setSSAO(enabled, radius, inten, bias);
    return ev::undefined();
}

// setBounce({intensity, voxel}): the bounce light; no argument or
// `false` turns it off.
Value sgSetBounce(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    float intensity = 0.0f, voxel = g->bounceVoxel();
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        intensity = 1.0f;
        readFloatOpt(opts.get(), "intensity", intensity);
        readFloatOpt(opts.get(), "voxel", voxel);
    }
    g->setBounce(intensity, voxel);
    return ev::undefined();
}

Value sgSetSSR(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    if (a.empty() || !ev::isObject(a[0])) {
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setSSR(false, 30.0f, 48, 0.3f, 1.0f, 0.1f);
        return ev::undefined();
    }
    const ev::Persistent opts(a[0]);
    Value enV = ev::getProperty(opts.get(), "enabled");
    if (!ev::isUndefined(enV) && !ev::toBool(enV)) {
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setSSR(false, 30.0f, 48, 0.3f, 1.0f, 0.1f);
        return ev::undefined();
    }
    float maxDist = 30.0f, thickness = 0.3f, intensity = 1.0f, edgeFade = 0.1f;
    int32_t steps = 48;
    Value stepsV = ev::getProperty(opts.get(), "steps");
    if (ev::isUndefined(stepsV)) stepsV = ev::getProperty(opts.get(), "stepCount");
    if (!ev::isUndefined(stepsV)) steps = satCast<int32_t>(ev::toDouble(stepsV));
    readFloatOpt(opts.get(), "maxDistance", maxDist);
    readFloatOpt(opts.get(), "thickness", thickness);
    readFloatOpt(opts.get(), "intensity", intensity);
    readFloatOpt(opts.get(), "edgeFade", edgeFade);
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setSSR(true, maxDist, steps, thickness, intensity, edgeFade);
    return ev::undefined();
}

Value sgSetDepthOfField(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float focus = 10.0f, range = 5.0f, maxBlur = 1.0f;
    bool enabled = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        enabled |= readFloatOpt(opts.get(), "focusDistance", focus);
        enabled |= readFloatOpt(opts.get(), "focalLength", range);
        enabled |= readFloatOpt(opts.get(), "maxBlur", maxBlur);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setDepthOfField(enabled, focus, range, maxBlur);
    return ev::undefined();
}

Value sgSetColorLUT(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0]) || !ev::isObject(a[0])) {
        auto* g = unwrapSceneGraph(selfP.get());
        if (!g) return ev::fromBool(false);
        g->clearColorLUT();
        return ev::fromBool(true);
    }
    const ev::Persistent opts(a[0]);
    std::string path;
    Value pV = ev::getProperty(opts.get(), "path");
    if (!ev::isUndefined(pV) && !ev::isNull(pV) && ev::toBool(pV)) path = ev::toUtf8(pV);
    else {
        Value tV = ev::getProperty(opts.get(), "texture");
        if (!ev::isUndefined(tV) && !ev::isNull(tV) && ev::toBool(tV)) path = ev::toUtf8(tV);
    }
    Value sV = ev::getProperty(opts.get(), "size");
    int32_t size = !ev::isUndefined(sV) ? satCast<int32_t>(ev::toDouble(sV)) : 0;
    Value aV = ev::getProperty(opts.get(), "amount");
    if (ev::isUndefined(aV)) aV = ev::getProperty(opts.get(), "intensity");
    float amount = !ev::isUndefined(aV) ? static_cast<float>(ev::toDouble(aV)) : 1.0f;

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::fromBool(false);
    if (!path.empty()) return ev::fromBool(g->loadColorLUT(readableAssetPath(path), size, amount));
    g->clearColorLUT();
    return ev::fromBool(true);
}

Value sgSetEnvironment(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0])) {
        if (auto* g = unwrapSceneGraph(selfP.get())) g->clearEnvironment();
        return ev::fromBool(true);
    }
    if (!ev::isObject(a[0])) return ev::fromBool(false);
    const ev::Persistent opts(a[0]);

    bool panoGiven = false;
    std::string pano;
    Value panoV = ev::getProperty(opts.get(), "panorama");
    if (ev::isUndefined(panoV)) panoV = ev::getProperty(opts.get(), "hdr");
    if (!ev::isUndefined(panoV)) {
        panoGiven = true;
        pano = ev::toUtf8(panoV);
    }
    bool intenGiven = false;
    float inten = 1.0f;
    Value intenV = ev::getProperty(opts.get(), "intensity");
    if (!ev::isUndefined(intenV)) { intenGiven = true; inten = static_cast<float>(ev::toDouble(intenV)); }

    bool rotGiven = false;
    float rot = 0.0f;
    Value rotV = ev::getProperty(opts.get(), "rotation");
    if (!ev::isUndefined(rotV)) { rotGiven = true; rot = static_cast<float>(ev::toDouble(rotV)); }

    bool bgGiven = false;
    bool bg = false;
    Value bgV = ev::getProperty(opts.get(), "background");
    if (!ev::isUndefined(bgV)) { bgGiven = true; bg = ev::toBool(bgV); }

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::fromBool(false);
    bool loaded = true;
    if (panoGiven) {
        if (!pano.empty()) loaded = g->loadEnvironment(readableAssetPath(pano));
        else g->clearEnvironment();
    }
    if (intenGiven) g->setEnvironmentIntensity(inten);
    if (rotGiven) g->setEnvironmentRotation(rot);
    if (bgGiven) g->renderer().setEnvironmentBackground(bg);
    return ev::fromBool(loaded);
}

Value sgCullStats(Value self, std::span<const Value>) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::null();
    const auto& s = g->cullStats();
    int rendered = s.meshDrawn + s.instancedDrawn + s.splatDrawn + s.particlesDrawn + s.billboardsDrawn + s.decalsDrawn;
    int culled = s.meshCulled + s.instancedCulled + s.splatCulled + s.particlesCulled + s.billboardsCulled + s.decalsCulled;
    ev::ObjectBuilder j;
    j.set("totalNodes", rendered + culled);
    j.set("renderedNodes", rendered);
    j.set("culledNodes", culled);
    j.set("meshDrawn", s.meshDrawn);
    j.set("meshCulled", s.meshCulled);
    j.set("instancedDrawn", s.instancedDrawn);
    j.set("instancedCulled", s.instancedCulled);
    j.set("splatDrawn", s.splatDrawn);
    j.set("splatCulled", s.splatCulled);
    j.set("particlesDrawn", s.particlesDrawn);
    j.set("particlesCulled", s.particlesCulled);
    j.set("billboardsDrawn", s.billboardsDrawn);
    j.set("billboardsCulled", s.billboardsCulled);
    j.set("decalsDrawn", s.decalsDrawn);
    j.set("decalsCulled", s.decalsCulled);
    j.set("pipelineSkips", s.pipelineSkips);
    j.set("shadowDrawn", s.shadowDrawn);
    j.set("shadowCulled", s.shadowCulled);
    j.set("shadowPagesNeeded", s.shadowPagesNeeded);
    j.set("shadowPagesResident", s.shadowPagesResident);
    j.set("shadowPagesDrawn", s.shadowPagesDrawn);
    j.set("shadowPagesDynamic", s.shadowPagesDynamic);
    j.set("shadowPagesWanted", s.shadowPagesWanted);
    j.set("shadowPagesEvicted", s.shadowPagesEvicted);
    j.set("shadowPagesBuilding", s.shadowPagesBuilding);
    j.set("shadowViews", s.shadowViews);
    j.set("shadowOverlaysDropped", s.shadowOverlaysDropped);
    j.set("shadowFootprintBias", s.shadowFootprintBias);
    {
        ev::ArrayBuilder moving;
        for (uint32_t id : s.shadowMoving) {
            const auto* n = g->findById(id);
            moving.push(ev::fromUtf8(n ? n->name() : std::string{}));
        }
        j.set("shadowMoving", moving.get());
        ev::ArrayBuilder redrawn;
        for (uint32_t id : s.shadowRedrawn) {
            const auto* n = g->findById(id);
            redrawn.push(ev::fromUtf8(n ? n->name() : std::string{}));
        }
        j.set("shadowRedrawn", redrawn.get());
    }
    j.set("worldBudgetMs", s.worldBudgetMs);
    j.set("worldSpentMs", s.worldSpentMs);
    j.set("worldJobs", s.worldJobs);
    j.set("worldQueued", s.worldQueued);
    j.set("worldWorstError", s.worldWorstError);
    {
        ev::ObjectBuilder kindMs;
        for (const auto& [name, ms] : s.worldKindMs) {
            kindMs.set(name, ev::fromDouble(ms));
        }
        j.set("worldKindMs", kindMs.get());
    }
    j.set("exposureEv", s.exposureEv);
    j.set("meteredEv", s.meteredEv);
    j.set("exposureScale", s.exposureScale);
    return j.get();
}

Value sgReloadShaders(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    std::vector<std::pair<std::string, std::string>> sources;
    if (!a.empty() && !ev::isUndefined(a[0])) {
        if (ev::isNull(a[0]) || !ev::isObject(a[0])) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.reloadShaders: sources is an object of { name: source }");
        }
        const ev::Persistent srcObj(a[0]);
        for (const std::string& k : ownObjectKeys(srcObj.get())) {
            Value v = ev::getProperty(srcObj.get(), k);
            if (ev::isString(v)) sources.emplace_back(k, ev::toUtf8(v));
        }
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) {
        g->reloadShaders(sources);
    }
    return selfP.get();
}

Value sgProbe(Value self, std::span<const Value> a) {
    if (a.size() < 2 || !ev::isNumber(a[0]) || !ev::isNumber(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.probe: (x, y) pixel coordinates are required");
    }
    int32_t x = satCast<int32_t>(ev::toDouble(a[0]));
    int32_t y = satCast<int32_t>(ev::toDouble(a[1]));
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::createObject();

    const auto results = g->probe(x, y);
    ev::ObjectBuilder out;
    ev::ObjectBuilder nodesObj;
    std::unordered_set<std::string> topKeys;

    auto makeProbeVal = [](const scene::SceneProbeValue& pv) -> Value {
        if (pv.components <= 1) return ev::fromDouble(pv.values[0]);
        ev::ArrayBuilder ab;
        for (int c = 0; c < pv.components; ++c) ab.push(ev::fromDouble(pv.values[c]));
        return ab.get();
    };

    for (const auto& r : results) {
        ev::ObjectBuilder nodeObj;
        for (const auto& pv : r.values) {
            ev::Persistent valP(makeProbeVal(pv));
            nodeObj.set(pv.name, valP.get());
            out.set(pv.name, valP.get());
            topKeys.insert(pv.name);
        }
        const ev::Persistent nodeObjP(nodeObj.get());
        nodesObj.set(r.nodeName, nodeObjP.get());
        if (!topKeys.contains(r.nodeName)) {
            out.set(r.nodeName, nodeObjP.get());
            topKeys.insert(r.nodeName);
        }
    }
    out.set("nodes", nodesObj.get());
    return out.get();
}

// scene.profileShaders({frames}): each custom mesh's fragment stage timed by
// source function over `frames` frames, dearest node first.
Value sgProfileShaders(Value self, std::span<const Value> a) {
    int frames = 1;
    if (!a.empty() && ev::isObject(a[0])) {
        const Value f = ev::getProperty(a[0], "frames");
        if (ev::isNumber(f)) frames = std::clamp(satCast<int32_t>(ev::toDouble(f)), 1, 1000);
    }
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::makeArray(0);
    auto results = g->profileShaders(frames);
    ev::ArrayBuilder nodes;
    for (auto& r : results) {
        if (r.functions.empty()) continue;
        const double stage = r.functions.front().cycles;
        std::vector<scene::SceneProfileFunction> fns = r.functions;
        std::sort(fns.begin(), fns.end(), [](const auto& x, const auto& y) {
            return x.cycles - x.childCycles > y.cycles - y.childCycles;
        });
        ev::ArrayBuilder fa;
        for (const auto& f : fns) {
            const double selfCycles = std::max(0.0, f.cycles - f.childCycles);
            ev::ObjectBuilder fo;
            fo.set("name", f.name);
            fo.set("self", selfCycles);
            fo.set("total", f.cycles);
            fo.set("visits", f.visits);
            fo.set("selfShare", stage > 0.0 ? selfCycles / stage : 0.0);
            fo.set("totalShare", stage > 0.0 ? f.cycles / stage : 0.0);
            const ev::Persistent fp(fo.get());
            fa.push(fp.get());
        }
        ev::ObjectBuilder no;
        no.set("name", r.nodeName);
        no.set("id", static_cast<double>(r.nodeId));
        no.set("draws", static_cast<double>(r.draws));
        no.set("stage", r.functions.front().name);
        no.set("cycles", stage);
        no.set("invocations", r.functions.front().visits);
        const ev::Persistent fap(fa.get());
        no.set("functions", fap.get());
        const ev::Persistent np(no.get());
        nodes.push(np.get());
    }
    return nodes.get();
}

Value sgRaycast(Value self, std::span<const Value> a) {
    if (a.empty() || ev::isUndefined(a[0])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycast: origin is required");
    }
    if (a.size() < 2 || ev::isUndefined(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycast: direction is required");
    }
    const ev::Persistent selfP(self);
    const ev::Persistent origP(a[0]);
    const ev::Persistent dirP(a[1]);
    bool hasMax = a.size() >= 3 && !ev::isUndefined(a[2]);
    double maxDist = hasMax ? ev::toDouble(a[2]) : 0.0;

    std::vector<double> originV, dirV;
    if (!readSceneDoubles(origP.get(), originV) || originV.size() < 3 ||
        !readSceneDoubles(dirP.get(), dirV) || dirV.size() < 3) {
        return ev::null();
    }

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    bromath::Vec3 o{static_cast<float>(originV[0]), static_cast<float>(originV[1]), static_cast<float>(originV[2])};
    bromath::Vec3 d{static_cast<float>(dirV[0]), static_cast<float>(dirV[1]), static_cast<float>(dirV[2])};
    d = bromath::vnorm(d);
    if (bromath::vlen2(d) < 1e-12f) return ev::null();

    float closestDist = 1e30f;
    scene::SceneNode* closestNode = nullptr;
    bromath::Vec3 closestWorldPoint{0, 0, 0};
    bromath::Vec3 closestWorldNormal{0, 1, 0};
    int32_t closestInstance = -1;

    auto tryMesh = [&](const PickFrame& f, const bromesh::MeshData& md,
                       const bromath::AABB3& lb, auto&& bvhOf) -> bool {
        if (!f.ok) return false;
        bromath::Vec3 lo = f.pointToLocal(o);
        bromath::Vec3 ld = f.dirToLocal(d);
        float ldLen = bromath::vlen(ld);
        if (ldLen < 1e-20f) return false;
        bromath::Vec3 ldN = ld * (1.0f / ldLen);
        float localMax = closestDist * ldLen;

        float tNear = 0.0f;
        if (!slabHit(lb, lo, ldN, tNear) || tNear > localMax) return false;

        const float op[3] = {lo.x, lo.y, lo.z};
        const float dp[3] = {ldN.x, ldN.y, ldN.z};
        bromesh::RayHit hit = bvhOf().raycast(md, op, dp, localMax);
        if (!hit.hit) return false;

        bromath::Vec3 worldHit = f.pointToWorld({hit.position[0], hit.position[1], hit.position[2]});
        float worldDist = bromath::vlen(worldHit - o);
        if (worldDist >= closestDist) return false;

        closestDist = worldDist;
        closestWorldPoint = worldHit;
        closestWorldNormal = bromath::vnorm(f.normalToWorld({hit.normal[0], hit.normal[1], hit.normal[2]}));
        return true;
    };

    g->root()->traverse([&](scene::SceneNode* node) {
        if (!node || !node->visible()) return;
        if (node->type() == scene::SceneNode::Type::Mesh) {
            auto* mn = static_cast<scene::MeshNode*>(node);
            const bromesh::MeshData& md = mn->mesh();
            if (md.positions.empty() || md.indices.empty()) return;
            auto bvhOf = [&]() -> const bromesh::MeshBVH& { return mn->bvh(); };
            if (tryMesh(pickFrameOf(node->worldMatrix()), md, mn->localBounds(), bvhOf)) {
                closestNode = mn;
                closestInstance = -1;
            }
        } else if (node->type() == scene::SceneNode::Type::InstancedMesh) {
            auto* im = static_cast<scene::InstancedMeshNode*>(node);
            const bromesh::MeshData& md = im->mesh();
            if (md.positions.empty() || md.indices.empty() || im->instanceCount() == 0) return;
            auto bvhOf = [&]() -> const bromesh::MeshBVH& { return im->bvh(); };
            for (size_t i = 0; i < im->instanceCount(); ++i) {
                float rows[12];
                if (!im->instanceRows(i, rows)) continue;
                bromath::Mat4 instLocal = bromath::midentity();
                instLocal.at(0, 0) = rows[0]; instLocal.at(0, 1) = rows[1]; instLocal.at(0, 2) = rows[2]; instLocal.at(0, 3) = rows[3];
                instLocal.at(1, 0) = rows[4]; instLocal.at(1, 1) = rows[5]; instLocal.at(1, 2) = rows[6]; instLocal.at(1, 3) = rows[7];
                instLocal.at(2, 0) = rows[8]; instLocal.at(2, 1) = rows[9]; instLocal.at(2, 2) = rows[10]; instLocal.at(2, 3) = rows[11];
                bromath::Mat4 instWorld = bromath::mmul(node->worldMatrix(), instLocal);
                if (tryMesh(pickFrameOf(instWorld), md, im->localBounds(), bvhOf)) {
                    closestNode = im;
                    closestInstance = static_cast<int32_t>(i);
                }
            }
        }
    });

    if (!closestNode || (hasMax && static_cast<double>(closestDist) > maxDist)) return ev::null();

    const ev::Persistent nodeVal(wrapSceneNodeValue(closestNode, g));
    ev::ObjectBuilder res;
    res.set("hit", true);
    res.set("node", nodeVal.get());
    res.set("point", makeSceneNumArray({closestWorldPoint.x, closestWorldPoint.y, closestWorldPoint.z}));
    res.set("normal", makeSceneNumArray({closestWorldNormal.x, closestWorldNormal.y, closestWorldNormal.z}));
    res.set("distance", static_cast<double>(closestDist));
    if (closestInstance >= 0) res.set("instance", closestInstance);
    return res.get();
}

Value sgUnprojectLocal(Value self, std::span<const Value> a) {
    if (a.size() < 2 || ev::isUndefined(a[0]) || ev::isUndefined(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.unprojectLocal: x and y are required");
    }
    const ev::Persistent selfP(self);
    double x = ev::toDouble(a[0]);
    double y = ev::toDouble(a[1]);
    auto* g = unwrapSceneGraph(selfP.get());
    bromath::Vec3 origin, dir;
    if (!g || !std::isfinite(x) || !std::isfinite(y) ||
        !g->unprojectLocal(static_cast<float>(x), static_cast<float>(y), origin, dir)) {
        return ev::null();
    }
    ev::ObjectBuilder res;
    res.set("origin", makeSceneNumArray({origin.x, origin.y, origin.z}));
    res.set("dir", makeSceneNumArray({dir.x, dir.y, dir.z}));
    return res.get();
}

Value sgProjectLocal(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    double x = 0.0, y = 0.0, z = 0.0;
    std::vector<double> pts;
    if (!a.empty() && ev::isObject(a[0]) && readSceneDoubles(a[0], pts)) {
        if (pts.size() < 3) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.projectLocal: x, y and z are required");
        }
        x = pts[0]; y = pts[1]; z = pts[2];
    } else {
        if (a.size() < 3 || ev::isUndefined(a[0]) || ev::isUndefined(a[1]) || ev::isUndefined(a[2])) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.projectLocal: x, y and z are required");
        }
        const ev::Persistent p1(a[1]), p2(a[2]);
        x = ev::toDouble(a[0]);
        y = ev::toDouble(p1.get());
        z = ev::toDouble(p2.get());
    }
    auto* g = unwrapSceneGraph(selfP.get());
    float px = 0.0f, py = 0.0f, depth = 0.0f;
    if (!g || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        !g->projectLocal(bromath::Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)),
                         px, py, depth)) {
        return ev::null();
    }
    ev::ObjectBuilder res;
    res.set("x", static_cast<double>(px));
    res.set("y", static_cast<double>(py));
    res.set("depth", static_cast<double>(depth));
    res.set("behind", !(depth > 1e-6f));
    return res.get();
}

Value sgInspectFrame(Value self, std::span<const Value> a) {
    int image = (!a.empty()) ? inspectImageKindOf(a[0]) : 0;
    if (auto* eng = hostEngine()) eng->renderPendingScenes(/*forRead=*/true);
    std::vector<double> stats;
    std::vector<uint8_t> px;
    if (auto* g = unwrapSceneGraph(self)) g->renderer().inspectFrame(image, stats, px);
    if (stats.size() < kInspectStatStride) return ev::null();

    ev::Persistent outP(buildInspectStats(stats, 0));
    if (image != 0) {
        Value imgVal = px.empty() ? ev::null() : makeUint8Array(px);
        outP.set(ev::setProperty(outP.get(), "image", imgVal));
    }
    return outP.get();
}

Value sgInspectRecording(Value, std::span<const Value> a) {
    const ev::Persistent optsP(a.size() >= 2 ? a[1] : ev::undefined());
    std::string path = a.empty() ? "undefined" : ev::toUtf8(a[0]);
    int image = inspectImageKindOf(optsP.get());
    std::vector<uint32_t> wanted;
    if (image != 0 && ev::isObject(optsP.get())) {
        std::vector<double> framesV;
        if (readSceneDoubles(ev::getProperty(optsP.get(), "frames"), framesV)) {
            for (double f : framesV) {
                if (f >= 0.0) wanted.push_back(static_cast<uint32_t>(f));
            }
        }
    }
    const auto kind = image == 2 ? scene::vk::ViewInspector::Image::Normals
                    : image == 1 ? scene::vk::ViewInspector::Image::Change
                                 : scene::vk::ViewInspector::Image::None;
    std::vector<double> stats;
    std::vector<std::vector<uint8_t>> images;
    uint32_t w = 0, h = 0;
    std::string err;
    scene::vk::inspectRecording(path, kind, wanted, stats, images, w, h, err);
    if (!err.empty()) return ev::throwError("inspectRecording: " + err);

    ev::ArrayBuilder framesArr;
    for (size_t at = 0; at + kInspectStatStride <= stats.size(); at += kInspectStatStride) {
        framesArr.push(buildInspectStats(stats, at));
    }
    ev::ObjectBuilder out;
    out.set("frames", framesArr.get());
    if (image != 0) {
        ev::ArrayBuilder imgsArr;
        for (size_t k = 0; k < wanted.size(); ++k) {
            if (k < images.size() && !images[k].empty()) {
                imgsArr.push(makeUint8Array(images[k]));
            } else {
                imgsArr.push(ev::null());
            }
        }
        out.set("images", imgsArr.get());
    }
    return out.get();
}

Value sgCaptureFrame(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) {
        return ev::throwError("captureFrame: the scene is detached; attachTo a canvas of the document first");
    }
    if (a.size() >= 2 && !ev::isUndefined(a[0]) && !ev::isUndefined(a[1])) {
        const ev::Persistent hP(a[1]);
        double w = ev::toDouble(a[0]);
        double h = ev::toDouble(hP.get());
        g = unwrapSceneGraph(selfP.get());
        if (!g || g->parked()) {
            return ev::throwError("captureFrame: the scene is detached; attachTo a canvas of the document first");
        }
        g->setCanvasSize(static_cast<float>(w), static_cast<float>(h));
    }
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();
    g->renderForRead();
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();
    int w = 0, h = 0;
    std::vector<uint8_t> pixels = g->readTonemapPixelsRGBA(w, h);
    if (pixels.empty() || w <= 0 || h <= 0) return ev::null();
    return makeImageDataValue(w, h, pixels.data());
}

}  // namespace

void installSceneEnvMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("setTiltShift", 1, sgSetTiltShift);
    sg.rawMethod("setBloom", 1, sgSetBloom);
    sg.rawMethod("setSSAO", 1, sgSetSSAO);
    sg.rawMethod("setBounce", 1, sgSetBounce);
    sg.rawMethod("setSSR", 1, sgSetSSR);
    sg.rawMethod("setDepthOfField", 1, sgSetDepthOfField);
    sg.rawMethod("setColorLUT", 1, sgSetColorLUT);

    sg.rawMethod("setFXAA", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setFXAA: enabled is required");
        if (auto* g = unwrapSceneGraph(self)) g->setFXAA(ev::toBool(a[0]));
        return ev::undefined();
    });
    sg.rawMethod("setGroundBounce", 1, [](Value self, std::span<const Value> a) -> Value {
        std::vector<double> c;
        if (!a.empty() && readSceneDoubles(a[0], c) && c.size() >= 3) {
            if (auto* g = unwrapSceneGraph(self)) g->setGroundBounce(static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2]));
        } else if (auto* g = unwrapSceneGraph(self)) {
            g->setGroundBounce(0.0f, 0.0f, 0.0f);
        }
        return ev::undefined();
    });
    sg.rawMethod("setDither", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setDither: enabled is required");
        if (auto* g = unwrapSceneGraph(self)) g->setDither(ev::toBool(a[0]));
        return ev::undefined();
    });
    sg.rawMethod("setFrameTarget", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setFrameTarget: ms is required");
        const ev::Persistent selfP(self);
        double ms = ev::toDouble(a[0]);
        if (!std::isfinite(ms)) ms = 0.0;
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setFrameTarget(static_cast<float>(ms));
        return ev::undefined();
    });
    sg.rawMethod("setRenderScale", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setRenderScale: scale is required");
        const ev::Persistent selfP(self);
        double scale = ev::toDouble(a[0]);
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setRenderScale(static_cast<float>(scale));
        return ev::undefined();
    });
    sg.rawMethod("setMSAA", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setMSAA: samples is required");
        const ev::Persistent selfP(self);
        int32_t samples = satCast<int32_t>(ev::toDouble(a[0]));
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setMSAA(samples);
        return ev::undefined();
    });
    sg.rawMethod("setEnvironment", 1, sgSetEnvironment);
    sg.rawMethod("setFrustumCulling", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setFrustumCulling: enabled is required");
        if (auto* g = unwrapSceneGraph(self)) g->setFrustumCulling(ev::toBool(a[0]));
        return ev::undefined();
    });

    sg.rawMethod("cullStats", 0, sgCullStats);

    sg.rawMethod("clear", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        auto* root = g ? g->root() : nullptr;
        if (root) {
            while (!root->children().empty()) g->destroyNode(root->children().back());
        }
        return ev::undefined();
    });

    sg.rawMethod("pendingWork", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        if (!g) return makeEmptyArray();
        std::vector<std::string> pending;
        g->renderer().pendingWork(pending);
        return ev::hostArrayOf(pending.size(), [&](size_t i) { return ev::fromUtf8(pending[i]); });
    });

    sg.rawMethod("setDebugView", 1, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent selfP(self);
        std::string name;
        if (!a.empty() && !ev::isNull(a[0]) && !ev::isUndefined(a[0])) {
            if (!ev::isString(a[0])) {
                return ev::throwTypeError("bro.scene.SceneGraph.prototype.setDebugView: name is a string or null");
            }
            name = ev::toUtf8(a[0]);
        }
        const int id = !name.empty() ? scene::debug_views::idOf(name.c_str()) : 0;
        if (auto* g = unwrapSceneGraph(selfP.get())) g->renderer().setDebugView(id);
        return ev::undefined();
    });

    sg.rawMethod("setPendingWork", 2, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent selfP(self);
        if (a.empty() || !ev::isString(a[0])) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.setPendingWork: kind is a non-empty string");
        }
        std::string kind = ev::toUtf8(a[0]);
        if (kind.empty()) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.setPendingWork: kind is a non-empty string");
        }
        double c = (a.size() >= 2 && !ev::isUndefined(a[1])) ? ev::toDouble(a[1]) : 0.0;
        int32_t count = std::isfinite(c) ? std::max<int32_t>(0, satCast<int32_t>(std::floor(c))) : 0;
        if (auto* g = unwrapSceneGraph(selfP.get())) g->renderer().setPageWork(kind.c_str(), count);
        return ev::undefined();
    });

    sg.rawMethod("debugViews", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        const int shown = g ? g->renderer().debugView() : 0;
        const auto& names = scene::debug_views::names();
        ev::ObjectBuilder out;
        out.set("shown", shown ? ev::fromUtf8(scene::debug_views::nameOf(shown)) : ev::null());
        out.set("views", ev::hostArrayOf(names.size(), [&](size_t i) { return ev::fromUtf8(names[i]); }));
        return out.get();
    });

    sg.rawMethod("reloadShaders", 1, sgReloadShaders);
    sg.rawMethod("probe", 2, sgProbe);
    sg.rawMethod("profileShaders", 1, sgProfileShaders);
    sg.rawMethod("addEventListener", 2, sgAddEventListener);
    sg.rawMethod("removeEventListener", 2, sgRemoveEventListener);
    sg.rawMethod("raycast", 3, sgRaycast);
    sg.rawMethod("unprojectLocal", 2, sgUnprojectLocal);
    sg.rawMethod("projectLocal", 3, sgProjectLocal);

    sg.rawMethod("bindAudioListenerToCamera", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.bindAudioListenerToCamera: bind is required");
        if (auto* g = unwrapSceneGraph(self)) engine::SceneAudioSync::bindAudioListenerToCamera(g->livenessToken(), g, ev::toBool(a[0]));
        return ev::undefined();
    });
    sg.rawMethod("asTexture", 0, [](Value self, std::span<const Value>) -> Value {
        auto scn = std::make_shared<ev::Persistent>(self);
        ev::ObjectBuilder b;
        b.set("_scene", scn->get());
        b.accessor("valid", [scn](Value, std::span<const Value>) -> Value { return ev::fromBool(unwrapSceneGraph(scn->get()) != nullptr); });
        return b.get();
    });
    sg.rawMethod("toImageData", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        if (!g) return ev::null();
        if (auto* eng = hostEngine()) eng->redrawSkippedScenes();
        int w = 0, h = 0;
        std::vector<uint8_t> pixels = g->readTonemapPixelsRGBA(w, h);
        return (pixels.empty() || w <= 0 || h <= 0) ? ev::null() : makeImageDataValue(w, h, pixels.data());
    });
    sg.rawMethod("setInspect", 1, [](Value self, std::span<const Value> a) -> Value {
        if (auto* g = unwrapSceneGraph(self)) g->renderer().setInspect(!a.empty() && ev::toBool(a[0]));
        return ev::undefined();
    });
    sg.rawMethod("inspectFrame", 1, sgInspectFrame);
    sg.rawMethod("recordInspect", 2, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent selfP(self), optsP(a.size() >= 2 ? a[1] : ev::undefined());
        std::string path = a.empty() ? "undefined" : ev::toUtf8(a[0]);
        int32_t scale = 2;
        if (ev::isObject(optsP.get())) {
            Value sV = ev::getProperty(optsP.get(), "scale");
            if (!ev::isUndefined(sV)) scale = satCast<int32_t>(ev::toDouble(sV));
        }
        auto* g = unwrapSceneGraph(selfP.get());
        if (!g) return ev::undefined();
        if (auto* eng = hostEngine()) eng->renderPendingScenes(/*forRead=*/true);
        std::string err;
        g->renderer().recordInspect(path, scale, err);
        if (!err.empty()) return ev::throwError("recordInspect: " + err);
        return ev::undefined();
    });
    sg.rawMethod("keepInspect", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* eng = hostEngine()) eng->renderPendingScenes(/*forRead=*/true);
        auto* g = unwrapSceneGraph(self);
        return ev::fromBool(g && g->renderer().keepInspect());
    });
    sg.rawMethod("stopInspectRecording", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return ev::fromDouble(g ? static_cast<double>(g->renderer().stopInspectRecording()) : 0.0);
    });
    sg.rawMethod("inspectRecording", 2, sgInspectRecording);
    sg.rawMethod("captureFrame", 2, sgCaptureFrame);
}

}  // namespace bro::bronze_host
