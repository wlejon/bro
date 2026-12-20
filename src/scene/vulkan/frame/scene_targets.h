#pragma once

// The frame's shared images. Every pass reaches them through SceneGpu, and
// the frame graph tracks their layouts (SceneVkImage::currentLayout) as the
// passes declare how they use them.
//
//   hdr / hdrMsaa            the HDR scene colour (RGBA16F). With MSAA the
//                            passes draw into hdrMsaa and every scope resolves
//                            into hdr, which is what later passes sample.
//   gbuffer / gbufferMsaa    the opaque surfaces' G-buffer (common/gbuffer.bk),
//                            the opaque scope's attachments in place of the
//                            HDR colour; PassDeferredLight lights the HDR
//                            colour from them (with MSAA, from gbufferMsaa
//                            and depthMsaa sample by sample). MSAA resolves
//                            them too: averaged, the flags sample 0's.
//   depth / depthMsaa        scene depth; the MSAA depth resolves to the
//                            nearest sample (depth::resolveNearest). The
//                            shadow pages' marking pass samples depth.
//   depthSnapshot            sampleable copy of the opaque depth (decals,
//                            soft particles, SSAO, SSR, depth of field).
//   colorSnapshot            sampleable copy of the lit opaque colour, which
//                            SSR reflects.
//   dofHdr                   hdr seen through a lens (PassDoF).
//   postLdr, ldr             the post chain; ldr is the frame's output.
//
// The shadow pages' pool and scratch target are not frame-sized: they are
// SceneShadowPages' (vulkan/shadow/scene_shadow_pages.h).

#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>

namespace bro::scene::vk {

class SceneTargets {
public:
    static constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
    /// The post chain's output (postLdr, ldr): 8-bit sRGB, or with HDR output
    /// (SceneRenderer::setHdrOutput) RGBA16F holding BT.2100 PQ.
    static constexpr VkFormat kSdrOutputFormat = VK_FORMAT_R8G8B8A8_UNORM;
    static constexpr VkFormat kHdrOutputFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    // The G-buffer's attachments, by output location (common/gbuffer.bk).
    static constexpr uint32_t kGBufferCount = 7;
    static constexpr uint32_t kGBufferLit = 6;      // the first ones, which the lighting reads
    static constexpr uint32_t kGBufferMotion = 6;   // PassTemporal's
    static constexpr VkFormat kGBufferFormats[kGBufferCount] = {
        VK_FORMAT_R16G16B16A16_SFLOAT,   // emissive, alpha
        VK_FORMAT_R8G8B8A8_SRGB,         // base colour, occlusion
        VK_FORMAT_R16G16B16A16_SFLOAT,   // normal, sky normal (octahedral)
        VK_FORMAT_R8G8B8A8_UNORM,        // metallic, roughness, sun / sky visibility
        VK_FORMAT_R8G8B8A8_UNORM,        // occluder sun, sun diffuse, subsurface, shade
        VK_FORMAT_R16_UINT,              // flags, probe slot
        VK_FORMAT_R16G16_SFLOAT,         // the surface's own motion over the target
    };

    bool setup(SceneVkDevice& device, SceneVkAllocator& allocator);
    void cleanup(SceneVkAllocator& allocator);

    /// The highest sample count at or below `requested` that the device
    /// renders colour and depth at (Apple GPUs stop at 4).
    VkSampleCountFlagBits supportedSamples(int requested) const;

    /// (Re)allocate the frame-sized images for `width` x `height` at
    /// `samples`, and the post chain's for an output of `outputWidth` x
    /// `outputHeight` (the same, or larger with temporal upsampling), the
    /// output HDR (PQ) or not. Returns true when anything was
    /// recreated (the passes then get resize()); false with valid() false on
    /// failure.
    bool ensure(SceneVkAllocator& allocator, uint32_t width, uint32_t height, uint32_t outputWidth,
                uint32_t outputHeight, VkSampleCountFlagBits samples, bool hdrOutput);
    bool hdrOutput() const { return hdrOutput_; }
    VkFormat ldrFormat() const { return hdrOutput_ ? kHdrOutputFormat : kSdrOutputFormat; }
    /// Bytes a pixel of ldr.
    uint32_t ldrBytes() const { return hdrOutput_ ? 8u : 4u; }
    bool valid() const { return hdr.isValid() && depth.isValid() && ldr.isValid(); }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    /// The post chain's size (postLdr, ldr).
    uint32_t outputWidth() const { return outputWidth_; }
    uint32_t outputHeight() const { return outputHeight_; }
    VkSampleCountFlagBits samples() const { return samples_; }
    bool msaa() const { return samples_ != VK_SAMPLE_COUNT_1_BIT; }
    VkResolveModeFlagBits depthResolve() const { return depthResolve_; }

    /// The HDR scope's attachment formats: the colour, or (the opaque
    /// scope's) the G-buffer.
    TargetFormat hdrTarget(bool gbuffer = false) const;
    /// Whether a target is the opaque scope's G-buffer.
    static bool isGBuffer(const TargetFormat& t) {
        return t.colorCount == kGBufferCount && t.color[kGBufferCount - 1] == kGBufferFormats[kGBufferCount - 1];
    }

    // Drawn into by the HDR scope (the MSAA images when msaa()).
    SceneVkImage& hdrDrawn() { return msaa() ? hdrMsaa : hdr; }
    SceneVkImage& gbufferDrawn(uint32_t i) { return msaa() ? gbufferMsaa[i] : gbuffer[i]; }
    SceneVkImage& depthDrawn() { return msaa() ? depthMsaa : depth; }

    SceneVkImage hdr, hdrMsaa;
    SceneVkImage gbuffer[kGBufferCount], gbufferMsaa[kGBufferCount];
    SceneVkImage depth, depthMsaa;
    SceneVkImage depthSnapshot;
    SceneVkImage colorSnapshot;
    SceneVkImage dofHdr;
    SceneVkImage postLdr;
    SceneVkImage ldr;

private:
    void destroyFrameImages(SceneVkAllocator& allocator);
    bool createSampled(SceneVkAllocator& allocator, SceneVkImage& out, VkFormat format,
                       VkImageUsageFlags usage, bool nearest, bool output = false);
    bool createAttachment(SceneVkAllocator& allocator, SceneVkImage& out, VkFormat format,
                          VkImageUsageFlags usage, VkSampleCountFlagBits samples);

    VkDevice device_ = VK_NULL_HANDLE;
    SceneVkDevice* sceneDevice_ = nullptr;
    VkSampleCountFlags supportedSamples_ = VK_SAMPLE_COUNT_1_BIT;
    VkResolveModeFlags supportedDepthResolve_ = 0;
    VkResolveModeFlagBits depthResolve_ = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t outputWidth_ = 0;
    uint32_t outputHeight_ = 0;
    VkSampleCountFlagBits samples_ = VK_SAMPLE_COUNT_1_BIT;
    bool hdrOutput_ = false;
};

}  // namespace bro::scene::vk
