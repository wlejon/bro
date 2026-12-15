#pragma once

// Leak-Free World-Space Spatial-Hash ReSTIR Diffuse GI (PassRtGi).
//
// Runs after PassDecal / PassSSAO and before PassDeferredLight whenever
// VK_KHR_ray_query is active and SceneRayWorld has a valid TLAS:
//   1. rt_gi_trace         : half-res rotating 2x2 hardware ray_query trace
//   2. rt_gi_cache_resolve : merges per-frame atomic cache sums into EMA cells
//   3. rt_gi_denoise       : full-res plane-distance + normal bilateral + temporal reprojection
//   4. rt_gi_bounce_probes : populates SceneBounce::probes() L1-SH for translucent layers/volumes

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <bromath/mat.h>

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::scene::vk {

class PassRtGi final : public ScenePass {
public:
    static void prefetch(bool rayQuery);

    const char* name() const override { return "rt-gi"; }
    bool setup(SceneGpu& gpu) override;
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

    /// Full-res denoised diffuse indirect radiance (RGBA16F, GENERAL layout).
    const SceneVkImage& output() const { return giOut_; }

    /// History state shared with PassRtReflections (valid after PassRtGi::record for the same frame).
    const SceneVkImage& prevDepth() const { return prevDepth_[prevSlot_]; }
    const SceneVkImage& prevNormal() const { return prevNormal_[prevSlot_]; }
    const bromath::Mat4& prevViewProj() const { return prevViewProjUsed_; }
    const float* eyeDelta() const { return eyeDeltaUsed_; }
    bool hasHistory() const { return hasHistoryUsed_; }
    float jumpState() const { return jumpStateUsed_; }

private:
    bool ensurePipelines(SceneGpu& gpu);
    bool ensureTargets(SceneGpu& gpu, uint32_t width, uint32_t height);

    SceneVkDevice* device_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline tracePipe_ = VK_NULL_HANDLE;
    VkPipeline resolvePipe_ = VK_NULL_HANDLE;
    VkPipeline denoisePipe_ = VK_NULL_HANDLE;
    VkPipeline probesPipe_ = VK_NULL_HANDLE;
    bool pipelinesFailed_ = false;

    SceneVkImage giRaw_;
    SceneVkImage giHist_[2];
    SceneVkImage giOut_;
    SceneVkImage prevDepth_[2];
    SceneVkImage prevNormal_[2];
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t curSlot_ = 0;
    uint32_t prevSlot_ = 1;

    bool hasHistory_ = false;
    bromath::Mat4 prevViewProj_{};
    double prevAbsEye_[3] = {0.0, 0.0, 0.0};

    // Snapshot of the frame's reprojection inputs for PassRtReflections
    bromath::Mat4 prevViewProjUsed_{};
    float eyeDeltaUsed_[3] = {0.0f, 0.0f, 0.0f};
    bool hasHistoryUsed_ = false;
    float jumpStateUsed_ = 0.0f;
};

}  // namespace bro::scene::vk
