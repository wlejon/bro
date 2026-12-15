#pragma once

// Hybrid Per-Pixel Glossy & Mirror RT Reflections (PassRtReflections).
//
// Runs right after PassRtGi and before PassDeferredLight whenever VK_KHR_ray_query
// is active and SceneRayWorld has a valid TLAS:
//   - Smooth pixels (roughness <= 0.20): full-res ray_query (razor-sharp mirrors)
//   - Glossy pixels (0.20 < roughness < 0.72): half-res checkerboard VNDF GGX ray_query
//   - Rough pixels (roughness >= 0.72): zero rays (deferred blends smoothly to RT GI)

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::scene::vk {

class PassRtGi;

class PassRtReflections final : public ScenePass {
public:
    static void prefetch(bool rayQuery);

    explicit PassRtReflections(PassRtGi& gi) : gi_(gi) {}

    const char* name() const override { return "rt-reflections"; }
    bool setup(SceneGpu& gpu) override;
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

    /// Full-res denoised specular reflection radiance + blend weight in .a (RGBA16F, GENERAL).
    const SceneVkImage& output() const { return reflOut_; }

private:
    bool ensurePipelines(SceneGpu& gpu);
    bool ensureTargets(SceneGpu& gpu, uint32_t width, uint32_t height);

    PassRtGi& gi_;
    SceneVkDevice* device_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline tracePipe_ = VK_NULL_HANDLE;
    VkPipeline denoisePipe_ = VK_NULL_HANDLE;
    bool pipelinesFailed_ = false;

    SceneVkImage reflRaw_;
    SceneVkImage reflHist_[2];
    SceneVkImage reflOut_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t curSlot_ = 0;
};

}  // namespace bro::scene::vk
