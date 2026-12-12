#include "scene/vulkan/frame/scene_targets.h"

#include "scene/vulkan/frame/scene_vk_depth.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "util/log.h"

#include <algorithm>

namespace bro::scene::vk {

bool SceneTargets::setup(SceneVkDevice& device, SceneVkAllocator& allocator) {
    device_ = device.device();
    sceneDevice_ = &device;

    const VkPhysicalDeviceLimits& limits = device.context().deviceProperties().limits;
    supportedSamples_ = limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts;

    VkPhysicalDeviceDepthStencilResolveProperties resolve{};
    resolve.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES;
    VkPhysicalDeviceProperties2 props{};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props.pNext = &resolve;
    vkGetPhysicalDeviceProperties2(device.physicalDevice(), &props);
    supportedDepthResolve_ = resolve.supportedDepthResolveModes;
    depthResolve_ = depth::resolveNearest(supportedDepthResolve_);

    (void)allocator;
    return true;
}

void SceneTargets::cleanup(SceneVkAllocator& allocator) { destroyFrameImages(allocator); }

VkSampleCountFlagBits SceneTargets::supportedSamples(int requested) const {
    for (VkSampleCountFlagBits c : {VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_2_BIT}) {
        if (requested >= static_cast<int>(c) && (supportedSamples_ & c)) return c;
    }
    return VK_SAMPLE_COUNT_1_BIT;
}

TargetFormat SceneTargets::hdrTarget(bool gbuffer) const {
    TargetFormat t;
    t.color[0] = kHdrFormat;
    t.colorCount = 1;
    if (gbuffer) {
        for (uint32_t i = 0; i < kGBufferCount; ++i) t.color[i] = kGBufferFormats[i];
        t.colorCount = kGBufferCount;
    }
    t.depth = kDepthFormat;
    t.samples = samples_;
    return t;
}

bool SceneTargets::createSampled(SceneVkAllocator& allocator, SceneVkImage& out, VkFormat format,
                                 VkImageUsageFlags usage, bool nearest, bool output) {
    const VkImageAspectFlags aspect = format == kDepthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    if (!allocator.createImage(output ? outputWidth_ : width_, output ? outputHeight_ : height_, format, usage | VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out, 1, VK_SAMPLE_COUNT_1_BIT, aspect)) {
        return false;
    }
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    info.minFilter = info.magFilter;
    info.mipmapMode = nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    out.sampler = allocator.device().sampler(info);
    return out.sampler != VK_NULL_HANDLE;
}

bool SceneTargets::createAttachment(SceneVkAllocator& allocator, SceneVkImage& out, VkFormat format,
                                    VkImageUsageFlags usage, VkSampleCountFlagBits samples) {
    const VkImageAspectFlags aspect = format == kDepthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    return allocator.createImage(width_, height_, format, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out, 1,
                                 samples, aspect);
}

void SceneTargets::destroyFrameImages(SceneVkAllocator& allocator) {
    for (SceneVkImage* img : {&hdr, &hdrMsaa, &depth, &depthMsaa, &depthSnapshot, &colorSnapshot,
                              &dofHdr, &postLdr, &ldr}) {
        allocator.destroyImage(*img);
    }
    for (uint32_t i = 0; i < kGBufferCount; ++i) {
        allocator.destroyImage(gbuffer[i]);
        allocator.destroyImage(gbufferMsaa[i]);
    }
}

bool SceneTargets::ensure(SceneVkAllocator& allocator, uint32_t width, uint32_t height,
                          uint32_t outputWidth, uint32_t outputHeight, VkSampleCountFlagBits samples,
                          bool hdrOutput) {
    if (valid() && width == width_ && height == height_ && outputWidth == outputWidth_ &&
        outputHeight == outputHeight_ && samples == samples_ && hdrOutput == hdrOutput_)
        return false;

    destroyFrameImages(allocator);
    width_ = width;
    height_ = height;
    outputWidth_ = outputWidth;
    outputHeight_ = outputHeight;
    samples_ = samples;
    hdrOutput_ = hdrOutput;

    constexpr VkImageUsageFlags kColor = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    constexpr VkImageUsageFlags kDepthUse = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    bool ok = createSampled(allocator, hdr, kHdrFormat, kColor | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false) &&
              createAttachment(allocator, depth, kDepthFormat,
                               kDepthUse | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_SAMPLE_COUNT_1_BIT) &&
              createSampled(allocator, depthSnapshot, kDepthFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT, true) &&
              createSampled(allocator, colorSnapshot, kHdrFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT, false) &&
              createSampled(allocator, dofHdr, kHdrFormat, kColor, false, true) &&
              createSampled(allocator, postLdr, ldrFormat(), kColor, false, true) &&
              createSampled(allocator, ldr, ldrFormat(), kColor | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, true);
    if (ok) depth.sampler = depthSnapshot.sampler;
    // (Read back by texel, so their samplers are nearest: the flags are integers.)
    for (uint32_t i = 0; ok && i < kGBufferCount; ++i) {
        ok = createSampled(allocator, gbuffer[i], kGBufferFormats[i], kColor, true);
    }
    if (ok && msaa()) {
        ok = createAttachment(allocator, hdrMsaa, kHdrFormat, kColor, samples) &&
             createAttachment(allocator, depthMsaa, kDepthFormat, kDepthUse | VK_IMAGE_USAGE_SAMPLED_BIT, samples);
        // (The deferred light reads the G-buffer and depth sample by sample.)
        for (uint32_t i = 0; ok && i < kGBufferCount; ++i) {
            ok = createAttachment(allocator, gbufferMsaa[i], kGBufferFormats[i], kColor | VK_IMAGE_USAGE_SAMPLED_BIT,
                                  samples);
        }
    }
    if (!ok) {
        LOG_ERROR("SceneTargets: Failed creating the frame targets (%ux%u, %d samples)", width, height,
                  static_cast<int>(samples));
        destroyFrameImages(allocator);
    }
    return true;
}

}  // namespace bro::scene::vk
