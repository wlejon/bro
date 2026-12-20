#pragma once

// Gaussian splats, all of it on the GPU: every visible splat node's splats
// projected to their ellipses on screen, coloured for the eye and culled
// (gaussian_splat_project.bk), those left sorted far to near by a radix sort
// (gaussian_splat_sort.bk), and drawn as quads (gaussian_splat.bk):
// premultiplied, depth-tested, no depth write, into the HDR scope.
//
// The projection and the sort are kept from render to render and done again
// only when the view, the node or its splats have changed; the temporal
// antialiasing's jitter is put on at the draw, so a still view sorts once.
// A bound buffer whose writes cannot be seen (shared with another API) is
// taken to change every render.
//
// Of a large cloud, the splats the surfaces hide are left out before the
// sort (depth_pyramid.h). Such a sort is good for its own render only, as
// what hides them may move: if the next has nothing new it sorts the whole
// cloud once, and keeps that.

#include "scene/vulkan/draw/depth_pyramid.h"
#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <unordered_map>

namespace bro::render {
class ComputeWriteWatch;
}

namespace bro::scene {
class GaussianSplatNode;
}

namespace bro::scene::vk {

struct SceneView;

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

    /// PassGaussianSplatSort's, outside the raster scope: the projections and
    /// sorts this render needs, plus FP32 offscreen accumulation when supported.
    void prepare(SceneFrame& frame);
    void accumulate(SceneFrame& frame);
    /// Whether any cloud is large enough to ask the depth what hides it.
    bool asksDepth(const SceneFrame& frame) const;

private:
    /// gaussian_splat_project.bk's ProjectUBO.
    struct Projection {
        float model[16];
        float view[16];
        float proj[16];
        float eye[4];
        float focal[2];
        float viewport[2];
        uint32_t a[4];   // splats, harmonic coefficients, words of them a splat, 1 a perspective view
        uint32_t b[4];   // 1 thins the splats far below a pixel; the pyramid's width, height and levels (0: not asked)
    };
    struct SortPush {
        uint32_t count = 0;
        uint32_t shift = 0;
    };
    /// A node's splats on the GPU and, sorted, as they were last projected.
    struct Splats {
        SceneVkBuffer rows;        // a held cloud's (a bound buffer is read where it is)
        SceneVkBuffer harmonics;
        SceneVkBuffer records;     // a splat's ellipse and colour, at its own place
        SceneVkBuffer keys[2];     // the sort's, back and forth
        SceneVkBuffer values[2];   // ... the splats' places; in values[0] when done
        SceneVkBuffer counts;
        SceneVkBuffer sums;
        SceneVkBuffer args;        // the sort's dispatches and the draw
        uint32_t capacity = 0;
        uint64_t uploaded = 0;     // the node's sourceGeneration in `rows`
        // What the records and the order are of.
        bool ready = false;
        bool whole = false;        // none left out as hidden
        uint64_t source = 0;
        uint64_t writes = 0;
        std::shared_ptr<const render::ComputeWriteWatch> watch;
        Projection projection{};
    };

    bool reserve(Splats& s, uint32_t count);
    bool ensureAccum(uint32_t width, uint32_t height);
    void drawSplats(SceneFrame& frame, const TargetFormat& target);
    bool uploadCloud(Splats& s, const GaussianSplatNode& node);
    void prepareNode(SceneFrame& frame, const SceneView& view, const GaussianSplatNode& node);
    void sort(VkCommandBuffer cmd, Splats& s, uint32_t count);
    void destroy(Splats& s);

    SceneVkDevice* device_ = nullptr;
    SceneVkAllocator* allocator_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout compSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout compLayout_ = VK_NULL_HANDLE;
    VkShaderModule compVs_ = VK_NULL_HANDLE;
    VkShaderModule compFs_ = VK_NULL_HANDLE;
    PipelineVariants pipelines_;
    SceneVkImage accum_;
    bool accumSupported_ = false;
    bool accumReady_ = false;
    VkDescriptorSetLayout projectSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout projectLayout_ = VK_NULL_HANDLE;
    VkPipeline projectPipe_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout sortSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout sortLayout_ = VK_NULL_HANDLE;
    VkPipeline sortPipes_[5] = {};   // count, reduce, sums, scan, scatter
    std::unordered_map<uint32_t, Splats> splats_;
    DepthPyramid pyramid_;
    bool pyramidBuilt_ = false;      // this render's
    bool warned_ = false;
};

/// The compute half, run right before PassGaussianSplat and outside its
/// raster scope.
class PassGaussianSplatSort final : public ScenePass {
public:
    explicit PassGaussianSplatSort(PassGaussianSplat& splats) : splats_(splats) {}

    const char* name() const override { return "splat-sort"; }
    bool lazySetup() const override { return true; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void releaseNodes(SceneGpu&, std::span<const uint32_t>) override {}
    void cleanup(SceneGpu&) override {}

private:
    PassGaussianSplat& splats_;
};

}  // namespace bro::scene::vk
