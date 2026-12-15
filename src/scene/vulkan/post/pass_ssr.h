#pragma once

// Screen-space reflections on the opaque surfaces, drawn full-screen into the
// HDR scope (at the scene's sample count) after decals, before anything blended.
// Ray-marches the depth snapshot along the view ray reflected about the
// G-buffer's shading normal and mixes the hit's colour from the colour
// snapshot over the surface by its reflectance (the alpha the mesh shaders
// write when SSR is on); sky pixels are left alone. While the temporal pass
// gathers renders, each render's ray is drawn from the roughness's lobe and
// its first step offset, so the gathered image is the blurred reflection.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

namespace bro::scene::vk {

class PassSSR final : public ScenePass {
public:
    const char* name() const override { return "ssr"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu& gpu) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

private:
    /// post/postfx.bk's SsrUBO.
    struct Uniforms {
        float proj[16];
        float invProj[16];
        float view[16];
        float params1[4];   // perspective, maxDistance, steps, thickness
        float params2[4];   // intensity, edgeFade
        float params3[4];   // frame index, temporal, width, height
    };

    SceneVkDevice* device_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    PipelineVariants pipelines_;
};

}  // namespace bro::scene::vk
