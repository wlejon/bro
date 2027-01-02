#pragma once

// Runs a frame's ScenePasses in order. For each active pass it asks what the
// pass touches (ScenePass::declare), moves those images into the layouts the
// accesses need, opens, keeps or closes the shared HDR raster scope, and
// records the pass. The passes themselves never transition a shared image.
//
// The HDR scope renders into SceneTargets' HDR colour and depth (their MSAA
// twins when multisampled, resolved into the single-sample images at the end
// of a scope), or for the opaque passes into the G-buffer and depth. The
// first scope of a frame clears depth to the far plane, the first to attach
// the colour clears it to transparent black and the first to attach the
// G-buffer clears it to zero; later scopes load what the earlier ones left.
// Closing a scope makes everything it wrote — resolves included — visible to
// whatever comes next.
//
// The first pass that reads the frame's compute results (PassIO::
// readsCompute) is where the frame's graphics splits when the compute runs on
// its own queue (SceneFrame::joinCompute): the passes before it run beside
// the compute, it and the passes after it wait for the compute's timeline.
//
// A pass that may be recorded apart (ScenePass::apart) is, on a busy frame:
// the frame's command buffer is cut there, a thread of SceneLanes records the
// pass into one of its own, and the frame's goes on in a third, the three
// submitted in that order. The GPU runs the same commands in the same order
// either way; only who writes them down differs.

#include "scene/vulkan/frame/scene_lanes.h"
#include "scene/vulkan/frame/scene_pass.h"

#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace bro::scene::vk {

struct SceneFrame;
struct SceneGpu;

class SceneFrameGraph {
public:
    /// Append a pass; passes run in the order they were added.
    ScenePass& add(std::unique_ptr<ScenePass> pass);

    /// The passes added from here on run once all before them are recorded.
    void together() { joinAt_.push_back(passes_.size()); }

    bool setup(SceneGpu& gpu);
    void resize(SceneGpu& gpu, uint32_t width, uint32_t height);
    void run(SceneFrame& frame);
    void releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids);
    /// The frame just run was submitted as `ticket` (ScenePass::submitted).
    void submitted(SceneGpu& gpu, uint64_t ticket);
    void cleanup(SceneGpu& gpu);

    /// The lanes the passes apart are recorded on, idle until run().
    SceneLanes& lanes() { return lanes_; }
    /// Whether `draws` are enough to be worth waking a lane for.
    static bool worthLanes(size_t draws);

    /// Move `image` (every mip and layer) into `layout`, recording the barrier
    /// when it is not there already.
    static void transition(VkCommandBuffer cmd, SceneVkImage& image, VkImageLayout layout);

private:
    void openScope(SceneFrame& frame, const HdrScope& scope);
    void closeScope(SceneFrame& frame);
    void prepareImage(VkCommandBuffer cmd, SceneVkImage& image, ImageAccess access, VkImageLayout targetLayout);
    bool needsScopeCloseForIO(const PassIO& io) const;
    /// Hand `pass` to a free lane. False: the frame's thread records it.
    bool recordApart(SceneFrame& frame, ScenePass& pass, uint64_t renderNo);
    /// Wait for every pass apart.
    void joinApart(SceneFrame& frame);

    std::vector<std::unique_ptr<ScenePass>> passes_;
    std::vector<size_t> joinAt_;   // together()'s places
    SceneLanes lanes_;
    ScenePass* onLane_[SceneLanes::kHands] = {};   // what each lane is recording
    std::unordered_map<const SceneVkImage*, ImageAccess> pendingWrites_;
    uint32_t lastWidth_ = 0;
    uint32_t lastHeight_ = 0;
    bool scopeOpen_ = false;
    HdrScope scope_;   // the open scope's
    bool firstScope_ = true;
    bool hdrCleared_ = false;
    bool gbufferCleared_ = false;
};

}  // namespace bro::scene::vk
