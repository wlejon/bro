#pragma once

// The Vulkan scene renderer: the GPU state a SceneRenderer draws with and the
// ordered list of passes one render runs (scene_frame_graph.h). Owns the
// frame core view, the shared layouts and fallbacks, the frame targets, the
// per-node resource cache and the mesh drawer; builds each frame's
// SceneFrame (camera view, draw lists, lighting) and hands it to the graph.

#include "render/layer_image.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/lighting/pass_deferred_light.h"
#include "scene/vulkan/lighting/scene_atmosphere.h"
#include "scene/vulkan/lighting/scene_bounce.h"
#include "scene/vulkan/lighting/scene_layers.h"
#include "scene/vulkan/rt/scene_ray_world.h"
#include "scene/vulkan/lighting/scene_environment.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_gbuffer_export.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_gpu_timer.h"
#include "scene/vulkan/draw/scene_draw_stats.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_inspect_record.h"
#include "scene/vulkan/frame/scene_view_inspect.h"
#include "scene/vulkan/shadow/scene_caster_drawer.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "scene/vulkan/world/scene_world_service.h"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bro::render {
class VulkanContext;
}

namespace bro::render {
class ComputeBuffer;
}

namespace bro::scene {
class SceneGraph;
class SceneRenderer;
}

namespace bro::scene::vk {


class SceneVkBridge {
public:
    explicit SceneVkBridge(render::VulkanContext& context);
    ~SceneVkBridge();

    SceneVkBridge(const SceneVkBridge&) = delete;
    SceneVkBridge& operator=(const SceneVkBridge&) = delete;

    bool init();

    /// Render the graph into the LDR output. Fills `stats` with the passes'
    /// counters; returns whether anything visible was drawn.
    bool render3D(SceneGraph& graph, SceneRenderer& renderer, CullStats& stats);

    /// The last render's LDR output (shader-read once its submission completes).
    render::LayerImage outputImage() const;
    /// The shadow pages' marking passes whose requests the GPU has finished
    /// since the last call, handed to `pages` (oldest first).
    void shadowRequests(ShadowPages& pages) {
        if (ready_) shadows_.takeRequests(device_, pages);
    }

    /// Drop everything held for these destroyed nodes (deferred).
    void releaseNodes(std::span<const uint32_t> ids);

    /// The atmosphere's tables of the last render (SceneAtmosphere::read).
    bool readAtmosphereTables(AtmosphereTables& out) { return ready_ && atmosphere_.read(gpu_, out); }

    /// The last render's tonemapped result as top-down RGBA. Waits for that
    /// render (its own ticket, never the device); the copy is recorded into
    /// the render itself once a caller has asked in the previous frame, so a
    /// compositor reading every frame pays no extra submission.
    std::vector<uint8_t> readTonemapPixelsRGBA(int& outW, int& outH);
    /// Renders submitted so far: a read that follows a render it asked for
    /// sees this move, or the pixels it reads are an older render's.
    uint64_t renderSerial() const { return submittedRenders_; }
    /// Copy the last render's tonemapped RGBA8 pixels directly into `dst` on the GPU
    /// (falling back to CPU conversion only for HDR PQ-half targets).
    bool copyTonemapToBuffer(render::ComputeBuffer& dst, int& outW, int& outH, std::string* err = nullptr);
    /// Unpack the last render's HDR, LDR, world position, world normal, linear albedo,
    /// and material properties into ComputeBuffers on the GPU.
    bool exportGBufferToBuffers(const GBufferExportOutputs& outs, int& outW, int& outH, std::string* err = nullptr);
    /// The last render's LDR output and reversed-Z depth buffer (and camera)
    /// read back on demand. Safe even when setInspect(false).
    bool readInspectSnapshot(std::vector<uint8_t>& outRgba,
                             std::vector<float>& outDepth,
                             int& outW, int& outH,
                             InspectCamera& outCam);
    /// Copy each render's depth and LDR result out with it, for inspect().
    /// Turning it on or off forgets the render compared against.
    void setInspect(bool on);
    bool inspecting() const { return inspect_; }
    /// The last render against the one inspected before it
    /// (scene_view_inspect.h): its stats (ViewInspector::Stat) and, unless
    /// `image` is None, that image of it (top-down RGBA, the render's size).
    /// Waits for the render; false when inspection is off, nothing was
    /// rendered since the last call, or the copy failed.
    bool inspect(ViewInspector::Image image, std::vector<double>& stats, std::vector<uint8_t>& pixels);
    /// Record inspection to `path` (scene_inspect_record.h): each render's
    /// depth and result copied out with it, as setInspect does, and those
    /// keepInspect names written, cut `scale` times each way; compared
    /// afterwards (inspectRecording), never here. Replaces a recording
    /// going on; false, with why in `err`, when the file cannot be made.
    bool recordInspect(const std::string& path, int scale, std::string& err);
    /// Keep the last render in the recording (waits for it); false when
    /// none is going on or nothing was rendered since the last one kept.
    bool keepInspect();
    /// Finish the recording (what is kept written, the file closed); the
    /// frames it kept.
    uint64_t stopInspectRecording();
    /// GPU milliseconds of the last render, waiting on its ticket; -1 when
    /// nothing was rendered (or timed) since the previous call. Not `wait`:
    /// the oldest render finished and not read yet (SceneGpuTimer::takeMs).
    double takeGpuMs(bool wait = true) { return timer_.takeMs(wait); }
    /// GPU milliseconds of the newest finished render (SceneGpuTimer::latestMs).
    double latestGpuMs() { return timer_.latestMs(); }
    /// SceneLayers::overflowed, of the renders finished.
    bool layersOverflowed() const { return layers_.overflowed(); }
    /// The same of the last render, waited for; at once when it had no layers.
    bool lastRenderOverflowed();
    /// The last timed render's passes (SceneGpuTimer::lastPasses).
    bool gpuPasses(SceneGpuTimer::Passes& passes, SceneGpuTimer::Passes& compute, bool& computed) {
        return timer_.lastPasses(passes, compute, computed);
    }
    /// The last counted render's draws (SceneDrawStats::read).
    bool drawCounts(std::vector<SceneDrawStats::Draw>& out) { return drawStats_.read(device_, out); }

    bool shaderStats(const CustomShaderState& cs, MeshKind kind, bool isVolume, NodeShaderStats& out) {
        return meshes_.shaderStats(cs, kind, isVolume, out);
    }
    std::vector<SceneNodeProbeResult> probe(SceneGraph& graph, SceneRenderer& renderer, int x, int y);
    std::vector<SceneNodeProfileResult> profileShaders(SceneGraph& graph, SceneRenderer& renderer, int frames);

    /// Hardware SceneRayWorld ray-query service (scene_rt_queries.cpp).
    bool hasGpuRayWorld() const { return ready_ && rt_.hasQueryWorld(); }
    /// The sample count a frame draws with for `requested` MSAA: the highest the device supports at or below it.
    int msaaSamplesFor(int requested) const {
        return ready_ ? static_cast<int>(targets_.supportedSamples(requested)) : 1;
    }
    render::VulkanCompute* vulkanCompute() { return ready_ ? &device_.context().compute() : nullptr; }
    bool raycastBatch(const double* origins, const float* dirs, const float* maxDists, size_t maxDistStride,
                      size_t count, uint32_t mask, float* outHits9, render::ComputeBuffer* outGpuBuf = nullptr) {
        return ready_ && rt_.raycastBatch(gpu_, origins, dirs, maxDists, maxDistStride, count, mask, outHits9, outGpuBuf);
    }
    bool raycastTensorGpu(const render::ComputeBuffer& originsBuf, uint32_t origCols,
                          const render::ComputeBuffer& dirsBuf, uint32_t dirCols,
                          const render::ComputeBuffer* maxDistBuf, float sharedMax, size_t count,
                          uint32_t mask, bool maskValidW, render::ComputeBuffer& outBuf) {
        return ready_ && rt_.raycastTensorGpu(gpu_, originsBuf, origCols, dirsBuf, dirCols,
                                              maxDistBuf, sharedMax, count, mask, maskValidW, outBuf);
    }
    uint64_t queueAsyncRays(std::span<const RtRayQueryDesc> rays, uint32_t mask = SceneRayWorld::kMaskVisible) {
        return ready_ ? rt_.queueAsyncRays(rays, mask) : 0;
    }
    bool pollAsyncRays(uint64_t& outBatchId, std::vector<RtRayQueryHit>& outHits) {
        return ready_ && rt_.pollAsyncRays(device_, outBatchId, outHits);
    }

private:
    bool ensureReadbackBuffer();
    void recordReadback(VkCommandBuffer cmd);
    bool ensureInspectBuffer();
    void releaseInspectBuffer();
    void recordInspectCopy(VkCommandBuffer cmd);
    const uint8_t* inspectRgba(std::vector<uint8_t>& sdr) const;

    SceneVkDevice device_;
    SceneVkAllocator allocator_;
    SceneDefaults defaults_;
    SceneTargets targets_;
    SceneGpuResources resources_;
    SceneMeshDrawer meshes_;
    SceneEnvironment environment_;
    SceneWorldService world_;
    SceneAtmosphere atmosphere_;
    SceneShadowPages shadows_;
    SceneCasterDrawer casters_;
    SceneDeferredLight deferred_;
    SceneLayers layers_;
    SceneBounce bounce_;
    SceneRayWorld rt_;
    SceneGBufferExport gbufferExport_;
    SceneGpu gpu_;
    SceneFrameGraph graph_;
    SceneGpuTimer timer_;
    SceneDrawStats drawStats_;
    bool ready_ = false;

    // CPU readback of targets_.ldr (see readTonemapPixelsRGBA).
    SceneVkBuffer readbackBuffer_;
    uint64_t renderSerial_ = 0;
    uint64_t submittedRenders_ = 0;   // renders whose frame was submitted
    // Renders' indices skip one at each cut (an exposure jump), so no history follows across it.
    uint64_t historyCuts_ = 0;
    float lastEv_ = 0.0f;
    bool lastFixed_ = false;
    uint64_t readbackRecordedSerial_ = 0;   // render whose submission includes the copy
    uint64_t readbackTicket_ = 0;
    uint32_t layerUsesBefore_ = 0;   // SceneLayers::uses as the last render began
    bool readSinceRender_ = false;
    bool skippedLastFrame_ = false;   // the last render skipped a draw for a pipeline not yet in
    double gatheredTime_ = -1.0e9;    // the wind's clock at the last render temporal antialiasing gathered
    uint64_t pixelsSerial_ = 0;
    std::vector<uint8_t> pixels_;

    // Inspection (setInspect): the LDR result then the depth, each render's.
    bool inspect_ = false;
    SceneVkBuffer inspectBuffer_;
    uint64_t inspectSerial_ = 0;     // the render whose copy the buffer holds
    uint64_t inspectTicket_ = 0;
    uint64_t inspectedSerial_ = 0;   // the render inspect() last compared
    uint32_t inspectW_ = 0, inspectH_ = 0;
    InspectCamera inspectCamera_;
    InspectCamera lastCamera_;
    ViewInspector inspector_;
    const float* inspectDepth();
    std::vector<float> inspectDepth_;
    std::vector<uint8_t> inspectLuma_;
    InspectRecorder recorder_;       // recordInspect
    uint64_t keptSerial_ = 0;        // the render keepInspect last kept
};

}  // namespace bro::scene::vk
