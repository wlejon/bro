#pragma once

// The farthest depth under each texel of the camera's depth, level upon level
// in one buffer (shaders/draw/depth_pyramid.bk; common/pyramid.bk asks it).
// Each pass that leaves out what the surfaces hide has its own, of the depth
// at its place in the frame: PassDrawCounts' late cull (instances) and
// PassGaussianSplat's projection (blended splats).

#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::scene::vk {

struct SceneFrame;
struct SceneGpu;

class DepthPyramid {
public:
    bool setup(SceneGpu& gpu);
    void cleanup(SceneGpu& gpu);

    /// Room for the frame targets' pyramid, its shape below. False: none to be had.
    bool reserve(SceneGpu& gpu);
    /// The pyramid of the depth as it stands, which the pass samples
    /// (PassIO::sample); then for compute shaders to read.
    bool build(SceneFrame& frame);

    VkBuffer buffer() const { return buffer_.buffer; }
    /// The first level's width and height, and the levels.
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t levels() const { return levels_; }

private:
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline first_ = VK_NULL_HANDLE;
    VkPipeline next_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    SceneVkBuffer buffer_;
    uint32_t width_ = 0, height_ = 0, levels_ = 0;
};

}  // namespace bro::scene::vk
