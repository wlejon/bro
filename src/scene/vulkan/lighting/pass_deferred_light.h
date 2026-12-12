#pragma once

// The scene's light. The opaque passes (PassOpaque, PassVoxelDag,
// PassOpaqueLate) and the decals write the G-buffer (SceneTargets::gbuffer,
// common/gbuffer.bk) instead of lighting each fragment; then every covered
// pixel is lit from it, full-screen, by lighting/deferred.bk (gbuffer::light:
// direct light from the sun, local lights and shadows, the ambient and
// reflections taken down by the material's occlusion and the screen-space
// ambient occlusion, emission, then the air). A pixel at the far plane keeps
// the sky drawn before.
//
//   SceneDeferredLight  the lighting draw, into whatever target is open:
//                       the frame's HDR scope (PassDeferredLight), a
//                       reflection probe's face (PassReflectionProbe).
//                       With MSAA it reads the multisampled G-buffer and
//                       depth (the depth attached read-only, HdrScope::
//                       readOnlyDepth): a pixel of one surface lit once, an
//                       edge's samples each lit and averaged.
//   PassDeferredLight   the frame's. A pixel drawn with a reflection probe's
//                       lighting set keeps that probe's slot in its flags
//                       (SceneFrame::probeSlotNodes); the pass draws once a
//                       slot, each with its probe's lighting set, each
//                       lighting only its slot's pixels.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <span>

namespace bro::scene::vk {

class PassShadowHistory;
class PassSSAO;
class PassRtGi;
class PassRtReflections;
class SceneDefaults;

class SceneDeferredLight {
public:
    struct Inputs {
        VkImageView gbuffer[SceneTargets::kGBufferLit] = {};
        VkImageView depth = VK_NULL_HANDLE;   // sampled; the far plane is the sky
        /// The G-buffer and depth are multisampled (the target's samples):
        /// lit sample by sample at edges, the depth also attached read-only.
        bool multisampled = false;
        /// The frame's light alone (a probe's face has none of these, and is
        /// not multisampled). Where it stores the light its surfaces send of
        /// their own, for the bounce light (SceneBounce::own, in GENERAL).
        VkImageView own = VK_NULL_HANDLE;
        /// And the surfaces' still shadow last render, this render's image of
        /// it (in GENERAL) and the block of both (PassShadowHistory).
        VkImageView shadowsLast = VK_NULL_HANDLE;
        VkImageView shadowsNow = VK_NULL_HANDLE;
        VkDescriptorBufferInfo shadowsBlock{};
        VkImageView ao = VK_NULL_HANDLE;      // the SSAO's visibility, or none
        float aoIntensity = 0.0f;
        /// The single-sample depth the sun's contact shadows march over, and
        /// the march's length in pixels; none, or 0, for no contact shadows.
        VkImageView contactDepth = VK_NULL_HANDLE;
        float contactPixels = 0.0f;
        VkDescriptorSet cameraSet = VK_NULL_HANDLE;
        /// By probe slot: [0] the view's own lighting set, then each probe's.
        std::span<const VkDescriptorSet> lightingSets;
        /// Optional hardware ray-query RT inputs (Set 3 of deferred_rt.bk).
        VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
        VkImageView rtGi = VK_NULL_HANDLE;     // GENERAL layout
        VkImageView rtSpec = VK_NULL_HANDLE;   // GENERAL layout
        float rtGiScale = 0.0f;
        float rtSpecScale = 0.0f;
    };

    /// Its stages begun on the compile pool (prefetchKernelStage), before the
    /// scene's setup compiles anything: the lighting's are the slowest a
    /// scene has, and its first frame waits for them.
    static void prefetch(bool rayQuery);
    bool setup(SceneVkDevice& device, SceneDefaults& defaults);
    void cleanup(SceneVkDevice& device);
    /// Light into the open target (`target`: its formats; a depth
    /// attachment, when it has one, skips the far plane's samples early).
    void record(VkCommandBuffer cmd, const TargetFormat& target, const Inputs& in);

private:
    SceneVkDevice* device_ = nullptr;
    SceneDefaults* defaults_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout rtSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout rtLayout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    VkShaderModule fsMs_ = VK_NULL_HANDLE;       // deferred_ms_frag, on first use
    VkShaderModule fsInject_ = VK_NULL_HANDLE;   // deferred_inject_frag, on first use
    // deferred_rt_inject_frag and deferred_rt_ms_frag: compiled on the compile
    // pool (seconds, cold), the frame lit without ray queries until they are
    // in, unless it waits (pipeline_async::async()).
    VkShaderModule fsRtInject_ = VK_NULL_HANDLE;
    VkShaderModule fsRtMs_ = VK_NULL_HANDLE;
    VkShaderModule rtStage(bool ms);
    PipelineVariants pipelines_;
};

class PassDeferredLight final : public ScenePass {
public:
    PassDeferredLight(PassSSAO& ssao, PassShadowHistory& shadows,
                      PassRtGi* rtGi = nullptr, PassRtReflections* rtRefl = nullptr)
        : ssao_(ssao), shadows_(shadows), rtGi_(rtGi), rtRefl_(rtRefl) {}

    const char* name() const override { return "deferred-light"; }
    bool setup(SceneGpu&) override { return true; }
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}

private:
    PassSSAO& ssao_;
    PassShadowHistory& shadows_;
    PassRtGi* rtGi_ = nullptr;
    PassRtReflections* rtRefl_ = nullptr;
};

}  // namespace bro::scene::vk
