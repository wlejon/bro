// native_scene_env.cpp — SceneGraph post-processing, environment, effects,
// raycasting, inspection, ready events, and capture helpers.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"
#include "scene/debug_views.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "embed/embed_options.h"
#include "engine/scene_audio_sync.h"
#include "util/asset_path.h"
#include <bromesh/analysis/raycast.h>
#include <bromesh/analysis/bvh.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {
namespace {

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
    if (a.size() < 2 || !ev::isFunction(a[1])) return ev::throwTypeError("addEventListener: expected (type, function)");
    const ev::Persistent selfP(self);
    const ev::Persistent listenerP(a[1]);
    std::string type = ev::toUtf8(a[0]);
    if (type != "ready") return ev::throwTypeError("addEventListener: a scene has no event '" + type + "' (it has ready)");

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

// An effect given options is on, unless they say `enabled: false`.
bool effectOn(Value opts) {
    const Value v = ev::getProperty(opts, "enabled");
    return ev::isUndefined(v) || ev::toBool(v);
}

Value sgSetTiltShift(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float blur = 1.0f, focus = 0.5f, range = 0.2f;
    bool enabled = false;
    if (givenOptions(a, "setTiltShift", "{ focus, range, blur, enabled }")) {
        const ev::Persistent opts(a[0]);
        enabled = effectOn(opts.get());
        readFloatOpt(opts.get(), "blur", blur);
        readFloatOpt(opts.get(), "focus", focus);
        readFloatOpt(opts.get(), "range", range);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setTiltShift(enabled, focus, range, 0.1f, blur, 1.0f, 1.0f);
    return ev::undefined();
}

Value sgSetBloom(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float thresh = 1.0f, inten = 1.0f, radius = 1.0f;
    bool enabled = false;
    if (givenOptions(a, "setBloom", "{ threshold, intensity, radius, enabled }")) {
        const ev::Persistent opts(a[0]);
        enabled = effectOn(opts.get());
        readFloatOpt(opts.get(), "threshold", thresh);
        readFloatOpt(opts.get(), "intensity", inten);
        readFloatOpt(opts.get(), "radius", radius);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setBloom(enabled, thresh, inten, radius);
    return ev::undefined();
}

Value sgSetSSAO(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float radius = 0.5f, bias = 0.025f, inten = 1.0f;
    bool enabled = false;
    if (givenOptions(a, "setSSAO", "{ radius, bias, intensity, enabled }")) {
        const ev::Persistent opts(a[0]);
        enabled = effectOn(opts.get());
        readFloatOpt(opts.get(), "radius", radius);
        readFloatOpt(opts.get(), "bias", bias);
        readFloatOpt(opts.get(), "intensity", inten);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setSSAO(enabled, radius, inten, bias);
    return ev::undefined();
}

// setBounce({intensity, voxel, frame}): the bounce light; no argument or
// `false` turns it off (and clears any anchored frame).
Value sgSetBounce(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    float intensity = 0.0f, voxel = g->bounceVoxel();
    uint32_t frameId = g->bounceFrameNodeId();
    bool hasFrameOpt = false;
    if (givenOptions(a, "setBounce", "{ intensity, voxel, frame }")) {
        const ev::Persistent opts(a[0]);
        intensity = 1.0f;
        readFloatOpt(opts.get(), "intensity", intensity);
        readFloatOpt(opts.get(), "voxel", voxel);
        Value fv = ev::getProperty(opts.get(), "frame");
        if (!ev::isUndefined(fv)) {
            hasFrameOpt = true;
            if (ev::isNull(fv)) {
                frameId = 0;
            } else if (!unwrapSceneNodeCell(fv)) {
                return ev::throwTypeError("setBounce: frame is a node of this scene, or null");
            } else if (auto* fn = unwrapSceneNode(fv)) {
                frameId = g->findById(fn->id()) == fn ? fn->id() : 0;
            }
        }
    } else {
        hasFrameOpt = true;
        frameId = 0;
    }
    g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    g->setBounce(intensity, voxel);
    if (hasFrameOpt) g->setBounceFrame(frameId);
    return ev::undefined();
}

Value sgSetTemporalAA(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    bool on = !a.empty() && ev::toBool(a[0]);
    float scale = 1.0f, sharpness = 0.3f;
    if (on && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value en = ev::getProperty(opts.get(), "enabled");
        if (!ev::isUndefined(en)) on = ev::toBool(en);
        readFloatOpt(opts.get(), "scale", scale);
        readFloatOpt(opts.get(), "sharpness", sharpness);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setTemporalAA(on, scale, sharpness);
    return ev::undefined();
}

Value sgSetSSR(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    if (!givenOptions(a, "setSSR", "{ maxDistance, steps, thickness, intensity, edgeFade, enabled }")) {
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
    if (givenOptions(a, "setDepthOfField", "{ focusDistance, focalLength, maxBlur, enabled }")) {
        const ev::Persistent opts(a[0]);
        enabled = effectOn(opts.get());
        readFloatOpt(opts.get(), "focusDistance", focus);
        readFloatOpt(opts.get(), "focalLength", range);
        readFloatOpt(opts.get(), "maxBlur", maxBlur);
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setDepthOfField(enabled, focus, range, maxBlur);
    return ev::undefined();
}

Value sgSetColorLUT(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    if (!givenOptions(a, "setColorLUT", "{ path, size, amount }")) {
        auto* g = unwrapSceneGraph(selfP.get());
        if (!g) return ev::fromBool(false);
        g->clearColorLUT();
        return ev::fromBool(true);
    }
    const ev::Persistent opts(a[0]);
    std::string path;
    Value pV = ev::getProperty(opts.get(), "path");
    if (!ev::toBool(pV)) pV = ev::getProperty(opts.get(), "texture");
    if (ev::toBool(pV)) {
        if (!ev::isString(pV)) return ev::throwTypeError("setColorLUT: path is the file name of a LUT strip image");
        path = ev::toUtf8(pV);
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

// setEnvironment's panorama as pixels: { pixels, width, height }, or an
// ImageData (the same with `data`). Floats are linear radiance. Bytes are a
// picture, made linear as a panorama read from an 8-bit file is.
struct PanoramaPixels {
    std::vector<float> rgb;
    int32_t width = 0, height = 0, channels = 0;
};

PanoramaPixels readPanoramaPixels(Value v) {
    const auto refuse = [](const std::string& why) {
        ev::throwTypeError("setEnvironment: " + why + ". panorama is the path of an equirectangular .hdr, "
                           "{ pixels, width, height } (a Float32Array of linear light or bytes, 3 or 4 a texel, "
                           "the zenith's row first), or an ImageData");
    };
    if (!ev::isObject(v)) refuse("panorama is neither a string nor an object");
    const ev::Persistent src(v);
    PanoramaPixels out;
    out.width = satCast<int32_t>(ev::toDouble(ev::getProperty(src.get(), "width")));
    out.height = satCast<int32_t>(ev::toDouble(ev::getProperty(src.get(), "height")));
    if (out.width <= 0 || out.height <= 0) refuse("panorama has no width and height");
    Value px = ev::getProperty(src.get(), "pixels");
    if (ev::isUndefined(px)) px = ev::getProperty(src.get(), "data");
    const auto ta = ev::typedArrayInfo(px);
    const bool floats = ta.data && ta.elementKind == ev::elements::Float32;
    const bool bytes = ta.data && (ta.elementKind == ev::elements::Uint8 || ta.elementKind == ev::elements::Uint8Clamped);
    if (!floats && !bytes) refuse("panorama's pixels are not a Float32Array, Uint8Array or Uint8ClampedArray");
    const uint64_t texels = static_cast<uint64_t>(out.width) * static_cast<uint64_t>(out.height);
    if (ta.elementCount == texels * 3) out.channels = 3;
    else if (ta.elementCount == texels * 4) out.channels = 4;
    else refuse("panorama has " + std::to_string(ta.elementCount) + " numbers for " + std::to_string(out.width) + "x" +
                std::to_string(out.height) + " texels");
    if (floats) {
        const auto* p = reinterpret_cast<const float*>(ta.data);
        out.rgb.assign(p, p + ta.elementCount);
        return out;
    }
    float linear[256];
    for (int i = 0; i < 256; ++i) linear[i] = std::pow(static_cast<float>(i) / 255.0f, 2.2f);
    out.rgb.resize(ta.elementCount);
    for (size_t i = 0; i < ta.elementCount; ++i) out.rgb[i] = linear[ta.data[i]];
    return out;
}

Value sgSetEnvironment(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0])) {
        if (auto* g = unwrapSceneGraph(selfP.get())) g->clearEnvironment();
        return ev::fromBool(true);
    }
    if (!ev::isObject(a[0]) || !ev::isUndefined(ev::getProperty(a[0], "width")))
        return ev::throwTypeError("setEnvironment: expected { panorama, intensity, rotation, background }, or null to clear it");
    const ev::Persistent opts(a[0]);
    static constexpr std::string_view kNames[] = {"panorama", "hdr", "intensity", "rotation", "background"};
    ev::requireKnownKeys(opts.get(), "setEnvironment", kNames);

    bool panoGiven = false;
    std::string pano;
    PanoramaPixels pixels;
    Value panoV = ev::getProperty(opts.get(), "panorama");
    if (ev::isUndefined(panoV)) panoV = ev::getProperty(opts.get(), "hdr");
    if (!ev::isUndefined(panoV)) {
        panoGiven = true;
        if (ev::isString(panoV)) pano = ev::toUtf8(panoV);
        else if (!ev::isNull(panoV)) pixels = readPanoramaPixels(panoV);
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
        std::string err;
        if (!pano.empty()) loaded = g->loadEnvironment(readableAssetPath(pano));
        else if (!pixels.rgb.empty()) {
            if (!g->setEnvironmentPixels(pixels.rgb.data(), pixels.width, pixels.height, pixels.channels, "pixels", err))
                return ev::throwRangeError("setEnvironment: panorama " + err);
        }
        else g->clearEnvironment();
    }
    if (intenGiven) g->setEnvironmentIntensity(inten);
    if (rotGiven) g->setEnvironmentRotation(rot);
    if (bgGiven) g->renderer().setEnvironmentBackground(bg);
    return ev::fromBool(loaded);
}


}  // namespace

void installScenePickMethods(ev::ClassBinding<HostSceneGraphCell>& sg);

void installSceneEnvMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("setTiltShift", 1, sgSetTiltShift);
    sg.rawMethod("setBloom", 1, sgSetBloom);
    sg.rawMethod("setSSAO", 1, sgSetSSAO);
    sg.rawMethod("setBounce", 1, sgSetBounce);
    sg.rawProp("bounceFrame", [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        auto* fn = g ? g->bounceFrameNode() : nullptr;
        return fn ? wrapSceneNodeValue(fn, g) : ev::null();
    });
    sg.rawMethod("setSSR", 1, sgSetSSR);
    sg.rawMethod("setTemporalAA", 1, sgSetTemporalAA);
    sg.rawMethod("setDepthOfField", 1, sgSetDepthOfField);
    sg.rawMethod("setColorLUT", 1, sgSetColorLUT);

    sg.rawMethod("setFXAA", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.setFXAA: enabled is required");
        if (auto* g = unwrapSceneGraph(self)) g->setFXAA(ev::toBool(a[0]));
        return ev::undefined();
    });
    sg.rawMethod("setGroundBounce", 1, [](Value self, std::span<const Value> a) -> Value {
        bromath::Vec3 c{0.0f, 0.0f, 0.0f};
        if (!a.empty() && !ev::isNull(a[0]) && !ev::isUndefined(a[0])) c = requireVec3(a[0], "setGroundBounce", "color");
        if (auto* g = unwrapSceneGraph(self)) g->setGroundBounce(c.x, c.y, c.z);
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

    installScenePickMethods(sg);
    sg.rawMethod("addEventListener", 2, sgAddEventListener);
    sg.rawMethod("removeEventListener", 2, sgRemoveEventListener);

    sg.rawMethod("bindAudioListenerToCamera", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.bindAudioListenerToCamera: bind is required");
        if (auto* g = unwrapSceneGraph(self)) {
            if (auto* eng = hostEngine()) eng->sceneAudioSync().bindAudioListenerToCamera(g->livenessToken(), g, ev::toBool(a[0]));
        }
        return ev::undefined();
    });
    sg.rawMethod("asTexture", 0, [](Value self, std::span<const Value>) -> Value {
        auto scn = std::make_shared<ev::Persistent>(self);
        ev::ObjectBuilder b;
        b.set("_scene", scn->get());
        b.accessor("valid", [scn](Value, std::span<const Value>) -> Value { return ev::fromBool(unwrapSceneGraph(scn->get()) != nullptr); });
        return b.get();
    });
}

}  // namespace bro::bronze_host
