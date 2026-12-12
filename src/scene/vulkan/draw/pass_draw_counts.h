#pragma once

// The frame's first pass: instanced draws whose instances a kernel decides.
//
// GPU-counted draws (InstancedMeshNode::setInstanceCountBuffer): each such
// draw of the frame's lists gets its InstancedCommands (scene_mesh_drawer.h:
// several of the node's instances drawn as one of the hardware's) in a
// buffer of the pass's, written on the GPU
// (shaders/draw/draw_counts.bk): the count a kernel left in the node's
// buffer, clamped to its instance rows, so a count past them draws no row
// that is not there. Every later pass issues the draw from them
// (SceneMeshDrawer::bindGeometryAndDraw), so a frame whose instances a
// kernel chose (a crowd's levels of detail) reads nothing back.
//
// Culled draws (InstancedMeshNode::setInstanceCullSpheres): for each view
// that draws one (the camera, and each of the frame's shadow views it casts
// into and whose frustum reaches its bounds), the instances whose sphere
// reaches the view's planes are compacted into a region of their own: two
// words each, their own index (a vertex hook's instance_index, by which the
// vertex stage reads the draw's own row) and the scale they are drawn at,
// and the commands that draw as many as were counted
// (shaders/draw/instance_cull.bk). That view draws the region
// (MeshDraw::inView); a view with none (a probe face) draws the rows whole.
// A draw whose rows lie in blocks (InstancedMeshNode::setInstanceBlocks)
// tests, and has room in its region for, the rows of the blocks the view
// reaches; one that reaches none has no region and nothing to draw
// (MeshDraw::emptyIn).
//
// The camera's instances of an opaque culled draw are those in sight, by
// this frame's depth. The first cull keeps the ones last frame's test found
// in sight (a word an instance, `seen_`), and PassOpaque draws them with
// everything else opaque. PassInstanceOcclusion then reduces the depth they
// left to a pyramid of farthest depths (shaders/draw/depth_pyramid.bk) and
// tests every instance in the view against it: the test's answers are next
// frame's `seen_`, and the instances in sight that the first cull left out
// make a second region (InstanceCullViews::kLate), which PassOpaqueLate
// draws into the same targets. An instance buried in a heap, or behind a
// wall, is not drawn; one that comes into sight is drawn the frame it does.
//
// One small dispatch a counted draw and one a culled draw's view; past
// kMaxDraws counted draws, kMaxRegions views, or kMaxOutWords of the views'
// pairs (each view holds room for all of its draw's instances: 64M of them
// in all), the rest draw all their rows. The regions are bound whole, so
// they stay well inside the 2 GiB a shader can read the length of
// (render/vulkan_descriptor_check.h).

#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_pass.h"

#include <vulkan/vulkan.h>

#include <vector>

namespace bro::scene::vk {

class PassDrawCounts final : public ScenePass {
public:
    static constexpr uint32_t kMaxDraws = 1024;
    static constexpr uint32_t kMaxRegions = 4096;
    static constexpr uint64_t kMaxOutWords = uint64_t(128) << 20;   // 512 MiB of (index, scale) pairs

    const char* name() const override { return "draw-counts"; }
    bool setup(SceneGpu& gpu) override;
    bool active(const SceneFrame& frame) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu& gpu) override;

    /// The depth's pyramid and the late cull of this frame's opaque culled
    /// draws (PassInstanceOcclusion, once the opaque surfaces are drawn).
    void recordLate(SceneFrame& frame);

private:
    struct Region {
        MeshDraw* draw;
        int view;
        const bromath::Frustum* frustum;
        uint32_t idsWord;    // its first (index, scale) pair
        uint32_t seenWord;   // kNone: every instance in the view is kept
        uint32_t firstBlock, blocks;   // the view's blocks in the frame's list, of a draw that has them
    };
    struct Late {
        Region region;
        size_t index;        // of the region, in the commands
    };

    void recordCounts(SceneFrame& frame);
    void recordCulls(SceneFrame& frame);
    bool dispatchCull(SceneFrame& frame, const Region& rg, size_t index, VkDeviceSize outBytes,
                      VkDeviceSize cmdBytes);
    /// The regions' commands, written from what the cull just counted.
    void finishCulls(SceneFrame& frame);
    bool buildPyramid(SceneFrame& frame);

    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline batchPipeline_ = VK_NULL_HANDLE;
    SceneVkBuffer commands_;
    bool warned_ = false;

    VkDescriptorSetLayout cullSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout cullLayout_ = VK_NULL_HANDLE;
    VkPipeline cullPipeline_ = VK_NULL_HANDLE;
    SceneVkBuffer cullCommands_;   // InstancedCommands, one a region
    SceneVkBuffer cullOut_;        // the regions' rows and indices, grown as needed
    std::vector<InstanceCullViews> views_;   // this frame's, one a culled draw
    bool cullWarned_ = false;
    bool roomWarned_ = false;

    VkPipeline latePipeline_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout pyramidSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pyramidLayout_ = VK_NULL_HANDLE;
    VkPipeline pyramidFirst_ = VK_NULL_HANDLE;
    VkPipeline pyramidNext_ = VK_NULL_HANDLE;
    VkSampler depthSampler_ = VK_NULL_HANDLE;
    SceneVkBuffer seen_;      // a word an instance of the frame's opaque culled draws, in their order
    SceneVkBuffer pyramid_;   // the levels, one after another
    uint32_t pyramidW_ = 0, pyramidH_ = 0, pyramidLevels_ = 0;
    std::vector<Late> late_;  // this frame's second regions
    VkDeviceSize outBytes_ = 0, cmdBytes_ = 0;   // this frame's regions
    VkBuffer blockList_ = VK_NULL_HANDLE;        // this frame's regions' blocks (upload memory), null: none has any
    VkDeviceSize blockListOffset_ = 0, blockListBytes_ = 0;
};

/// The late cull (PassDrawCounts::recordLate), after the opaque surfaces.
class PassInstanceOcclusion final : public ScenePass {
public:
    explicit PassInstanceOcclusion(PassDrawCounts& counts) : counts_(counts) {}
    const char* name() const override { return "instance-occlusion"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override { counts_.recordLate(frame); }
    void cleanup(SceneGpu&) override {}

private:
    PassDrawCounts& counts_;
};

}  // namespace bro::scene::vk
