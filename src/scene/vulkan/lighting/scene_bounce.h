#pragma once

// The bounce light: the light the scene's surfaces send onto each other.
//
// A clipmap of voxels about the eye (kLevels levels of kVoxels a side, each
// level's voxels twice the last's, the first SceneRenderer::bounceVoxel())
// holds what the surfaces the frame has seen are: how solid each voxel is,
// its normal, albedo and sky visibility, the share of the sun reaching it,
// and its own light (emission, and the light lights other than the sun give
// it). Every frame each voxel is lit again by the sun and sky as they are
// then and by the bounce the probes hold, and probes in it (one every 4
// voxels, kProbes a side) gather the light the voxels send as L1 spherical
// harmonics. lighting/bounce.bk has the compute stages (bounce_gather,
// bounce_relight, bounce_probes); common/lighting.bk's bounce_light reads
// the probes for every lit surface (ambient::ambient), in place of the
// occluders' guessed sunlit share.
//
// The frame's deferred light (PassDeferredLight) stores the light each
// surface sends of its own (gbuffer::Lit's own) at half resolution (own());
// then PassBounce gathers it and the G-buffer into the voxels, relights them and
// updates an eighth of the probes. A voxel sends its albedo's share of the
// light reaching it, the bounce included, so light bounces again each frame
// and what is gone (the sun at night) dies away a bounce at a time. The
// frame's lighting reads the probes as the last update left them, through
// the window that update used (published).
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
    static constexpr int kVoxelWords = 4;   // vec4s a voxel (bounce.bk's VOXEL_WORDS)
    static constexpr int kProbes = kVoxels / 4;
    static constexpr int kProbeWords = 4;   // vec4s a probe (lighting.bk's BOUNCE_PROBE_WORDS)

    /// One level's window: its least voxel, in world voxels of its size.
    struct Window {
        int64_t origin[3] = {0, 0, 0};
        double size = 0.0;
    };

    bool setup(SceneVkAllocator& allocator);
    void cleanup(SceneVkAllocator& allocator);
    /// The own light's image for a width x height target (half each way).
    bool ensure(SceneVkAllocator& allocator, uint32_t width, uint32_t height);

    /// The light the surfaces send of their own and the share of the sun
    /// reaching them, as the deferred light stores it (GENERAL).
    SceneVkImage& own() { return own_; }
    const SceneVkBuffer& voxels() const { return voxels_; }
    const SceneVkBuffer& probes() const { return probes_; }

    /// The windows a frame about `absEye` (f64 world or frame-local position) gathers into, voxels `voxel` m.
    static void windowsFor(const double absEye[3], float voxel, Window out[kLevels]);
    /// The windows the probes were last updated in (none yet: false).
    bool published() const { return published_; }
    const Window* publishedWindows() const { return windows_; }
    void publish(const Window windows[kLevels]);
    /// Forget what is held (the voxel size changed): the next update starts empty.
    void reset() { published_ = false; }

    /// Watches the sun and sky (the frame's lighting block, sceneLighting):
    /// the voxels follow them every frame, but a probe is traced again only
    /// every 8th update, so for a few frames after a sharp change (day to
    /// night) the surfaces would read the light as it was. When they change
    /// by more than twice, or the sky's alone does (counted from a twentieth
    /// of all of it: a dark sky under a high sun), every probe is traced for
    /// the next kCatchUp
    /// updates, the bounce settling a bounce an update. And the faster the
    /// sun turns, the less of what they saw of it the voxels keep (sunLooks).
    void follow(const SceneLightingUniforms& light);
    /// Whether this update traces every probe (and counts one off).
    bool catchingUp() const { return catchUp_ > 0; }
    bool justJumped() const { return catchUp_ == kCatchUp; }
    void caughtUp() {
        if (catchUp_ > 0) --catchUp_;
        sunLooks_ = sunLooks_ + 0.125f < kSunLooks ? sunLooks_ + 0.125f : kSunLooks;
    }
    static constexpr int kCatchUp = 4;
    /// The looks before this update's that a voxel's share of the sun may
    /// keep: as many as the sun took to turn kSunTurn (none after a jump),
    /// and once it slows one more every 8 updates, so what was seen before
    /// the sun's shadow pages were drawn anew goes too.
    float sunLooks() const { return static_cast<float>(static_cast<int>(sunLooks_)); }
    static constexpr float kSunLooks = 63.0f;
    static constexpr float kSunTurn = 0.035f;   // radians

    /// The lighting block's bounce members: the probes as last updated,
    /// `intensity` (0: none), about `absEye` (f64).
    void fillLighting(SceneLightingUniforms& light, const double absEye[3], float intensity) const;

private:
    SceneVkBuffer voxels_;
    SceneVkBuffer probes_;
    SceneVkImage own_;
    Window windows_[kLevels];
    bool published_ = false;
    float level_ = 0.0f;   // the sun and sky's light, as follow() last saw it
    float sky_ = 0.0f;     // the sky's alone
    int catchUp_ = 0;
    float sun_[3] = {0.0f, 0.0f, 0.0f};   // the sun's direction, as follow() last saw it
    float sunLooks_ = kSunLooks;
};

/// Gathers the frame's records into the voxels, relights them, and updates
/// an eighth of the probes (after PassDeferredLight).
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
    VkPipeline relight_ = VK_NULL_HANDLE;
    VkPipeline probes_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    float voxel_ = 0.0f;   // the voxel size the held light was gathered at
    uint32_t frameNodeId_ = 0;   // the bounce frame node id the held light was gathered in
};

}  // namespace bro::scene::vk
