#include "scene/nodes/interior_volume_node.h"

#include <bromath/mat.h>

#include <algorithm>
#include <cmath>

namespace bro::scene {

namespace {

float clamp01(float x) {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

float smoothstep01(float edge0, float edge1, float x) {
    if (edge1 <= edge0) return x >= edge1 ? 1.0f : 0.0f;
    const float t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

}  // namespace

InteriorVolumeNode::InteriorVolumeNode(const std::string& name)
    : SceneNode(name) {
    setScale(10.0f, 10.0f, 10.0f);
}

void InteriorVolumeNode::setSkyVisibility(float v) {
    skyVisibility_ = clamp01(v);
}

void InteriorVolumeNode::setSunVisibility(float v) {
    sunVisibility_ = clamp01(v);
}

void InteriorVolumeNode::setLocalUp(const bromath::Vec3& u) {
    const float len = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    if (len > 1e-6f) {
        localUp_ = {u.x / len, u.y / len, u.z / len};
    } else {
        localUp_ = {0.0f, 1.0f, 0.0f};
    }
}

bromath::Vec3 InteriorVolumeNode::worldUp() const {
    const bromath::Mat4& wm = worldMatrix();
    // Transform localUp by the pure rotation (normalize each basis column so
    // non-uniform box/cylinder/ellipsoid scale doesn't tilt the up vector).
    auto normCol = [&](int c) -> bromath::Vec3 {
        const float x = wm.at(0, c), y = wm.at(1, c), z = wm.at(2, c);
        const float l = std::sqrt(x * x + y * y + z * z);
        return l > 1e-6f ? bromath::Vec3{x / l, y / l, z / l} : bromath::Vec3{c == 0 ? 1.0f : 0.0f, c == 1 ? 1.0f : 0.0f, c == 2 ? 1.0f : 0.0f};
    };
    const bromath::Vec3 cx = normCol(0);
    const bromath::Vec3 cy = normCol(1);
    const bromath::Vec3 cz = normCol(2);
    bromath::Vec3 u{
        cx.x * localUp_.x + cy.x * localUp_.y + cz.x * localUp_.z,
        cx.y * localUp_.x + cy.y * localUp_.y + cz.y * localUp_.z,
        cx.z * localUp_.x + cy.z * localUp_.y + cz.z * localUp_.z,
    };
    const float l = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    return l > 1e-6f ? bromath::Vec3{u.x / l, u.y / l, u.z / l} : bromath::Vec3{0.0f, 1.0f, 0.0f};
}

InteriorEnclosureSample evaluateInteriorEnclosures(const std::vector<const InteriorVolumeNode*>& sortedVolumes,
                                                   const bromath::Vec3& worldPos,
                                                   bool exposureOnly) {
    float accSky = 0.0f;
    float accSun = 0.0f;
    bromath::Vec3 accAmb{0.0f, 0.0f, 0.0f};
    bromath::Vec3 accUp{0.0f, 0.0f, 0.0f};
    float accW = 0.0f;

    for (const InteriorVolumeNode* v : sortedVolumes) {
        if (!v) continue;
        if (exposureOnly && !v->affectExposure()) continue;

        const bromath::Mat4& wm = v->worldMatrix();
        const bromath::Mat4 inv = bromath::minverse(wm);
        const bromath::Vec3 lp{
            inv.at(0, 0) * worldPos.x + inv.at(0, 1) * worldPos.y + inv.at(0, 2) * worldPos.z + inv.at(0, 3),
            inv.at(1, 0) * worldPos.x + inv.at(1, 1) * worldPos.y + inv.at(1, 2) * worldPos.z + inv.at(1, 3),
            inv.at(2, 0) * worldPos.x + inv.at(2, 1) * worldPos.y + inv.at(2, 2) * worldPos.z + inv.at(2, 3),
        };
        auto axisLen = [&](int col) {
            return std::sqrt(wm.at(0, col) * wm.at(0, col) +
                             wm.at(1, col) * wm.at(1, col) +
                             wm.at(2, col) * wm.at(2, col));
        };
        const float sx = axisLen(0), sy = axisLen(1), sz = axisLen(2);
        float dmin = 0.0f;
        float sideDist = 0.0f;
        const InteriorVolumeNode::Shape shape = v->shape();
        if (shape == InteriorVolumeNode::Shape::Cylinder) {
            const float dRad = (0.5f - std::sqrt(lp.x * lp.x + lp.z * lp.z)) * std::min(sx, sz);
            const float dY = (0.5f - std::fabs(lp.y)) * sy;
            dmin = std::min(dRad, dY);
            sideDist = std::max(dRad, 0.0f);
        } else if (shape == InteriorVolumeNode::Shape::Ellipsoid) {
            const float r = std::sqrt(lp.x * lp.x + lp.y * lp.y + lp.z * lp.z) * 2.0f;
            dmin = (1.0f - r) * 0.5f * std::min({sx, sy, sz});
            sideDist = std::max(dmin, 0.0f);
        } else {
            const float ex = (0.5f - std::fabs(lp.x)) * sx;
            const float ey = (0.5f - std::fabs(lp.y)) * sy;
            const float ez = (0.5f - std::fabs(lp.z)) * sz;
            dmin = std::min({ex, ey, ez});
            sideDist = std::max(std::min(ex, ez), 0.0f);
        }
        if (dmin <= 0.0f) continue;

        const float blend = v->blendDistance();
        const float w = blend > 0.0f ? smoothstep01(0.0f, blend, dmin) : 1.0f;
        const float contrib = w * (1.0f - accW);
        accSky += v->skyVisibility() * contrib;
        accSun += v->sunVisibility() * contrib;
        const bromath::Vec3 wu = v->worldUp();
        accUp = accUp + bromath::Vec3{wu.x * contrib, wu.y * contrib, wu.z * contrib};
        const bromath::Vec3 ac = v->ambientColor();
        float through = 1.0f;
        if (v->windowDepth() > 0.0f)
            through = 1.0f + v->windowShare() * (2.0f * std::exp(-sideDist / v->windowDepth()) - 1.0f);
        const float ai = v->ambientIntensity() * through;
        accAmb = accAmb + bromath::Vec3{ac.x * ai * contrib, ac.y * ai * contrib, ac.z * ai * contrib};
        accW += contrib;
        if (accW >= 0.9999f) {
            accW = 1.0f;
            break;
        }
    }

    InteriorEnclosureSample out;
    out.skyVisibility = accSky + (1.0f - accW);
    out.sunVisibility = accSun + (1.0f - accW);
    out.ambient = accAmb;
    const bromath::Vec3 u{accUp.x, accUp.y + (1.0f - accW), accUp.z};
    const float ul = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    out.up = ul > 1e-4f ? bromath::Vec3{u.x / ul, u.y / ul, u.z / ul} : bromath::Vec3{0.0f, 1.0f, 0.0f};
    out.weight = accW;
    return out;
}

}  // namespace bro::scene
