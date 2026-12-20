#pragma once

// Gaussian splats drawn as a surface (GaussianSplatNode::setOpaque): solid
// discs, the nearest in each pixel, with nothing sorted or blended.
// PassOpaqueSplatRaster rasterises every such node's splats in a compute
// shader into one 64-bit word a pixel (opaque_splat_raster.bk); PassOpaqueSplat
// then shades each node's pixels into the G-buffer, with their depth, beside
// the opaque meshes (opaque_splat.bk), so they are lit, shadowed, reflected
// and temporally antialiased as those are. Splats too wide for the compute
// stage are drawn as quads there.
//
// A held cloud goes up in chunks (GaussianSplatNode::solid), culled and
// thinned a chunk at a time; a bound buffer's splats are each looked at.
// Every render rasterises: the projection carries the jitter.

#include "scene/vulkan/draw/node_motion.h"
#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bro::scene {
class GaussianSplatNode;
}

namespace bro::scene::vk {

class PassOpaqueSplat final : public ScenePass {
public:
    const char* name() const override { return "opaque-splats"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu& gpu) override;
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) override;
    void cleanup(SceneGpu& gpu) override;

    /// PassOpaqueSplatRaster's, outside the raster scope.
    void raster(SceneFrame& frame);

private:
    /// common/splats.bk's Drawn.
    struct Drawn {
        float model[16];
        float view[16];
        float proj[16];
        float then[16];
        uint32_t size[4];
        uint32_t a[4];
        float b[4];
    };
    struct Splats {
        SceneVkBuffer rows;       // a held cloud's (a bound buffer is read where it is)
        SceneVkBuffer chunks;
        SceneVkBuffer wide;       // the splats left to the quads, this render
        SceneVkBuffer wideArgs;   // and the draw of them
        uint32_t count = 0;       // in `rows`
        uint64_t uploaded = 0;    // the node's sourceGeneration in `rows`
    };
    /// One node this render, from the raster to its draws.
    struct Draw {
        const Splats* splats;
        VkBuffer rows;
        uint32_t count;
        VkDescriptorBufferInfo ubo;
    };

    bool uploadCloud(Splats& s, const GaussianSplatNode& node);
    bool reserveWide(Splats& s, uint32_t count);
    void destroy(Splats& s);

    SceneVkDevice* device_ = nullptr;
    SceneVkAllocator* allocator_ = nullptr;
    VkDescriptorSetLayout rasterSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout rasterLayout_ = VK_NULL_HANDLE;
    VkPipeline rasterPipe_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    VkShaderModule wideVs_ = VK_NULL_HANDLE;
    VkShaderModule wideFs_ = VK_NULL_HANDLE;
    PipelineVariants pipelines_;
    SceneVkBuffer seen_;          // the nearest splat of each pixel
    std::unordered_map<uint32_t, Splats> splats_;
    std::vector<Draw> draws_;
    NodeMotion motion_;
    std::vector<float> then_;
};

/// The compute half, run before the opaque surfaces' scope opens.
class PassOpaqueSplatRaster final : public ScenePass {
public:
    explicit PassOpaqueSplatRaster(PassOpaqueSplat& splats) : splats_(splats) {}

    const char* name() const override { return "opaque-splat-raster"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override { return splats_.active(frame); }
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}

private:
    PassOpaqueSplat& splats_;
};

}  // namespace bro::scene::vk
