#pragma once

// The bounce light: the light the scene's surfaces send onto each other.
//
// A clipmap of voxels about the eye (kLevels levels of kVoxels a side, each
// level's voxels twice the last's, the first SceneRenderer::bounceVoxel())
// holds the light leaving the surfaces the frame has seen and how solid
// each voxel is, and probes in it (one every 4 voxels, kProbes a side) hold
// the light reaching them as L1 spherical harmonics. lighting/bounce.bk has
// the two compute stages (bounce_gather, bounce_probes); common/lighting.bk's
// bounce_light reads the probes for every lit surface (lighting::ambient),
// in place of the occluders' guessed sunlit share.
//
// The frame's deferred light (PassDeferredLight) stores each surface's
// leaving light, before the air, at half resolution (leaving()); then
// PassBounce gathers it into the voxels and updates an eighth of the probes.
// What the surfaces send out includes the bounce they received, so a light
// bounces again each frame. The frame's lighting reads the probes as the
// last update left them, through the window that update used (published).
//
// Windows move with the eye in steps of 4 voxels; storage is toroidal (a
// voxel or probe at its world cell modulo the window), so a step moves
// nothing, and what it brings in starts empty.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <bromath/vec.h>

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::scene::vk {

struct SceneLightingUniforms;

class SceneBounce {
public:
    static constexpr int kLevels = 4;
    static constexpr int kVoxels = 64;
    static constexpr int kProbes = kVoxels / 4;
    static constexpr int kProbeWords = 4;   // vec4s a probe (lighting.bk's BOUNCE_PROBE_WORDS)

    /// One level's window: its least voxel, in world voxels of its size.
    struct Window {
        int64_t origin[3] = {0, 0, 0};
        double size = 0.0;
    };

    bool setup(SceneVkAllocator& allocator);
    void cleanup(SceneVkAllocator& allocator);
    /// The leaving light's image for a width x height target (half each way).
    bool ensure(SceneVkAllocator& allocator, uint32_t width, uint32_t height);

    SceneVkImage& leaving() { return leaving_; }
    const SceneVkBuffer& voxels() const { return voxels_; }
    const SceneVkBuffer& probes() const { return probes_; }

    /// The windows a frame about `eye` gathers into, voxels `voxel` m.
    static void windowsFor(const bromath::Vec3& eye, float voxel, Window out[kLevels]);
    /// The windows the probes were last updated in (none yet: false).
    bool published() const { return published_; }
    const Window* publishedWindows() const { return windows_; }
    void publish(const Window windows[kLevels]);
    /// Forget what is held (the voxel size changed): the next update starts empty.
    void reset() { published_ = false; }

    /// The lighting block's bounce members: the probes as last updated,
    /// `intensity` (0: none).
    void fillLighting(SceneLightingUniforms& light, const bromath::Vec3& eye, float intensity) const;

private:
    SceneVkBuffer voxels_;
    SceneVkBuffer probes_;
    SceneVkImage leaving_;
    Window windows_[kLevels];
    bool published_ = false;
};

/// Gathers the frame's leaving light into the voxels and updates an eighth
/// of the probes (after PassDeferredLight).
class PassBounce final : public ScenePass {
public:
    const char* name() const override { return "bounce"; }
    bool setup(SceneGpu& gpu) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline gather_ = VK_NULL_HANDLE;
    VkPipeline probes_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    float voxel_ = 0.0f;   // the voxel size the held light was gathered at
};

}  // namespace bro::scene::vk
