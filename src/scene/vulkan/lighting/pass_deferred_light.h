#pragma once

// The opaque surfaces' light. The opaque passes (PassOpaque, PassVoxelDag,
// PassOpaqueLate) write the G-buffer (SceneTargets::gbuffer,
// common/gbuffer.bk) instead of lighting each fragment; this pass then lights
// every covered sample of the HDR colour from it, full-screen, with
// lighting/deferred.bk: direct light from the sun, local lights and shadows,
// the ambient and reflections taken down by the material's occlusion and the
// screen-space ambient occlusion (PassSSAO), emission, then the fog. The sky
// the environment drew keeps its samples (depth test NOT_EQUAL the far plane).
//
// A pixel drawn with a reflection probe's lighting set keeps that probe's
// slot in its flags (SceneFrame::probeSlotNodes); the pass draws once a slot,
// each with its probe's lighting set, each lighting only its slot's pixels.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

namespace bro::scene::vk {

class PassSSAO;

class PassDeferredLight final : public ScenePass {
public:
    explicit PassDeferredLight(PassSSAO& ssao) : ssao_(ssao) {}

    const char* name() const override { return "deferred-light"; }
    bool setup(SceneGpu& gpu) override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    PassSSAO& ssao_;
    SceneVkDevice* device_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    PipelineVariants pipelines_;
};

}  // namespace bro::scene::vk
