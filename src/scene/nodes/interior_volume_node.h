#pragma once

#include "scene/scene_node.h"

#include <bromath/vec.h>

#include <vector>

namespace bro::scene {

/// Axis-aligned / oriented interior enclosure volume (unit box [-0.5, 0.5]^3
/// in local space, matching ReflectionProbeNode and DecalNode: node `scale` IS
/// the world-space [width, height, depth] extent).
///
/// Attenuates outdoor sky SH irradiance and optionally outdoor sun inside the
/// volume while adding warm interior ambient fill. Couples to GPU incident
/// auto-exposure when `affectExposure` is true.
class InteriorVolumeNode : public SceneNode {
public:
    enum class Shape : uint8_t { Box = 0, Cylinder = 1, Ellipsoid = 2 };

    explicit InteriorVolumeNode(const std::string& name = "");

    Type type() const override { return Type::InteriorVolume; }

    Shape shape() const { return shape_; }
    void setShape(Shape s) { shape_ = s; }

    /// Local-space "up" direction for interior deck hemisphere lighting & exposure
    /// (transformed to world space via the node's world rotation). Default +Y.
    const bromath::Vec3& localUp() const { return localUp_; }
    void setLocalUp(const bromath::Vec3& u);
    bromath::Vec3 worldUp() const;

    float skyVisibility() const { return skyVisibility_; }
    void setSkyVisibility(float v);

    float sunVisibility() const { return sunVisibility_; }
    void setSunVisibility(float v);

    const bromath::Vec3& ambientColor() const { return ambientColor_; }
    void setAmbientColor(const bromath::Vec3& c) { ambientColor_ = c; }
    void setAmbientColor(float r, float g, float b) { ambientColor_ = {r, g, b}; }

    float ambientIntensity() const { return ambientIntensity_; }
    void setAmbientIntensity(float v) { ambientIntensity_ = v < 0.0f ? 0.0f : v; }

    /// Inward fade margin from box faces in world units. 0 = hard boundary.
    float blendDistance() const { return blendDistance_; }
    void setBlendDistance(float d) { blendDistance_ = d < 0.0f ? 0.0f : d; }

    /// Daylight through windows in the sides: `windowShare` (0..1) of the
    /// fill comes in at the box's sides and falls off inward, e-folding over
    /// `windowDepth` metres: the fill is (1 + share) at a side, (1 - share)
    /// deep inside. 0 depth: uniform.
    float windowDepth() const { return windowDepth_; }
    void setWindowDepth(float d) { windowDepth_ = d < 0.0f ? 0.0f : d; }
    float windowShare() const { return windowShare_; }
    void setWindowShare(float s) { windowShare_ = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s); }

    int priority() const { return priority_; }
    void setPriority(int p) { priority_ = p; }

    bool affectExposure() const { return affectExposure_; }
    void setAffectExposure(bool on) { affectExposure_ = on; }

private:
    float skyVisibility_ = 0.05f;
    float sunVisibility_ = 1.0f;
    bromath::Vec3 ambientColor_{1.0f, 0.90f, 0.76f};
    float ambientIntensity_ = 0.0f;
    float blendDistance_ = 1.0f;
    float windowDepth_ = 0.0f;
    float windowShare_ = 0.0f;
    int priority_ = 0;
    bool affectExposure_ = true;
    Shape shape_ = Shape::Box;
    bromath::Vec3 localUp_{0.0f, 1.0f, 0.0f};
};

struct InteriorEnclosureSample {
    float skyVisibility = 1.0f;
    float sunVisibility = 1.0f;
    bromath::Vec3 ambient{0.0f, 0.0f, 0.0f};
    bromath::Vec3 up{0.0f, 1.0f, 0.0f};
    float weight = 0.0f;
};

/// Evaluates sorted interior enclosure volumes (highest priority / smallest
/// volume first) at `worldPos`, matching GPU `eval_enclosure` in local_lighting.bk.
InteriorEnclosureSample evaluateInteriorEnclosures(const std::vector<const InteriorVolumeNode*>& sortedVolumes,
                                                   const bromath::Vec3& worldPos,
                                                   bool exposureOnly = false);

}  // namespace bro::scene
