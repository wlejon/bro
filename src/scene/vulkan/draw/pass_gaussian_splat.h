#pragma once

// Gaussian splats: every visible splat node, its splats re-sorted back to
// front when the camera has moved enough, drawn as screen-space ellipses
// (premultiplied, depth-tested, no depth write) into the HDR scope. A node's
// sorted instance data lives in a device-local buffer rewritten only on a
// re-sort, keyed by node id and dropped when the node is destroyed.

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <unordered_map>

namespace bro::scene {
class GaussianSplatNode;
}

namespace bro::scene::vk {

class PassGaussianSplat final : public ScenePass {
public:
    const char* name() const override { return "splats"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu& gpu) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) override;
    void cleanup(SceneGpu& gpu) override;

    /// Called by PassGaussianSplatSort (outside dynamic rendering) to GPU-sort
    /// external splat buffers into per-node 14-float vertex-input instance buffers.
    void recordGpuSorts(SceneFrame& frame);

private:
    /// draw/gaussian_splat.bk's SplatUBO.
    struct Uniforms {
        float model[16];
        float view[16];
        float proj[16];
        float focal[2];
        float viewport[2];
    };
    struct SortPush {
        uint32_t count = 0;
        uint32_t paddedCount = 0;
        uint32_t j = 0;
        uint32_t k = 0;
        float axis[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    };
    struct Instances {
        SceneVkBuffer buffer;
        size_t capacity = 0;
        SceneVkBuffer keyBuf;
        SceneVkBuffer idxBuf;
        uint32_t sortCap = 0;
    };

    void drawNode(SceneFrame& frame, VkPipeline pipeline, GaussianSplatNode& node);

    SceneVkDevice* device_ = nullptr;
    SceneVkAllocator* allocator_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    PipelineVariants pipelines_;
    SceneVkBuffer quad_;
    // GPU compute sort & scatter pipelines (draw/gaussian_splat_sort.bk)
    VkDescriptorSetLayout sortSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout sortPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline sortInitPipe_ = VK_NULL_HANDLE;
    VkPipeline sortStepPipe_ = VK_NULL_HANDLE;
    VkPipeline sortScatterPipe_ = VK_NULL_HANDLE;
    std::unordered_map<uint32_t, Instances> instances_;
};

/// Compute pre-pass running immediately before PassGaussianSplat (outside HDR
/// dynamic rendering) when any visible GaussianSplatNode uses an external GPU buffer.
class PassGaussianSplatSort final : public ScenePass {
public:
    explicit PassGaussianSplatSort(PassGaussianSplat& splats) : splats_(splats) {}

    const char* name() const override { return "splat-sort"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame&, PassIO&) const override {}
    void record(SceneFrame& frame) override;
    void releaseNodes(SceneGpu&, std::span<const uint32_t>) override {}
    void cleanup(SceneGpu&) override {}

private:
    PassGaussianSplat& splats_;
};

}  // namespace bro::scene::vk
