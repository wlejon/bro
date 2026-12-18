#pragma once

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/host_values.h"
#include <string>
#include <vector>

namespace bro::bronze_host::scene_factory {

inline float optFloat(Value obj, const char* key, float def) {
    Value v = ev::getProperty(obj, key);
    return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
}

template <typename Fn>
void optNum(Value obj, const char* key, Fn&& fn) {
    if (Value v = ev::getProperty(obj, key); ev::isNumber(v)) fn(static_cast<float>(ev::toDouble(v)));
}

template <typename Fn>
void optFlag(Value obj, const char* key, Fn&& fn) {
    if (Value v = ev::getProperty(obj, key); !ev::isUndefined(v)) fn(ev::toBool(v));
}

inline bool hasProp(Value obj, const char* key) {
    return !ev::isUndefined(ev::getProperty(obj, key));
}

inline std::vector<std::string> objectKeys(Value objIn) {
    const Rooted obj(objIn);
    const Rooted objCtor(ev::globalValue("Object").value);
    const Rooted keysFn(ev::getProperty(objCtor, "keys"));
    Value arg = obj;
    ev::CallResult r = ev::call(keysFn, objCtor, std::span<const Value>(&arg, 1));
    std::vector<std::string> out;
    if (r.thrown || !ev::isObject(r.value)) return out;
    const Rooted arr(r.value);
    Value lenV = ev::getProperty(arr, "length");
    const int32_t n = ev::isNumber(lenV) ? std::max(0, satCast<int32_t>(ev::toDouble(lenV))) : 0;
    out.reserve(static_cast<size_t>(n));
    for (int32_t i = 0; i < n; ++i) {
        out.push_back(ev::toUtf8(ev::getElement(arr, static_cast<uint32_t>(i))));
    }
    return out;
}

template <typename Fn>
void withRgbaTexture(Value texIn, Fn&& fn) {
    const Rooted tex(texIn);
    if (!ev::isObject(tex)) return;
    Value wV = ev::getProperty(tex, "width");
    Value hV = ev::getProperty(tex, "height");
    if (!ev::isNumber(wV) || !ev::isNumber(hV)) return;
    const int w = satCast<int>(ev::toDouble(wV));
    const int h = satCast<int>(ev::toDouble(hV));
    auto info = ev::typedArrayInfo(ev::getProperty(tex, "data"));
    if (info && w > 0 && h > 0 && info.byteLength >= static_cast<size_t>(w) * static_cast<size_t>(h) * 4) {
        fn(w, h, info.data);
    }
}

template <typename NodeT>
void applyTexMaps(NodeT* node, Value opts) {
    withRgbaTexture(ev::getProperty(opts, "texture"),
                    [&](int w, int h, const uint8_t* p) { node->setBaseColorTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "normalTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setNormalTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "metallicRoughnessTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setMetallicRoughnessTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "occlusionTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setOcclusionTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "emissiveTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setEmissiveTexture(w, h, p); });
}

inline void applyPosOpt(scene::SceneNode* node, Value opts) {
    std::vector<double> vec;
    if (readSceneDoubles(ev::getProperty(opts, "position"), vec) && vec.size() >= 3 &&
        std::isfinite(vec[0]) && std::isfinite(vec[1]) && std::isfinite(vec[2])) {
        node->setPosition(static_cast<float>(vec[0]), static_cast<float>(vec[1]), static_cast<float>(vec[2]));
    }
}

inline void applyNodeColor(scene::SceneNode* n, Value v) {
    float r = 1, g = 1, b = 1, a = 1;
    std::vector<double> d;
    bool ok = ev::isString(v) ? parseColorValue(v, r, g, b, a)
                              : (readSceneDoubles(v, d) && d.size() >= 3 &&
                                 (r = static_cast<float>(d[0]), g = static_cast<float>(d[1]),
                                  b = static_cast<float>(d[2]),
                                  a = d.size() >= 4 ? static_cast<float>(d[3]) : 1.0f, true));
    if (!ok) return;
    switch (n->type()) {
        case scene::SceneNode::Type::Light:
            static_cast<scene::LightNode*>(n)->setColor(r, g, b);
            break;
        case scene::SceneNode::Type::Mesh:
            static_cast<scene::MeshNode*>(n)->setColor(r, g, b, a);
            break;
        case scene::SceneNode::Type::InstancedMesh:
            static_cast<scene::InstancedMeshNode*>(n)->setColor(r, g, b, a);
            break;
        case scene::SceneNode::Type::Shape:
            static_cast<scene::ShapeNode*>(n)->setFillColor(bromath::Color{r, g, b, a});
            break;
        default:
            break;
    }
}


void applyNodeOpts(scene::SceneNode* node, Value optsIn, scene::SceneGraph* g = nullptr);
void installSceneFxFactoryMethods(ev::ClassBinding<HostSceneGraphCell>& sg);

} // namespace bro::bronze_host::scene_factory
