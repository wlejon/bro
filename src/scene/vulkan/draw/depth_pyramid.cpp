#include "scene/vulkan/draw/depth_pyramid.h"

#include "render/vulkan_util.h"
#include "scene/vulkan/draw/kernel_pipeline.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"

#include "depth_pyramid.bk.src.h"

namespace bro::scene::vk {

namespace {
// depth_pyramid.bk's PyramidUBO.
struct PyramidUniforms {
    uint32_t a[4];   // the source's width and height, the level's
    uint32_t b[4];   // the source level's first word, the level's
};
}  // namespace

bool DepthPyramid::setup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxAnisotropy = 1.0f;
    sampler_ = gpu.device.sampler(si);
    if (!sampler_) return false;
    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    setLayout_ = b.build(dev);
    if (!setLayout_) return false;
    layout_ = kernelPipelineLayout(dev, {setLayout_});
    if (!layout_) return false;
    first_ = kernelComputePipeline(dev, layout_, "draw/depth_pyramid.bk", kBkDepthPyramidSrc, "pyramid_first");
    next_ = kernelComputePipeline(dev, layout_, "draw/depth_pyramid.bk", kBkDepthPyramidSrc, "pyramid_next");
    return first_ && next_;
}

void DepthPyramid::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    gpu.device.defer([dev, p0 = first_, p1 = next_, lay = layout_, set = setLayout_] {
        if (p0) destroyScenePipeline(dev, p0, nullptr);
        if (p1) destroyScenePipeline(dev, p1, nullptr);
        if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
        if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
    });
    gpu.allocator.destroyBuffer(buffer_);
    first_ = next_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
}

bool DepthPyramid::reserve(SceneGpu& gpu) {
    if (!first_ || !next_ || !gpu.targets.depth.isValid() || gpu.targets.width() == 0 || gpu.targets.height() == 0)
        return false;
    width_ = (gpu.targets.width() + 1) / 2;
    height_ = (gpu.targets.height() + 1) / 2;
    levels_ = 0;
    VkDeviceSize words = 0;
    for (uint32_t w = width_, h = height_;; w = (w + 1) / 2, h = (h + 1) / 2) {
        words += VkDeviceSize(w) * h;
        ++levels_;
        if (w <= 1 && h <= 1) break;
    }
    if (buffer_.buffer && buffer_.size >= words * 4) return true;
    gpu.allocator.destroyBuffer(buffer_);
    return gpu.allocator.createBuffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer_);
}

bool DepthPyramid::build(SceneFrame& frame) {
    SceneGpu& gpu = frame.gpu;
    VkCommandBuffer cmd = frame.cmd;
    uint32_t sw = gpu.targets.width(), sh = gpu.targets.height();
    uint32_t w = width_, h = height_;
    uint32_t src = 0, dst = 0;
    for (uint32_t level = 0; level < levels_; ++level) {
        const PyramidUniforms u{{sw, sh, w, h}, {src, dst, 0, 0}};
        const VkDescriptorBufferInfo ubo = gpu.device.frameUniform(&u, sizeof(u));
        VkDescriptorSet set = gpu.device.frameSet(setLayout_);
        if (!ubo.buffer || !set) return false;
        SceneVkDescriptorWriter wr;
        wr.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
        wr.writeImage(1, gpu.targets.depth.view, sampler_);
        wr.writeBuffer(2, buffer_.buffer, buffer_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        wr.updateSet(gpu.device.device(), set);
        // Each level reads the one before it (the first, last frame's reads done).
        render::cmdBufferBarrier(cmd, buffer_.buffer, 0, buffer_.size, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, level == 0 ? first_ : next_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
        src = dst;
        dst += w * h;
        sw = w;
        sh = h;
        w = (w + 1) / 2;
        h = (h + 1) / 2;
    }
    render::cmdBufferBarrier(cmd, buffer_.buffer, 0, buffer_.size, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT);
    return true;
}

}  // namespace bro::scene::vk
