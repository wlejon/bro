#pragma once

// The unit the scene renderer is built from. A render is an ordered list of
// ScenePasses run by SceneFrameGraph (scene_frame_graph.h); each pass says
// what it touches and records its commands, and the graph does the layout
// transitions and opens the shared HDR raster scope around the passes that
// draw into it.
//
// Adding a pass is local: write a ScenePass, construct it in SceneVkBridge,
// and insert it into the pass list where it belongs. A pass that draws into
// the HDR colour/depth target asks for the scope in declare() and records
// draws only; a pass with targets of its own (shadow maps, a probe's cube,
// a post-process chain) declares the shared images it reads and writes, and
// begins and ends its own rendering inside record().

#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <cstdint>
#include <span>
#include <vector>

namespace bro::scene::vk {

struct SceneFrame;
struct SceneGpu;

/// How a pass touches a shared frame image.
enum class ImageAccess : uint8_t {
    Sampled,          // read in a shader
    ColorTarget,      // rendered into as a colour attachment (own rendering)
    DepthTarget,      // rendered into as a depth attachment (own rendering)
    TransferSrc,
    TransferDst,
    Storage,          // read and written as a storage image (GENERAL)
};

/// The HDR raster scope: the frame's colour + depth target (MSAA when the
/// renderer asks for it, resolved at the end of a scope), or for the opaque
/// surfaces the G-buffer + depth (SceneTargets::gbuffer), which the deferred
/// light then lights into the colour. The first scope of the frame clears
/// depth, the first to attach the colour clears it, the first to attach the
/// G-buffer clears it; every later one loads them.
struct HdrScope {
    bool gbuffer = false;   // the opaque surfaces' scope: the G-buffer in place of the colour
    /// The depth attached read-only (DEPTH_READ_ONLY_OPTIMAL, not resolved),
    /// so the pass may also sample it (the drawn one: depthDrawn()).
    bool readOnlyDepth = false;
    bool operator==(const HdrScope&) const = default;
};

class PassIO {
public:
    void sample(SceneVkImage& image) { add(image, ImageAccess::Sampled); }
    void colorTarget(SceneVkImage& image) { add(image, ImageAccess::ColorTarget); }
    void depthTarget(SceneVkImage& image) { add(image, ImageAccess::DepthTarget); }
    void transferSrc(SceneVkImage& image) { add(image, ImageAccess::TransferSrc); }
    void transferDst(SceneVkImage& image) { add(image, ImageAccess::TransferDst); }
    void storage(SceneVkImage& image) { add(image, ImageAccess::Storage); }

    /// Draw into the HDR scope. Consecutive passes that ask for the same
    /// attachments share one scope.
    void hdr(HdrScope scope = {}) { hdr_ = true; scope_ = scope; }
    /// The pass reads what this frame's compute stream writes (the plants'
    /// GPU plan): the graph splits the frame's graphics before the first
    /// such pass, which waits for the compute while everything before it
    /// runs beside it (SceneFrame::joinCompute).
    void readsCompute() { compute_ = true; }

    struct Use { SceneVkImage* image; ImageAccess access; };
    const std::vector<Use>& uses() const { return uses_; }
    bool drawsHdr() const { return hdr_; }
    bool readsComputeResults() const { return compute_; }
    const HdrScope& scope() const { return scope_; }

private:
    void add(SceneVkImage& image, ImageAccess access) {
        if (image.isValid()) uses_.push_back({&image, access});
    }

    std::vector<Use> uses_;
    bool hdr_ = false;
    bool compute_ = false;
    HdrScope scope_{};
};

class ScenePass {
public:
    virtual ~ScenePass() = default;

    virtual const char* name() const = 0;

    /// Create pipelines, layouts and fixed resources. False fails the renderer.
    virtual bool setup(SceneGpu& gpu) = 0;
    /// True when setup() and resize() may be deferred until the first frame
    /// active(frame) returns true.
    virtual bool lazySetup() const { return false; }
    bool isSetupDone() const noexcept { return setupDone_; }
    void markSetupDone(bool done = true) noexcept {
        setupDone_ = done;
        if (!done) setupFailed_ = false;
    }
    bool isSetupFailed() const noexcept { return setupFailed_; }
    void markSetupFailed(bool failed = true) noexcept { setupFailed_ = failed; }
    /// The frame targets changed size (always called once before the first frame).
    virtual void resize(SceneGpu& /*gpu*/, uint32_t /*width*/, uint32_t /*height*/) {}

    /// Whether the pass runs this frame (settings, content).
    virtual bool active(const SceneFrame& /*frame*/) const { return true; }
    /// The shared images the pass reads and writes, and whether it draws
    /// into the HDR scope. Called right before record() (and, for a pass
    /// after an HDR scope opens, when it opens, to see whether the scope is
    /// to be resolved: so it is a function of the frame); the graph moves each
    /// image into the layout its access needs (closing an open HDR scope
    /// first when one has to change) and opens or keeps the scope.
    virtual void declare(const SceneFrame& /*frame*/, PassIO& /*io*/) const {}
    virtual void record(SceneFrame& frame) = 0;

    /// Whether the pass may be recorded on a thread of its own, beside the
    /// passes after it up to where the graph joins them (SceneFrameGraph::
    /// together): then recordApart() is called on that lane with the command
    /// buffer to record into, never the frame's `cmd`, and joined() on the
    /// frame's thread once it is done. Such a pass draws no HDR scope, and
    /// neither writes what those passes read of the CPU's state nor reads
    /// what they write.
    virtual bool apart(const SceneFrame& /*frame*/) const { return false; }
    virtual void recordApart(SceneFrame& /*frame*/, VkCommandBuffer /*cmd*/) {}
    virtual void joined(SceneFrame& /*frame*/) {}

    /// Nodes were destroyed: drop what the pass holds for them (deferred
    /// through the frame core, never waited for).
    virtual void releaseNodes(SceneGpu& /*gpu*/, std::span<const uint32_t> /*ids*/) {}
    /// The frame the pass last recorded into was submitted as `ticket` (on
    /// the graphics queue): what it copied out for the CPU is readable once
    /// that ticket completes.
    virtual void submitted(SceneGpu& /*gpu*/, uint64_t /*ticket*/) {}
    virtual void cleanup(SceneGpu& gpu) = 0;

private:
    bool setupDone_ = false;
    bool setupFailed_ = false;
};

}  // namespace bro::scene::vk
