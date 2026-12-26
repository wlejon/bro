#pragma once

#include "scene/scene_node.h"

#include <memory>

namespace bro::render {
class ComputeBuffer;
}

namespace bro::scene {

/// A light source in the scene graph. LightNodes do not produce geometry;
/// SceneGraph collects every visible LightNode each frame and uploads a
/// compact array into the mesh shader for forward PBR lighting.
///
/// Three types:
///   Directional — infinite-distance light with only a direction
///                 (sun, moon). Uses `direction`.
///   Point       — omni-directional emitter at the node's world position.
///                 Uses `range` for smooth distance falloff.
///   Spot        — directional cone from the node's world position. Uses
///                 `direction`, `range`, and the inner/outer cone angles
///                 for smooth angular falloff.
///
/// `intensity` is linear radiance multiplier (pre-tonemap). Sensible
/// defaults: directional ~3.0 (sun), point ~20 (candle-bright room
/// accent), spot ~40 (stage spot).
class LightNode : public SceneNode {
public:
    enum class Kind : uint8_t { Directional, Point, Spot };

    explicit LightNode(const std::string& name = "");

    Type type() const override { return Type::Light; }

    Kind kind() const { return kind_; }
    void setKind(Kind k) { kind_ = k; }

    /// World-space direction for Directional and Spot lights. Does not need
    /// to be unit length; normalized on upload. Ignored for Point.
    const bromath::Vec3& direction() const { return direction_; }
    void setDirection(const bromath::Vec3& d) { direction_ = d; }

    /// Linear RGB in 0-1. Multiplied by `intensity` at shade time.
    const bromath::Vec3& color() const { return color_; }
    void setColor(const bromath::Vec3& c) { color_ = c; }
    void setColor(float r, float g, float b) { color_ = {r, g, b}; }

    float intensity() const { return intensity_; }
    void setIntensity(float i) { intensity_ = i; }

    /// Distance cutoff for Point and Spot lights, in world units. Fragments
    /// beyond `range` receive zero contribution; attenuation smoothly falls
    /// to zero in the outer portion of the range. Ignored for Directional.
    float range() const { return range_; }
    void setRange(float r) { range_ = r; }

    /// Spot cone angles in radians (half-angle from central axis).
    /// innerAngle: fully-lit cone. outerAngle: outer edge of falloff (total
    /// cone). Must satisfy 0 <= innerAngle <= outerAngle <= pi/2.
    float innerAngle() const { return innerAngle_; }
    float outerAngle() const { return outerAngle_; }
    void setInnerAngle(float a) { innerAngle_ = a; }
    void setOuterAngle(float a) { outerAngle_ = a; }
    void setCone(float inner, float outer) { innerAngle_ = inner; outerAngle_ = outer; }

    bool castsShadow() const { return castsShadow_; }
    void setCastsShadow(bool b) { castsShadow_ = b; }

    /// A spot or point light's radius (m): the size of what gives the light,
    /// which its shadows' penumbra is as wide as. 0 (the default) is a point,
    /// its shadows' edges the filter's alone. The sun's is setAtmosphere's
    /// sunAngularRadius.
    float radius() const { return radius_; }
    void setRadius(float r) { radius_ = r > 0.0f ? r : 0.0f; }

    /// Extra constant depth bias added to the shadow comparison reference
    /// value, in light-clip [0,1] depth space, on top of the renderer's own
    /// texel-scaled slope bias. Default 0: the automatic bias is sized from
    /// the shadow texel the fit produced, so it stays "about a texel" at any
    /// scale, where a fixed clip-space constant was a metre over a kilometre
    /// depth range and nothing over a metre. Negative values are allowed.
    float shadowBias() const { return shadowBias_; }
    void setShadowBias(float b) { shadowBias_ = b; }

    /// Extra world-space distance (m) shadow-receiving fragments are pushed
    /// along their normal before sampling the shadow map, on top of the
    /// renderer's own texel-proportional offset (larger at grazing
    /// incidence). Default 0: a fixed length is nothing in a landscape and
    /// takes the shadow from under anything about its own size.
    float shadowNormalBias() const { return shadowNormalBias_; }
    void setShadowNormalBias(float b) { shadowNormalBias_ = b; }

    /// How far from the camera a directional light's shadow reaches (m): the
    /// shadow fades out over its last tenth, and nothing past it asks for
    /// shadow pages. 0 = as far as the sun's clipmap reaches.
    float shadowDistance() const { return shadowDistance_; }
    void setShadowDistance(float d) { shadowDistance_ = d > 0.0f ? d : 0.0f; }

    /// What is over the scene between a directional light and the ground
    /// (clouds): the share of its light passed at each cell of a map lying
    /// level at `altitude`, looked up along the light. Past the map's edge,
    /// and over its altitude, all of it passes.
    struct Cover {
        std::shared_ptr<render::ComputeBuffer> buffer;   // width * height floats, rows along z
        int width = 0;
        int height = 0;
        float cell = 1.0f;                  // metres a cell
        double origin[2] = {0.0, 0.0};      // the world x, z of the map's least corner
        double altitude = 0.0;              // the world y it lies at
    };
    const Cover& cover() const { return cover_; }
    void setCover(Cover c) { cover_ = std::move(c); }

private:
    Cover cover_;
    Kind kind_ = Kind::Directional;
    bromath::Vec3 direction_{0.0f, -1.0f, 0.0f};
    bromath::Vec3 color_{1.0f, 1.0f, 1.0f};
    float intensity_ = 1.0f;
    float range_ = 10.0f;
    float innerAngle_ = 0.35f;  // ~20 deg
    float outerAngle_ = 0.52f;  // ~30 deg
    bool castsShadow_ = false;
    float radius_ = 0.0f;
    float shadowBias_ = 0.0f;
    float shadowNormalBias_ = 0.0f;
    float shadowDistance_ = 0.0f;
};

} // namespace bro::scene
