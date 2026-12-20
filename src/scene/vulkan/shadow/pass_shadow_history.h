#pragma once

// What each pixel's surfaces had of the sun's still shadow last render, so
// that a change in it fades in rather than pops.
//
// The still shadow is the cached pages' (shadow_pages.h): what does not move.
// It changes only as pages are drawn (a finer page taking over from the
// coarser one read in its place) and as the sun's next clipmap is shown in
// the last one's stead, neither of which a shadow in the world does: so the
// deferred light (lighting/deferred.bk) eases each surface from what it had
// to what is looked up now, over kFade seconds of scene time, and a surface
// come into view takes what is looked up, as every surface does in another
// render of the same moment (scene time standing still). What moves, and the
// contact march (which sees what moves and what does not alike), is
// multiplied in after, as it is this render, never held: held, the shadow
// under a wing or a foot trails behind it.
//
// A pixel keeps two surfaces (the two it may be lit as), each its shadow and
// its distance from the eye: 16-bit float, rgba (shadow, distance, shadow,
// distance), distance 0 for none. A surface finds itself in last render's
// image by the camera's motion, by the distance.
//
//   PassShadowHistory  clears the render's image ahead of the deferred light,
//                      which stores into it, and keeps the camera it is of.

#include "scene/vulkan/frame/scene_pass.h"

#include <bromath/mat.h>
#include <bromath/vec.h>

#include <vulkan/vulkan.h>

#include <array>

namespace bro::scene::vk {

class PassShadowHistory final : public ScenePass {
public:
    static constexpr float kFade = 0.14f;   // s: the ease's time constant

    const char* name() const override { return "shadow:history"; }
    bool setup(SceneGpu&) override { return true; }
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

    /// This render's image, and last render's.
    SceneVkImage& now(const SceneFrame& frame) const;
    SceneVkImage& last(const SceneFrame& frame) const;
    /// This render's block for the deferred light (deferred.bk's
    /// ShadowHistory), once recorded.
    VkDescriptorBufferInfo block() const { return block_; }

private:
    struct Uniforms {
        float prevViewProj[16];   // last render's camera-relative clip
        float eyeDelta[4];        // xyz: this render's eye - last render's; w: 1 with a history
        float blend[4];           // x: this render's share
    };

    mutable SceneVkImage images_[2];
    VkDescriptorBufferInfo block_{};
    bool have_ = false;
    uint32_t lastIndex_ = 0;
    double lastTime_ = 0.0;
    bromath::Mat4 prevViewProj_;
    bromath::Vec3 prevEye_{0.0f, 0.0f, 0.0f};
    std::array<double, 3> prevOrigin_{0.0, 0.0, 0.0};
};

}  // namespace bro::scene::vk
