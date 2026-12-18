#pragma once

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_values.h"
#include "util/string_utils.h"
#include <limits>
#include <string>

namespace bro::bronze_host::scene_extras {

inline scene::MeshNode* meshOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::Mesh) ? static_cast<scene::MeshNode*>(n) : nullptr;
}

inline scene::InstancedMeshNode* instancedOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::InstancedMesh)
               ? static_cast<scene::InstancedMeshNode*>(n)
               : nullptr;
}

inline scene::ReflectionProbeNode* probeOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::ReflectionProbe)
               ? static_cast<scene::ReflectionProbeNode*>(n)
               : nullptr;
}

inline scene::InteriorVolumeNode* interiorVolumeOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::InteriorVolume)
               ? static_cast<scene::InteriorVolumeNode*>(n)
               : nullptr;
}

inline scene::ShapeNode* shapeOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::Shape) ? static_cast<scene::ShapeNode*>(n) : nullptr;
}

inline scene::SpriteNode* spriteOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::Sprite) ? static_cast<scene::SpriteNode*>(n) : nullptr;
}

inline scene::HtmlNode* htmlOf(scene::SceneNode* n) {
    return (n && n->type() == scene::SceneNode::Type::Html) ? static_cast<scene::HtmlNode*>(n) : nullptr;
}

inline double toNum(Value v) {
    if (ev::isNumber(v)) return ev::toDouble(v);
    if (!ev::isObject(v) && !ev::isSymbol(v)) return ev::toDouble(v);
    return std::numeric_limits<double>::quiet_NaN();
}

inline std::string toStr(Value v) {
    if (ev::isString(v)) return ev::toUtf8(v);
    if (ev::isSymbol(v)) ev::throwTypeError("Cannot convert a Symbol value to a string");
    if (ev::isObject(v)) return hostDomString(v);
    return ev::toUtf8(v);
}

// A scene colour (linear) as a CSS string (sRGB), and back: what parseHexOrCssColor reads.
inline std::string cssStringOf(bromath::Color c) {
    auto byte = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return bro::util::serializeCanvasColor(byte(bromath::clinearToSrgb(c.r)), byte(bromath::clinearToSrgb(c.g)),
                                           byte(bromath::clinearToSrgb(c.b)), byte(c.a));
}

inline bool colorOf(const char* css, bromath::Color& out) {
    if (!css) return false;
    float r, g, b, a;
    if (!parseHexOrCssColor(css, r, g, b, a)) return false;
    out = {r, g, b, a};
    return true;
}

inline void setEmissiveColorValue(scene::SceneNode* n, Value v) {
    auto* m = meshOf(n);
    auto* im = m ? nullptr : instancedOf(n);
    if (!m && !im) return;
    if (ev::isString(v)) {
        float fr, fg, fb, fa;
        if (!parseHexOrCssColor(ev::toUtf8(v), fr, fg, fb, fa)) return;
        if (m) m->setEmissiveColor(fr, fg, fb);
        else im->setEmissiveColor(fr, fg, fb);
        return;
    }
    std::vector<double> vals;
    if (!readSceneDoubles(v, vals)) return;
    const float* cur = m ? m->emissiveColor() : im->emissiveColor();
    float c[3] = {cur[0], cur[1], cur[2]};
    for (size_t i = 0; i < 3 && i < vals.size(); ++i) c[i] = static_cast<float>(vals[i]);
    if (m) m->setEmissiveColor(c[0], c[1], c[2]);
    else im->setEmissiveColor(c[0], c[1], c[2]);
}

inline void setAmbientColorValue(scene::InteriorVolumeNode* iv, Value v) {
    if (!iv) return;
    if (ev::isString(v)) {
        bromath::Color c;
        if (colorOf(ev::toUtf8(v).c_str(), c)) iv->setAmbientColor(c.r, c.g, c.b);
        return;
    }
    std::vector<double> vals;
    if (!readSceneDoubles(v, vals)) return;
    const auto& cur = iv->ambientColor();
    float c[3] = {cur.x, cur.y, cur.z};
    for (size_t i = 0; i < 3 && i < vals.size(); ++i) c[i] = static_cast<float>(vals[i]);
    iv->setAmbientColor(c[0], c[1], c[2]);
}

inline void setBillboardValue(scene::SceneNode* n, Value v) {
    if (!n) return;
    std::string s = toStr(v);
    if (s == "ylock" || s == "yLock" || s == "y-lock") {
        n->setBillboardMode(scene::SceneNode::BillboardMode::YLock);
    } else {
        n->setBillboardMode(scene::SceneNode::BillboardMode::Full);
    }
}


inline Value arg0(std::span<const Value> args) { return args.empty() ? ev::undefined() : args[0]; }

void installSceneExtraOps(ev::ClassBinding<HostSceneNodeCell>& sn);

} // namespace bro::bronze_host::scene_extras
