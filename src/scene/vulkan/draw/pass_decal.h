#pragma once

// Projected decals: each DecalNode's unit box is rasterised (back faces, so
// a camera inside the box still sees it) and every covered pixel whose
// opaque surface lies inside the box (reconstructed from the depth snapshot)
// takes the decal's albedo as its base colour and its emission into the
// G-buffer, in renderPriority order, after the opaque surfaces and before
// the deferred light: a decal is lit, shadowed and reflected as the surface
// under it is.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::scene::vk {

class PassDecal final : public ScenePass {
public:
    const char* name() const override { return "decals"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu& gpu) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    /// draw/decal.bk's DecalPush.
    struct alignas(16) Push {
        float model[16];
        float invModel[16];
        float modulate[4];   // rgb tint, a = opacity
        float decalUp[4];    // xyz unit up, w = emission strength
        float fades[4];      // upper, lower, normal
        int32_t flags[4];    // has albedo, has emission, multisampled depth
    };

    SceneVkDevice* device_ = nullptr;
    VkDescriptorSetLayout materialLayout_ = VK_NULL_HANDLE;   // depth, albedo, emission
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    SceneVkBuffer cube_;   // 36 vertices of the unit box
    PipelineVariants pipelines_;
};

}  // namespace bro::scene::vk
