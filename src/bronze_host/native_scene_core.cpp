// native_scene_core.cpp — SceneGraph/SceneNode host-class bindings,
// canonical WeakRef node cache, node factories, and world/lighting settings.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_js_modules.h"
#include "util/asset_path.h"
#include <broimage/decode.h>
#include "engine/scene_audio_sync.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {
namespace {

struct NodeWeakSlot {
    ev::Realm* realm = nullptr;
    ev::Persistent weakRef;
    uint64_t gen = 0;
};

struct WeakRefRealmCache {
    ev::Persistent weakRefCtor;
    ev::Persistent deref;
    bool ok = false;
};

std::unordered_map<uint32_t, NodeWeakSlot>* nodeWeakMap() {
    thread_local auto* map = new std::unordered_map<uint32_t, NodeWeakSlot>();
    return map;
}

std::unordered_map<ev::Realm*, WeakRefRealmCache>* weakRefRealmCaches() {
    thread_local auto* map = new std::unordered_map<ev::Realm*, WeakRefRealmCache>();
    return map;
}

uint64_t& nextWrapperGen() {
    thread_local uint64_t gen = 0;
    return gen;
}

void dropRealmWeakNodes(ev::Realm* realm) {
    weakRefRealmCaches()->erase(realm);
    std::erase_if(*nodeWeakMap(), [realm](const auto& kv) { return kv.second.realm == realm; });
}

const WeakRefRealmCache* ensureWeakRefCache(ev::Realm* realm) {
    static std::once_flag s_hookOnce;
    std::call_once(s_hookOnce, [] { ev::addRealmDestroyHook(&dropRealmWeakNodes); });

    auto* caches = weakRefRealmCaches();
    auto it = caches->find(realm);
    if (it != caches->end()) return it->second.ok ? &it->second : nullptr;

    WeakRefRealmCache c;
    ev::GlobalValue wr = ev::globalValue("WeakRef");
    if (!wr.found || !ev::isFunction(wr.value)) return nullptr;
    c.weakRefCtor.set(wr.value);
    ev::Persistent proto(ev::getProperty(c.weakRefCtor.get(), "prototype"));
    c.deref.set(ev::getProperty(proto.get(), "deref"));
    if (!ev::isFunction(c.deref.get())) return nullptr;
    c.ok = true;
    auto [inserted, _] = caches->emplace(realm, std::move(c));
    return &inserted->second;
}

bool isNumericList(Value v) {
    if (ev::typedArrayInfo(v).data) return true;
    if (!ev::isObject(v)) return false;
    return ev::isNumber(ev::getProperty(v, "length"));
}

void applyNodeRotation(scene::SceneNode* node, Value rotV) {
    if (ev::isNumber(rotV)) {
        auto e = node->rotationEuler();
        node->setRotationEuler(e.x, e.y, static_cast<float>(ev::toDouble(rotV)));
        return;
    }
    std::vector<double> r;
    if (!readSceneDoubles(rotV, r)) return;
    if (r.size() >= 4) {
        node->setRotation(bromath::Quat(static_cast<float>(r[0]), static_cast<float>(r[1]),
                                        static_cast<float>(r[2]), static_cast<float>(r[3])));
    } else if (r.size() == 3) {
        node->setRotationEuler(static_cast<float>(r[0]), static_cast<float>(r[1]), static_cast<float>(r[2]));
    } else if (r.size() == 1) {
        auto e = node->rotationEuler();
        node->setRotationEuler(e.x, e.y, static_cast<float>(r[0]));
    }
}

void applyNodeScale(scene::SceneNode* node, Value scaleV) {
    if (ev::isNumber(scaleV)) {
        float s = static_cast<float>(ev::toDouble(scaleV));
        node->setScale(s, s, s);
        return;
    }
    std::vector<double> s;
    if (!readSceneDoubles(scaleV, s) || s.empty()) return;
    if (s.size() == 1) {
        float u = static_cast<float>(s[0]);
        node->setScale(u, u, u);
    } else {
        float sx = static_cast<float>(s[0]);
        float sy = s.size() >= 2 ? static_cast<float>(s[1]) : 1.0f;
        float sz = s.size() >= 3 ? static_cast<float>(s[2]) : 1.0f;
        node->setScale(sx, sy, sz);
    }
}

bool readOptFloat(Value opts, const char* k, float& dst) {
    Value v = ev::getProperty(opts, k);
    if (ev::isUndefined(v) || ev::isNull(v)) return false;
    double d = ev::toDouble(v);
    if (std::isfinite(d)) dst = static_cast<float>(d);
    return true;
}

void readOptClamped(Value opts, const char* k, float& dst, float lo, float hi) {
    Value v = ev::getProperty(opts, k);
    if (ev::isUndefined(v) || ev::isNull(v)) return;
    double d = ev::toDouble(v);
    if (std::isfinite(d)) dst = std::clamp(static_cast<float>(d), lo, hi);
}

void applyCommonNodeOpts(scene::SceneNode* node, Value optsIn) {
    if (!node || !ev::isObject(optsIn)) return;
    const ev::Persistent opts(optsIn);

    Value v = ev::getProperty(opts.get(), "name");
    if (!ev::isUndefined(v)) node->setName(ev::toUtf8(v));

    auto pos = node->position();
    bool posDirty = readOptFloat(opts.get(), "x", pos.x);
    posDirty |= readOptFloat(opts.get(), "y", pos.y);
    posDirty |= readOptFloat(opts.get(), "z", pos.z);
    if (posDirty) node->setPosition(pos);

    std::vector<double> p;
    if (readSceneDoubles(ev::getProperty(opts.get(), "position"), p) && p.size() >= 3) {
        node->setPosition(static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]));
    }
    v = ev::getProperty(opts.get(), "rotation");
    if (!ev::isUndefined(v)) applyNodeRotation(node, v);
    v = ev::getProperty(opts.get(), "scale");
    if (!ev::isUndefined(v)) applyNodeScale(node, v);
    v = ev::getProperty(opts.get(), "castsShadow");
    if (!ev::isUndefined(v)) {
        const bool b = ev::toBool(v);
        if (node->type() == scene::SceneNode::Type::Light) static_cast<scene::LightNode*>(node)->setCastsShadow(b);
        else if (node->type() == scene::SceneNode::Type::Mesh) static_cast<scene::MeshNode*>(node)->setCastsShadow(b);
        else if (node->type() == scene::SceneNode::Type::InstancedMesh)
            static_cast<scene::InstancedMeshNode*>(node)->setCastsShadow(b);
    }
    v = ev::getProperty(opts.get(), "receivesShadow");
    if (!ev::isUndefined(v)) {
        const bool b = ev::toBool(v);
        if (node->type() == scene::SceneNode::Type::Mesh) static_cast<scene::MeshNode*>(node)->setReceivesShadow(b);
        else if (node->type() == scene::SceneNode::Type::InstancedMesh)
            static_cast<scene::InstancedMeshNode*>(node)->setReceivesShadow(b);
    }
    v = ev::getProperty(opts.get(), "visible");
    if (!ev::isUndefined(v)) node->setVisible(ev::toBool(v));

    std::vector<double> wa;
    if (readSceneDoubles(ev::getProperty(opts.get(), "worldAnchor"), wa) && wa.size() >= 3) {
        node->setWorldAnchor({static_cast<float>(wa[0]), static_cast<float>(wa[1]), static_cast<float>(wa[2])});
    }

    static constexpr const char* kEulerKeys[3][2] = {{"rx", "rotationX"}, {"ry", "rotationY"}, {"rz", "rotationZ"}};
    for (int axis = 0; axis < 3; ++axis) {
        for (const char* k : kEulerKeys[axis]) {
            float ang = 0.0f;
            if (readOptFloat(opts.get(), k, ang)) {
                auto e = node->rotationEuler();
                if (axis == 0) e.x = ang;
                else if (axis == 1) e.y = ang;
                else e.z = ang;
                node->setRotationEuler(e.x, e.y, e.z);
            }
        }
    }
}

void invokeNodeMethod(Value nodeVal, const char* method, Value arg) {
    const ev::Persistent nodeP(nodeVal);
    const ev::Persistent argP(arg);
    Value fn = ev::getProperty(nodeP.get(), method);
    if (ev::isFunction(fn)) {
        const Value a = argP.get();
        ev::call(fn, nodeP.get(), std::span<const Value>(&a, 1));
    }
}

// ---- Node factory methods --------------------------------------------------

Value sgCreateNode(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::undefined();

    std::string name;
    Value optsArg = a.empty() ? ev::undefined() : a[0];
    if (ev::isString(optsArg)) name = ev::toUtf8(optsArg);

    auto* node = g->createNode(name);
    g->root()->addChild(node);
    if (ev::isObject(optsArg)) {
        const ev::Persistent opts(optsArg);
        Value v = ev::getProperty(opts.get(), "name");
        if (!ev::isUndefined(v)) node->setName(ev::toUtf8(v));
        std::vector<double> vec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "position"), vec) && vec.size() >= 3) {
            node->setPosition(static_cast<float>(vec[0]), static_cast<float>(vec[1]), static_cast<float>(vec[2]));
        }
        if (readSceneDoubles(ev::getProperty(opts.get(), "rotation"), vec) && vec.size() >= 4) {
            node->setRotation(bromath::Quat(static_cast<float>(vec[0]), static_cast<float>(vec[1]),
                                            static_cast<float>(vec[2]), static_cast<float>(vec[3])));
        }
        if (readSceneDoubles(ev::getProperty(opts.get(), "scale"), vec) && vec.size() >= 3) {
            node->setScale(static_cast<float>(vec[0]), static_cast<float>(vec[1]), static_cast<float>(vec[2]));
        }
        v = ev::getProperty(opts.get(), "visible");
        if (!ev::isUndefined(v)) node->setVisible(ev::toBool(v));
    }
    return wrapSceneNodeValue(node, g);
}

Value sgCreateHtmlNode(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    const ev::Persistent optsP(a.empty() ? ev::undefined() : a[0]);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    auto* node = g->createHtml();
    g->root()->addChild(node);
    float w = 200.0f, h = 50.0f;
    if (ev::isObject(optsP.get())) {
        Value wV = ev::getProperty(optsP.get(), "width");
        if (!ev::isUndefined(wV)) w = static_cast<float>(ev::toDouble(wV));
        Value hV = ev::getProperty(optsP.get(), "height");
        if (!ev::isUndefined(hV)) h = static_cast<float>(ev::toDouble(hV));
        node->setLayoutSize(w, h);

        Value htmlV = ev::getProperty(optsP.get(), "html");
        if (!ev::isUndefined(htmlV)) node->setHtml(ev::toUtf8(htmlV));
        applyCommonNodeOpts(node, optsP.get());
    } else {
        node->setLayoutSize(w, h);
    }

    const ev::Persistent nodeVal(wrapSceneNodeValue(node, g));
    return applySceneNodeExtras(nodeVal.get(), optsP.get());
}

Value sgCreateLight(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    const ev::Persistent optsP(a.empty() ? ev::undefined() : a[0]);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    auto* node = g->createLight();
    g->root()->addChild(node);
    if (ev::isObject(optsP.get())) {
        auto readOptF = [&](const char* k, auto fn) {
            Value v = ev::getProperty(optsP.get(), k);
            if (!ev::isUndefined(v)) fn(static_cast<float>(ev::toDouble(v)));
        };
        auto readOptF2 = [&](const char* k1, const char* k2, auto fn) {
            Value v = ev::getProperty(optsP.get(), k1);
            if (ev::isUndefined(v)) v = ev::getProperty(optsP.get(), k2);
            if (!ev::isUndefined(v)) fn(static_cast<float>(ev::toDouble(v)));
        };
        Value tV = ev::getProperty(optsP.get(), "type");
        if (!ev::isUndefined(tV)) {
            std::string t = ev::toUtf8(tV);
            node->setKind(t == "directional" ? scene::LightNode::Kind::Directional
                        : t == "spot"        ? scene::LightNode::Kind::Spot
                                             : scene::LightNode::Kind::Point);
        }
        Value colV = ev::getProperty(optsP.get(), "color");
        if (ev::isUndefined(colV)) colV = ev::getProperty(optsP.get(), "fill");
        float cr = 1.0f, cg = 1.0f, cb = 1.0f, ca = 1.0f;
        if (parseColorValue(colV, cr, cg, cb, ca)) node->setColor(cr, cg, cb);

        readOptF("intensity", [&](float x) { node->setIntensity(x); });
        readOptF("range", [&](float x) { node->setRange(x); });
        readOptF("radius", [&](float x) { node->setRadius(x); });
        readOptF2("innerCone", "innerAngle", [&](float x) { node->setInnerAngle(x); });
        readOptF2("outerCone", "outerAngle", [&](float x) { node->setOuterAngle(x); });
        Value csV = ev::getProperty(optsP.get(), "castShadow");
        if (ev::isUndefined(csV)) csV = ev::getProperty(optsP.get(), "castsShadow");
        if (!ev::isUndefined(csV)) node->setCastsShadow(ev::toBool(csV));
        std::vector<double> dir;
        if (readSceneDoubles(ev::getProperty(optsP.get(), "direction"), dir) && dir.size() >= 3) {
            node->setDirection({static_cast<float>(dir[0]), static_cast<float>(dir[1]), static_cast<float>(dir[2])});
        }
        readOptF("shadowBias", [&](float x) { node->setShadowBias(x); });
        readOptF("shadowNormalBias", [&](float x) { node->setShadowNormalBias(x); });
        readOptF("shadowDistance", [&](float x) { node->setShadowDistance(x); });
        applyCommonNodeOpts(node, optsP.get());
    }
    return wrapSceneNodeValue(node, g);
}

Value sgCreateDecal(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    const ev::Persistent optsP(a.empty() ? ev::undefined() : a[0]);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    auto* node = g->createDecal();
    g->root()->addChild(node);
    const ev::Persistent nodeVal(wrapSceneNodeValue(node, g));

    if (ev::isObject(optsP.get())) {
        Value texV = ev::getProperty(optsP.get(), "texture");
        if (ev::isString(texV)) {
            std::string path = ev::toUtf8(texV);
            if (!path.empty()) {
                broimage::Image img;
                if (broimage::decode_file(readableAssetPath(path), img) && img.width > 0 && img.height > 0) {
                    node->setAlbedoTexture(img.width, img.height, img.pixels.data());
                }
            }
        } else if (ev::isObject(texV)) {
            invokeNodeMethod(nodeVal.get(), "setBaseColorTexture", texV);
        }
        Value emTexV = ev::getProperty(optsP.get(), "emissionTexture");
        if (ev::isObject(emTexV)) invokeNodeMethod(nodeVal.get(), "setEmissionTexture", emTexV);

        Value modV = ev::getProperty(optsP.get(), "modulate");
        float r = 1.0f, gr = 1.0f, b = 1.0f, al = 1.0f;
        if (!ev::isUndefined(modV) && parseColorValue(modV, r, gr, b, al)) node->setModulate(r, gr, b, al);

        auto readOptF = [&](const char* k, auto fn) {
            Value v = ev::getProperty(optsP.get(), k);
            if (!ev::isUndefined(v)) fn(static_cast<float>(ev::toDouble(v)));
        };
        readOptF("upperFade", [&](float x) { node->setUpperFade(x); });
        readOptF("lowerFade", [&](float x) { node->setLowerFade(x); });
        readOptF("normalFade", [&](float x) { node->setNormalFade(x); });
        readOptF("emissionStrength", [&](float x) { node->setEmissionStrength(x); });
        Value rpV = ev::getProperty(optsP.get(), "renderPriority");
        if (!ev::isUndefined(rpV)) node->setRenderPriority(satCast<int>(ev::toDouble(rpV)));

        applyCommonNodeOpts(node, optsP.get());
        Value szV = ev::getProperty(optsP.get(), "size");
        if (!ev::isUndefined(szV)) applyNodeScale(node, szV);
    }
    return nodeVal.get();
}

Value sgCreateReflectionProbe(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    const ev::Persistent optsP(a.empty() ? ev::undefined() : a[0]);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    auto* node = g->createReflectionProbe();
    g->root()->addChild(node);
    if (ev::isObject(optsP.get())) {
        Value v = ev::getProperty(optsP.get(), "resolution");
        if (!ev::isUndefined(v)) node->setResolution(satCast<int32_t>(ev::toDouble(v)));
        v = ev::getProperty(optsP.get(), "boxProjection");
        if (!ev::isUndefined(v)) node->setBoxProjection(ev::toBool(v));
        v = ev::getProperty(optsP.get(), "updateMode");
        if (!ev::isUndefined(v)) {
            node->setUpdateMode(ev::toUtf8(v) == "manual" ? scene::ReflectionProbeNode::UpdateMode::Manual
                                                          : scene::ReflectionProbeNode::UpdateMode::Once);
        }
        v = ev::getProperty(optsP.get(), "intensity");
        if (!ev::isUndefined(v)) node->setIntensity(static_cast<float>(ev::toDouble(v)));
        v = ev::getProperty(optsP.get(), "interior");
        if (!ev::isUndefined(v)) node->setInterior(static_cast<float>(ev::toDouble(v)));
        v = ev::getProperty(optsP.get(), "priority");
        if (!ev::isUndefined(v)) node->setPriority(satCast<int>(ev::toDouble(v)));
        applyCommonNodeOpts(node, optsP.get());
        Value szV = ev::getProperty(optsP.get(), "size");
        if (!ev::isUndefined(szV)) applyNodeScale(node, szV);
    }
    const ev::Persistent nodeVal(wrapSceneNodeValue(node, g));
    return applySceneNodeExtras(nodeVal.get(), optsP.get());
}

Value sgCreateInteriorVolume(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    const ev::Persistent optsP(a.empty() ? ev::undefined() : a[0]);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();

    auto* node = g->createInteriorVolume();
    g->root()->addChild(node);
    if (ev::isObject(optsP.get())) {
        auto readOptF = [&](const char* k, auto fn) {
            Value v = ev::getProperty(optsP.get(), k);
            if (!ev::isUndefined(v)) fn(static_cast<float>(ev::toDouble(v)));
        };
        readOptF("skyVisibility", [&](float x) { node->setSkyVisibility(x); });
        readOptF("sunVisibility", [&](float x) { node->setSunVisibility(x); });
        Value acV = ev::getProperty(optsP.get(), "ambientColor");
        float r = 1.0f, gr = 1.0f, b = 1.0f, al = 1.0f;
        if (!ev::isUndefined(acV) && parseColorValue(acV, r, gr, b, al)) node->setAmbientColor(r, gr, b);
        readOptF("ambientIntensity", [&](float x) { node->setAmbientIntensity(x); });
        readOptF("blendDistance", [&](float x) { node->setBlendDistance(x); });
        readOptF("windowDepth", [&](float x) { node->setWindowDepth(x); });
        readOptF("windowShare", [&](float x) { node->setWindowShare(x); });
        Value pV = ev::getProperty(optsP.get(), "priority");
        if (!ev::isUndefined(pV)) node->setPriority(satCast<int>(ev::toDouble(pV)));
        Value aeV = ev::getProperty(optsP.get(), "affectExposure");
        if (!ev::isUndefined(aeV)) node->setAffectExposure(ev::toBool(aeV));
        applyCommonNodeOpts(node, optsP.get());
        Value szV = ev::getProperty(optsP.get(), "size");
        if (!ev::isUndefined(szV)) applyNodeScale(node, szV);
    }
    const ev::Persistent nodeVal(wrapSceneNodeValue(node, g));
    return applySceneNodeExtras(nodeVal.get(), optsP.get());
}

// ---- Tone map, exposure, ambient, wind, fog, atmosphere, starfield ---------

Value sgSetToneMap(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::SceneRenderer::ToneMap mode = scene::SceneRenderer::ToneMap::ACES;
    float gamma = 2.2f;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value modeV = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(modeV)) {
            std::string m = ev::toUtf8(modeV);
            if (m == "linear") mode = scene::SceneRenderer::ToneMap::Linear;
            else if (m == "reinhard") mode = scene::SceneRenderer::ToneMap::Reinhard;
            else mode = scene::SceneRenderer::ToneMap::ACES;
        }
        Value wpV = ev::getProperty(opts.get(), "whitePoint");
        if (ev::isUndefined(wpV)) wpV = ev::getProperty(opts.get(), "gamma");
        if (!ev::isUndefined(wpV)) gamma = static_cast<float>(ev::toDouble(wpV));
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setToneMap(mode, gamma);
    return ev::undefined();
}

Value sgSetExposure(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::ExposureSettings e;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value modeV = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(modeV) && !ev::isNull(modeV)) {
            e.mode = ev::toUtf8(modeV) == "auto" ? scene::ExposureSettings::Mode::Auto
                                                 : scene::ExposureSettings::Mode::Fixed;
        }
        readOptClamped(opts.get(), "ev", e.ev100, -30.0f, 40.0f);
        readOptClamped(opts.get(), "compensation", e.compensation, -20.0f, 20.0f);
        readOptClamped(opts.get(), "speedUp", e.speedUp, 0.0f, 1000.0f);
        readOptClamped(opts.get(), "speedDown", e.speedDown, 0.0f, 1000.0f);
        readOptClamped(opts.get(), "minEv", e.minEv, -30.0f, 40.0f);
        readOptClamped(opts.get(), "maxEv", e.maxEv, -30.0f, 40.0f);
        readOptClamped(opts.get(), "lowPercent", e.lowPercent, 0.0f, 1.0f);
        readOptClamped(opts.get(), "highPercent", e.highPercent, 0.0f, 1.0f);
        Value meterV = ev::getProperty(opts.get(), "meter");
        if (!ev::isUndefined(meterV) && !ev::isNull(meterV)) {
            e.meter = ev::toUtf8(meterV) == "incident" ? scene::ExposureSettings::Meter::Incident
                                                       : scene::ExposureSettings::Meter::Reflected;
        }
    }
    if (e.maxEv < e.minEv) std::swap(e.minEv, e.maxEv);
    if (e.highPercent < e.lowPercent) std::swap(e.lowPercent, e.highPercent);
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setExposure(e);
    return ev::undefined();
}

Value sgSetAmbient(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float r = 0.03f, gr = 0.03f, b = 0.03f;
    if (a.size() >= 3 && ev::isNumber(a[0]) && ev::isNumber(a[1]) && ev::isNumber(a[2])) {
        r = static_cast<float>(ev::toDouble(a[0]));
        gr = static_cast<float>(ev::toDouble(a[1]));
        b = static_cast<float>(ev::toDouble(a[2]));
    } else if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        std::vector<double> col;
        if (readSceneDoubles(opts.get(), col) && col.size() >= 3) {
            r = static_cast<float>(col[0]);
            gr = static_cast<float>(col[1]);
            b = static_cast<float>(col[2]);
        } else {
            Value colV = ev::getProperty(opts.get(), "color");
            if (readSceneDoubles(colV, col) && col.size() >= 3) {
                r = static_cast<float>(col[0]);
                gr = static_cast<float>(col[1]);
                b = static_cast<float>(col[2]);
            }
        }
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) g->setAmbient(r, gr, b);
    return ev::undefined();
}

Value sgSetWind(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();

    float dx = 1.0f, dy = 0.0f, dz = 0.0f, strength = 0.0f, frequency = 1.5f;
    scene::WindFieldParams wf = g->windFieldParams();

    if (!a.empty() && isNumericList(a[0])) {
        std::vector<double> dir;
        if (readSceneDoubles(a[0], dir) && dir.size() >= 3) {
            dx = static_cast<float>(dir[0]); dy = static_cast<float>(dir[1]); dz = static_cast<float>(dir[2]);
        }
        if (a.size() >= 2 && !ev::isUndefined(a[1])) strength = static_cast<float>(ev::toDouble(a[1]));
    } else if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        std::vector<double> dir;
        if (readSceneDoubles(ev::getProperty(opts.get(), "direction"), dir) && dir.size() >= 3) {
            dx = static_cast<float>(dir[0]); dy = static_cast<float>(dir[1]); dz = static_cast<float>(dir[2]);
        }
        readOptFloat(opts.get(), "strength", strength);
        readOptFloat(opts.get(), "frequency", frequency);
        readOptClamped(opts.get(), "speed", wf.speed, 0.0f, 100.0f);
        readOptClamped(opts.get(), "gust", wf.gust, 0.0f, 10.0f);
        readOptClamped(opts.get(), "gustSpeed", wf.gustSpeed, 0.0f, 200.0f);
        readOptClamped(opts.get(), "gustScale", wf.gustScale, 1.0f, 10000.0f);
        readOptClamped(opts.get(), "drift", wf.drift, 0.0f, 3.14159265f);
    }

    g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::undefined();
    g->setWind(dx, dy, dz, strength, frequency);
    g->setWindField(wf);
    return ev::undefined();
}

Value sgWindAt(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    bool hasX = false, hasZ = false;
    double x = 0.0, z = 0.0;
    if (!a.empty() && isNumericList(a[0])) {
        std::vector<double> pts;
        if (readSceneDoubles(a[0], pts)) {
            if (!pts.empty()) { x = pts[0]; hasX = true; }
            if (pts.size() > 2) { z = pts[2]; hasZ = true; }
            else if (pts.size() > 1) { z = pts[1]; hasZ = true; }
        }
    } else if (!a.empty() && !ev::isUndefined(a[0])) {
        Value zVal = (a.size() >= 3 && !ev::isUndefined(a[2])) ? a[2] : (a.size() >= 2 ? a[1] : ev::undefined());
        if (!ev::isUndefined(zVal)) {
            const ev::Persistent zP(zVal);
            x = ev::toDouble(a[0]);
            z = ev::toDouble(zP.get());
            hasX = true;
            hasZ = true;
        }
    }
    if (!hasX || !hasZ) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.windAt: x and z are required");
    }
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !std::isfinite(x) || !std::isfinite(z)) return ev::null();
    const scene::WindSample w = scene::windAt(g->windField(), static_cast<float>(x), static_cast<float>(z));
    ev::ObjectBuilder res;
    res.set("velocity", makeSceneNumArray({w.velocity[0], w.velocity[1], w.velocity[2]}));
    res.set("gust", static_cast<double>(w.gust));
    res.set("speed", static_cast<double>(w.speed));
    return res.get();
}

Value sgWindState(Value self, std::span<const Value>) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::null();
    const float* d = g->windDirection();
    const scene::WindFieldParams& p = g->windFieldParams();
    const scene::WindFieldState s = g->windField();
    ev::ObjectBuilder res;
    res.set("direction", makeSceneNumArray({d[0], d[1], d[2]}));
    res.set("strength", static_cast<double>(g->windStrength()));
    res.set("frequency", static_cast<double>(g->windFrequency()));
    res.set("speed", static_cast<double>(p.speed));
    res.set("gust", static_cast<double>(p.gust));
    res.set("gustSpeed", static_cast<double>(p.gustSpeed));
    res.set("gustScale", static_cast<double>(p.gustScale));
    res.set("drift", static_cast<double>(p.drift));
    res.set("time", static_cast<double>(g->windTime()));
    {
        ev::ObjectBuilder now;
        now.set("direction", makeSceneNumArray({s.dirX, 0.0, s.dirZ}));
        now.set("speed", static_cast<double>(s.base));
        res.set("now", now.get());
    }
    return res.get();
}

Value sgSetFog(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    float start = 0.0f, end = 0.0f, r = 0.0f, gr = 0.0f, b = 0.0f, density = 0.0f, hFalloff = 0.0f;
    bool heightGiven = false;
    double height = 0.0;
    std::string mode;

    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value v = ev::getProperty(opts.get(), "mode");
        if (!ev::isUndefined(v)) mode = ev::toUtf8(v);

        // createMesh's colour forms: a CSS string or [r, g, b].
        float ca = 1.0f;
        parseColorValue(ev::getProperty(opts.get(), "color"), r, gr, b, ca);
        readOptFloat(opts.get(), "density", density);
        if (!readOptFloat(opts.get(), "startDistance", start)) readOptFloat(opts.get(), "start", start);
        readOptFloat(opts.get(), "end", end);
        readOptFloat(opts.get(), "heightFalloff", hFalloff);
        v = ev::getProperty(opts.get(), "height");
        if (!ev::isUndefined(v)) { heightGiven = true; height = ev::toDouble(v); }
    }

    if (heightGiven && hFalloff > 0.0f && density > 0.0f && std::isfinite(height)) {
        const double scaled = static_cast<double>(density) * std::exp(static_cast<double>(hFalloff) * height);
        density = std::isfinite(scaled) ? static_cast<float>(std::min(scaled, 1e30)) : 1e30f;
    }
    if (mode == "linear") density = 0.0f;
    if (mode == "none" || mode == "off") { density = 0.0f; end = 0.0f; }

    if (auto* g = unwrapSceneGraph(selfP.get())) {
        g->setFog(start, end, r, gr, b);
        g->setFogExp(density, hFalloff, start);
    }
    return ev::undefined();
}

Value sgSetAtmosphere(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    scene::AtmosphereParams atmo;
    atmo.enabled = true;
    if (!a.empty() && ev::isNull(a[0])) {
        atmo.enabled = false;
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setAtmosphere(atmo);
        return ev::undefined();
    }
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        auto readOpt = [&](const char* k, float& field, float lo, float hi) {
            Value v = ev::getProperty(opts.get(), k);
            if (ev::isUndefined(v) || ev::isNull(v)) return;
            double d = ev::toDouble(v);
            if (std::isfinite(d)) field = std::clamp(static_cast<float>(d), lo, hi);
        };
        auto readRgb = [&](const char* k, float* field, float lo, float hi) -> bool {
            std::vector<double> vec;
            if (!readSceneDoubles(ev::getProperty(opts.get(), k), vec) || vec.size() < 3) return false;
            if (!std::isfinite(vec[0]) || !std::isfinite(vec[1]) || !std::isfinite(vec[2])) return false;
            for (size_t i = 0; i < 3; ++i) field[i] = std::clamp(static_cast<float>(vec[i]), lo, hi);
            return true;
        };
        auto readScalarOrRgb = [&](const char* k, float* field, float lo, float hi) {
            Value v = ev::getProperty(opts.get(), k);
            if (ev::isUndefined(v) || ev::isNull(v)) return;
            if (isNumericList(v)) { readRgb(k, field, lo, hi); return; }
            double d = ev::toDouble(v);
            if (std::isfinite(d)) std::fill(field, field + 3, std::clamp(static_cast<float>(d), lo, hi));
        };

        Value enV = ev::getProperty(opts.get(), "enabled");
        if (!ev::isUndefined(enV)) atmo.enabled = ev::toBool(enV);
        readRgb("rayleigh", atmo.rayleigh, 0.0f, 1e-2f);
        readOpt("rayleighScaleHeight", atmo.scaleHeightR, 1.0f, 1e6f);

        Value mieV = ev::getProperty(opts.get(), "mie");
        if (!ev::isUndefined(mieV) && !ev::isNull(mieV)) {
            if (ev::isNumber(mieV)) {
                double d = ev::toDouble(mieV);
                if (std::isfinite(d)) std::fill(atmo.mieScattering, atmo.mieScattering + 3,
                                                std::clamp(static_cast<float>(d), 0.0f, 1e-2f));
            } else {
                std::vector<double> mv;
                if (readSceneDoubles(mieV, mv)) {
                    if (!mv.empty() && std::isfinite(mv[0]))
                        std::fill(atmo.mieScattering, atmo.mieScattering + 3, std::clamp(static_cast<float>(mv[0]), 0.0f, 1e-2f));
                    if (mv.size() >= 2 && std::isfinite(mv[1]))
                        std::fill(atmo.mieG, atmo.mieG + 3, std::clamp(static_cast<float>(mv[1]), -0.999f, 0.999f));
                }
            }
        }

        readScalarOrRgb("mieG", atmo.mieG, -0.999f, 0.999f);
        readScalarOrRgb("mieScattering", atmo.mieScattering, 0.0f, 1e-2f);
        readScalarOrRgb("mieAbsorption", atmo.mieAbsorption, 0.0f, 1e-2f);
        readOpt("mieScaleHeight", atmo.scaleHeightM, 1.0f, 1e6f);

        Value turbV = ev::getProperty(opts.get(), "turbidity");
        if (!ev::isUndefined(turbV) && !ev::isNull(turbV)) {
            double turb = ev::toDouble(turbV);
            if (std::isfinite(turb) && turb > 0.0) {
                for (int k = 0; k < 3; ++k) {
                    atmo.mieScattering[k] *= static_cast<float>(turb);
                    atmo.mieAbsorption[k] *= static_cast<float>(turb);
                }
            }
        }

        readRgb("ozone", atmo.ozone, 0.0f, 1e-2f);
        readOpt("ozoneAltitude", atmo.ozoneCenter, 0.0f, 1e7f);
        readOpt("ozoneWidth", atmo.ozoneWidth, 1.0f, 1e7f);
        readRgb("groundAlbedo", atmo.groundAlbedo, 0.0f, 1.0f);
        readOpt("planetRadius", atmo.planetRadius, 1.0f, 1e10f);
        readOpt("thickness", atmo.thickness, 1.0f, 1e9f);
        readOpt("seaLevel", atmo.seaLevel, -1e9f, 1e9f);

        std::vector<double> centerVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "planetCenter"), centerVec) && centerVec.size() >= 3 &&
            std::isfinite(centerVec[0]) && std::isfinite(centerVec[1]) && std::isfinite(centerVec[2])) {
            for (size_t k = 0; k < 3; ++k) atmo.center[k] = centerVec[k];
            atmo.centered = true;
        }

        Value sunDirV = ev::getProperty(opts.get(), "sunDirection");
        if (ev::isUndefined(sunDirV)) sunDirV = ev::getProperty(opts.get(), "sunPosition");
        std::vector<double> sdVec;
        if (readSceneDoubles(sunDirV, sdVec) && sdVec.size() >= 3 &&
            std::isfinite(sdVec[0]) && std::isfinite(sdVec[1]) && std::isfinite(sdVec[2])) {
            for (size_t k = 0; k < 3; ++k) atmo.sunDir[k] = std::clamp(static_cast<float>(sdVec[k]), -1.0f, 1.0f);
            atmo.sunDirExplicit = true;
        }

        Value sunColV = ev::getProperty(opts.get(), "sunColor");
        Value sunIntV = ev::getProperty(opts.get(), "sunIntensity");
        if (!ev::isUndefined(sunColV) || !ev::isUndefined(sunIntV)) {
            double c[3] = {1.0, 1.0, 1.0};
            std::vector<double> scVec;
            if (readSceneDoubles(sunColV, scVec) && scVec.size() >= 3) { c[0] = scVec[0]; c[1] = scVec[1]; c[2] = scVec[2]; }
            double k = (!ev::isUndefined(sunIntV) && !ev::isNull(sunIntV)) ? ev::toDouble(sunIntV) : 1.0;
            if (std::isfinite(c[0] * k) && std::isfinite(c[1] * k) && std::isfinite(c[2] * k)) {
                for (int i = 0; i < 3; ++i) atmo.sunColor[i] = std::clamp(static_cast<float>(c[i] * k), 0.0f, 1e12f);
                atmo.sunColorExplicit = true;
            }
        }
        readOpt("sunAngularRadius", atmo.sunAngularRadius, 1e-4f, 0.5f);

        std::vector<double> litVec;
        if (readSceneDoubles(ev::getProperty(opts.get(), "discLitFrom"), litVec) && litVec.size() >= 3) {
            const double n = std::sqrt(litVec[0] * litVec[0] + litVec[1] * litVec[1] + litVec[2] * litVec[2]);
            if (std::isfinite(n) && n > 1e-9)
                for (size_t k = 0; k < 3; ++k) atmo.discLitFrom[k] = static_cast<float>(litVec[k] / n);
        }
    }

    if (auto* g = unwrapSceneGraph(selfP.get())) g->setAtmosphere(atmo);
    return ev::undefined();
}

}  // namespace

HostSceneNodeCell::~HostSceneNodeCell() {
    if (wrapperGen != 0) {
        auto* map = nodeWeakMap();
        auto it = map->find(id);
        if (it != map->end() && it->second.gen == wrapperGen) {
            map->erase(it);
        }
    }
}

Value createSceneGraphValue(scene::SceneGraph* sg, dom::Element* canvas) {
    if (!sg) return ev::null();
    if (!g_sceneGraphClass.installed()) ensure3DModules();
    auto tok = sg->livenessToken();
    if (!tok) return ev::null();
    auto cell = std::make_unique<HostSceneGraphCell>();
    cell->token = std::move(tok);
    cell->canvas = canvas;
    Value val = g_sceneGraphClass.createInstance(std::move(cell));
    return ev::isObject(val) ? val : ev::null();
}

Value wrapSceneNodeValue(scene::SceneNode* node, scene::SceneGraph* graph) {
    if (!node || !graph) return ev::null();
    if (!g_sceneNodeClass.installed()) ensure3DModules();
    auto tok = graph->livenessToken();
    if (!tok) return ev::null();

    const uint32_t id = node->id();
    ev::Realm* realm = ev::currentRealm();
    const WeakRefRealmCache* wrCache = ensureWeakRefCache(realm);

    if (id != 0 && wrCache) {
        auto* map = nodeWeakMap();
        auto it = map->find(id);
        if (it != map->end() && it->second.realm == realm) {
            ev::CallResult derefRes = ev::call(wrCache->deref.get(), it->second.weakRef.get(), {});
            if (!derefRes.thrown && ev::isObject(derefRes.value)) {
                return derefRes.value;
            }
        }
    }

    auto cell = std::make_unique<HostSceneNodeCell>(
        kHostSceneNodeTag, std::move(tok), id, node, tok->destroyGeneration);
    HostSceneNodeCell* rawCell = cell.get();
    const ev::Persistent wrapped(g_sceneNodeClass.createInstance(std::move(cell)));
    if (!ev::isObject(wrapped.get())) return ev::null();

    if (id != 0 && wrCache) {
        const Value arg = wrapped.get();
        ev::CallResult wrRes = ev::construct(wrCache->weakRefCtor.get(), std::span<const Value>(&arg, 1));
        if (!wrRes.thrown && ev::isObject(wrRes.value)) {
            const uint64_t gen = ++nextWrapperGen();
            rawCell->wrapperGen = gen;
            (*nodeWeakMap())[id] = NodeWeakSlot{realm, ev::Persistent(wrRes.value), gen};
        }
    }
    return wrapped.get();
}

void installSceneApi(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "scene"));

    auto sn = ev::bindClass<HostSceneNodeCell>(true);
    sn.rawCtor(0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError(
            "bro.scene.SceneNode is not constructible: instances come from the natives that return one");
    });

    auto sg = ev::bindClass<HostSceneGraphCell>(true);
    sg.rawCtor(0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError(
            "bro.scene.SceneGraph is not constructible: instances come from the natives that return one");
    });

    sg.rawProp("root", [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return (g && g->root()) ? wrapSceneNodeValue(g->root(), g) : ev::undefined();
    });

    sg.rawProp("showLightIcons",
        [](Value self, std::span<const Value>) -> Value {
            auto* g = unwrapSceneGraph(self);
            return ev::fromBool(g && g->showLightIcons());
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (!a.empty()) if (auto* g = unwrapSceneGraph(self)) g->setShowLightIcons(ev::toBool(a[0]));
            return ev::undefined();
        });

    sg.rawProp("frustumCulling",
        [](Value self, std::span<const Value>) -> Value { auto* g = unwrapSceneGraph(self); return ev::fromBool(g ? g->frustumCulling() : true); },
        [](Value self, std::span<const Value> a) -> Value { if (!a.empty()) if (auto* g = unwrapSceneGraph(self)) g->setFrustumCulling(ev::toBool(a[0])); return ev::undefined(); });
    sg.rawProp("renderScale",
        [](Value self, std::span<const Value>) -> Value { auto* g = unwrapSceneGraph(self); return ev::fromDouble(g ? g->renderScale() : 1.0); },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            float v = static_cast<float>(ev::toDouble(a[0]));
            if (auto* g = unwrapSceneGraph(selfP.get())) g->setRenderScale(v);
            return ev::undefined();
        });
    sg.rawProp("msaa",
        [](Value self, std::span<const Value>) -> Value { auto* g = unwrapSceneGraph(self); return ev::fromDouble(g ? g->msaa() : 1); },
        [](Value self, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent selfP(self);
            int v = satCast<int>(ev::toDouble(a[0]));
            if (auto* g = unwrapSceneGraph(selfP.get())) g->setMSAA(v);
            return ev::undefined();
        });

    sg.rawMethod("createNode", 1, sgCreateNode);
    sg.rawMethod("createHtmlNode", 1, sgCreateHtmlNode);
    sg.rawMethod("createLight", 1, sgCreateLight);
    sg.rawMethod("createDecal", 1, sgCreateDecal);
    sg.rawMethod("createReflectionProbe", 1, sgCreateReflectionProbe);
    sg.rawMethod("createInteriorVolume", 1, sgCreateInteriorVolume);
    sg.rawMethod("createTween", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return (g && g->root()) ? makeTweenValue(g) : ev::undefined();
    });
    sg.rawMethod("createAnimationPlayer", 0, [](Value self, std::span<const Value>) -> Value {
        return makeClipPlayerValue(unwrapSceneGraph(self));
    });
    sg.rawMethod("createTerrain", 1, [](Value self, std::span<const Value> a) -> Value {
        return createTerrainValue(unwrapSceneGraph(self), a.empty() ? ev::undefined() : a[0]);
    });
    sg.rawMethod("createTileWorld", 1, [](Value self, std::span<const Value> a) -> Value {
        Value res = createTileWorldValue(unwrapSceneGraph(self), a.empty() ? ev::undefined() : a[0]);
        if (ev::isNull(res) || ev::isUndefined(res)) return ev::throwError("createTileWorld: invalid configuration");
        return res;
    });
    sg.rawMethod("findById", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.findById: id is required");
        const ev::Persistent selfP(self);
        int32_t id = satCast<int32_t>(ev::toDouble(a[0]));
        auto* g = unwrapSceneGraph(selfP.get());
        auto* node = g ? g->findById(static_cast<uint32_t>(id)) : nullptr;
        return node ? wrapSceneNodeValue(node, g) : ev::null();
    });
    sg.rawMethod("findByName", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.findByName: name is required");
        const ev::Persistent selfP(self);
        std::string name = ev::toUtf8(a[0]);
        auto* g = unwrapSceneGraph(selfP.get());
        auto* node = g ? g->findByName(name) : nullptr;
        return node ? wrapSceneNodeValue(node, g) : ev::null();
    });
    sg.rawMethod("destroyNode", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty() || ev::isUndefined(a[0])) return ev::throwTypeError("bro.scene.SceneGraph.prototype.destroyNode: node is required");
        auto* g = unwrapSceneGraph(self);
        auto* n = unwrapSceneNode(a[0]);
        if (g && n) g->destroyNode(n);
        return ev::undefined();
    });

    sg.rawMethod("setToneMap", 1, sgSetToneMap);
    sg.rawMethod("setExposure", 1, sgSetExposure);
    sg.rawMethod("setAmbient", 3, sgSetAmbient);
    sg.rawMethod("setWind", 2, sgSetWind);
    sg.rawMethod("windAt", 3, sgWindAt);
    sg.rawMethod("wind", 0, sgWindState);

    sg.rawMethod("setShadowQuality", 1, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent selfP(self);
        int32_t taps = 3;
        float contact = scene::SceneRenderer::kDefaultContactShadowPixels;
        if (!a.empty() && ev::isObject(a[0])) {
            Value v = ev::getProperty(a[0], "pcfTaps");
            if (!ev::isUndefined(v)) {
                taps = satCast<int32_t>(ev::toDouble(v));
                if (taps != 1 && taps != 3 && taps != 5) {
                    return ev::throwRangeError("setShadowQuality: pcfTaps is 1, 3 or 5");
                }
            }
            v = ev::getProperty(a[0], "contactShadows");
            if (!ev::isUndefined(v)) contact = static_cast<float>(ev::toDouble(v));
        }
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setShadowQuality(taps, contact);
        return ev::undefined();
    });

    sg.rawMethod("setFog", 1, sgSetFog);
    sg.rawMethod("setAtmosphere", 1, sgSetAtmosphere);

    sg.rawMethod("setStarfield", 1, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent selfP(self);
        scene::StarfieldParams s;
        // No argument is the default field; null turns it off, as {enabled: false} does.
        s.enabled = a.empty() || !ev::isNull(a[0]);
        if (!a.empty() && ev::isObject(a[0])) {
            const ev::Persistent opts(a[0]);
            Value v = ev::getProperty(opts.get(), "enabled");
            if (!ev::isUndefined(v)) s.enabled = ev::toBool(v);
            v = ev::getProperty(opts.get(), "starCount");
            if (!ev::isUndefined(v)) s.density = static_cast<float>(satCast<int32_t>(ev::toDouble(v))) / 1000.0f;
            v = ev::getProperty(opts.get(), "starSize");
            if (!ev::isUndefined(v)) s.intensity = static_cast<float>(ev::toDouble(v));
            v = ev::getProperty(opts.get(), "rotation");
            if (!ev::isUndefined(v)) s.rotation = static_cast<float>(ev::toDouble(v));
        }
        if (auto* g = unwrapSceneGraph(selfP.get())) g->setStarfield(s);
        return ev::undefined();
    });

    installSceneAttachMethods(sg);
    installSceneCameraMethods(sg, sn);
    installSceneEnvMethods(sg);
    installSceneFactoryMethods(sg);
    installSceneParticleMethods(sg, sn);
    installSceneNodeCoreMethods(sn);
    installSceneNodeAnimMethods(sn);
    installSceneNodeLightMethods(sn);
    installSceneExtraMethods(sn);
    installSceneShaderMethods(sn);
    sn.install();
    sg.install();
    if (ObjectBuilder sgProto(g_sceneGraphClass.prototype()); ev::isObject(sgProto.get())) {
        installSceneGraphAgent(sgProto);
    }
    if (ObjectBuilder snProto(g_sceneNodeClass.prototype()); ev::isObject(snProto.get())) {
        installSceneNodeAgent(snProto);
        snProto.def("attachAudioEmitter", 2, [](Value self_, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::undefined();
            const ev::Persistent self(self_);
            int handle = satCast<int>(ev::toDouble(a[0]));
            bool isVoice = a.size() >= 2 && ev::toBool(a[1]);
            auto* cell = unwrapSceneNodeCell(self.get());
            if (!cell) return ev::undefined();
            auto* n = cell->node();
            if (!n) return ev::undefined();
            bro::engine::SceneAudioSync::attachAudioEmitter(cell->token, n, handle, isVoice);
            return ev::undefined();
        });
        snProto.def("detachAudioEmitter", 0, [](Value self_, std::span<const Value>) -> Value {
            auto* cell = unwrapSceneNodeCell(self_);
            if (!cell) return ev::undefined();
            bro::engine::SceneAudioSync::detachAudioEmitter(cell->id);
            return ev::undefined();
        });
    }
    ns.set(ev::setProperty(ns.get(), "SceneNode", g_sceneNodeClass.constructor()));
    ns.set(ev::setProperty(ns.get(), "SceneGraph", g_sceneGraphClass.constructor()));
    installSceneSdfExtensions();
}
}  // namespace bro::bronze_host
