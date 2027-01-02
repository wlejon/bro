#pragma once

// SceneRenderer: the backend-neutral half of drawing a SceneGraph in 3D —
// the render settings JS configures, light collection, frustum culling and
// the shadow planner. Everything that touches the GPU lives in the
// Vulkan renderer (vulkan/frame/scene_vk_bridge.h and the passes it runs), which
// reads its settings from here every frame.

#include "render/layer_image.h"
#include "scene/custom_shader.h"
#include "scene/camera_comfort.h"
#include "scene/clear_view.h"
#include "scene/drawn_look.h"
#include "scene/exposure.h"
#include "scene/quality_override.h"
#include "scene/gbuffer_export_types.h"
#include "scene/world/atmosphere.h"
#include "scene/nodes/light_node.h"
#include "scene/world/shadow_casters.h"
#include "scene/rt_query_types.h"
#include "scene/world/shadow_pages.h"
#include "scene/world/shadow_plan.h"
#include "scene/world/wind_field.h"

#include <bromath/aabb.h>
#include <bromath/frustum.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::render { class VulkanContext; class VulkanCompute; }

namespace bro::scene {

namespace vk { class SceneVkBridge; struct AtmosphereTables; struct InspectCamera; }

class SceneGraph;
class SceneNode;
class MeshNode;
class InstancedMeshNode;

/// Per-frame frustum-culling counters, reset at the top of every render3D().
/// "Drawn" counts nodes submitted to a pass (including nodes without valid
/// bounds, which always draw); "culled" counts nodes skipped by a frustum
/// test. Shadow counts are per caster x shadow view (a rect of shadow pages
/// drawn this frame: a caster drawn into two views and culled from one
/// contributes drawn+=2, culled+=1) and come from the shadow pass.
struct CullStats {
    int meshDrawn = 0,       meshCulled = 0;
    int instancedDrawn = 0,  instancedCulled = 0;
    int splatDrawn = 0,      splatCulled = 0;
    int particlesDrawn = 0,  particlesCulled = 0;
    int billboardsDrawn = 0, billboardsCulled = 0;
    int decalsDrawn = 0,     decalsCulled = 0;
    int shadowDrawn = 0,     shadowCulled = 0;
    // The ray world's triangle arena (rt/scene_ray_world.h): its high-water
    // mark and the triangles in it that live BLASes hold.
    int rtTriArena = 0,      rtTriLive = 0;
    int rtInstances = 0,     rtLeftOut = 0;   // things the rays can meet, and those there was no room for
    // The cached shadow pages (world/shadow_pages.h): pages the newest
    // marking named, those of them sampled this frame, pages redrawn into
    // the cache, pages wanted and left for later frames, pages taken from
    // others, and the views (rects of pages) drawn.
    int shadowPagesNeeded = 0, shadowPagesResident = 0, shadowPagesDrawn = 0;
    int shadowPagesWanted = 0, shadowPagesEvicted = 0, shadowViews = 0, shadowPagesBuilding = 0;
    int shadowLightsLeftOut = 0;     // lights that were to cast and found no maps left
    int shadowFootprintBias = 0;     // levels the sun's footprint is taken coarser while the pool is short
    // The casters this frame drew as moving (node ids), into the sun's
    // moving cascades, out of its cached depth.
    std::vector<uint32_t> shadowMoving;
    // The casters whose change made the pages they touch stale this frame.
    std::vector<uint32_t> shadowRedrawn;
    // The world service (world/world_service.h): this frame's budget (GPU
    // ms from the measured slack under frameTargetMs), the cost of the jobs
    // it granted, how many it granted and left queued, and the largest
    // error left queued (pixels; 0 when nothing waits).
    float worldBudgetMs = 0.0f, worldSpentMs = 0.0f;
    int worldJobs = 0, worldQueued = 0;
    float worldWorstError = 0.0f;
    // Each kind's GPU ms a unit, by its name, as last measured (its guess
    // until it is): a shadow page's drawing, an atmosphere table's, ...
    std::vector<std::pair<std::string, float>> worldKindMs;
    // Each kind with jobs left queued: its name, how many and the largest
    // error among them (pixels).
    struct WorldKindQueue {
        std::string name;
        int queued = 0;
        float worstError = 0.0f;
    };
    std::vector<WorldKindQueue> worldKindQueued;
    // The exposure (scene/exposure.h): the applied EV100 (before the
    // compensation), the metered one and the scale the tonemap multiplied
    // by, as of the newest frame the GPU finished (a frame or two behind).
    float exposureEv = 0.0f, meteredEv = 0.0f, exposureScale = 1.0f;
    // Draws and bakes the frame skipped for a pipeline or shader set not
    // yet in (vk::pipeline_async::noteSkip): 0 where frames wait for them.
    int pipelineSkips = 0;
};

class SceneRenderer {
public:
    explicit SceneRenderer(SceneGraph& graph);
    ~SceneRenderer();

    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    /// Render all 3D content into the renderer's output image. Called from
    /// SceneGraph::render(). Without a Vulkan context (a CPU-only process)
    /// it logs once and draws nothing.
    void render3D();

    /// True if any 3D content was rendered this frame.
    bool hasMeshContent() const { return hasMeshContent_; }

    /// The frame's LDR output for the compositor, or an empty image when
    /// there is no 3D content. Valid until the next render3D().
    render::LayerImage outputImage() const;

    /// Nodes were destroyed: drop the GPU resources held for them (deferred
    /// until the GPU is done with frames that used them).
    void releaseNodes(std::span<const uint32_t> ids);

    static void setDefaultVulkanContext(render::VulkanContext* ctx) { defaultVulkanContext_ = ctx; }
    /// Start compiling the engine's own mesh and shadow stages, each on a
    /// thread of its own, so the first scene's setup finds them built (the
    /// engine calls it at launch; CPU work, no device needed).
    static void prewarmBuiltinShaders();
    static void waitForBuiltinShaders();
    static render::VulkanContext* defaultVulkanContext() { return defaultVulkanContext_; }
    vk::SceneVkBridge* vkBridge() const { return vkBridge_.get(); }
    render::VulkanCompute* vulkanCompute() const;
    /// GPU milliseconds of the last render3D (timestamp queries), waiting for
    /// it; -1 when nothing was rendered or timed since the previous call.
    /// Not `wait`: the oldest render finished and not read yet, -1 for none.
    double takeGpuMs(bool wait = true);
    /// GPU milliseconds of the newest finished render, waiting for nothing
    /// and taking nothing from takeGpuMs; -1 before any.
    double latestGpuMs();
    /// Whether a render finished lately had more blended surface than there
    /// was room for, so that it has holes; the next has the room.
    bool blendedOverflowed() const;
    /// The same of the last render, waited for where it drew any.
    bool lastRenderOverflowed();
    /// Every scene renderer's renders from now on time their passes, or with
    /// `on` false do not (perf.gpuPasses(), a profile; nothing is stamped
    /// before the first call). Whether they did before.
    static bool timeGpuPasses(bool on = true);

    /// The settle state: what the scene still has to stream or converge for
    /// the current view, one reason a kind of work (empty once settled).
    /// The pipelines still building (or whose draws the newest frame
    /// skipped), room for its blended surfaces, the world service's queue
    /// (where what it left is over a pixel off) and the exposure's distance
    /// from its meter, as of the newest frame rendered.
    void pendingWork(std::vector<std::string>& out) const;
    /// What the page still produces for this scene, by kind (a field it
    /// streams over frames, say): pendingWork adds "kind: count" while count
    /// is over 0 (SceneGraph.setPendingWork).
    void setPageWork(const std::string& kind, int count);
    /// While on, every scene's world service spends at least its settle
    /// budget a frame (WorldService::settleAll): perf.settle's frames.
    static void settleAll(bool on);
    /// Whether frames skip what is not yet built (a window's
    /// policy) or wait for it (headless's): vk::pipeline_async::async(), set
    /// for this process from now on (perf.asyncShaders).
    static void setAsyncShaders(bool on);
    static bool asyncShaders();
    /// The process's first-use shader work so far
    /// (vk::pipeline_async::work(); perf.shaderWork).
    struct ShaderWork {
        int pipelines = 0;
        double pipelineMs = 0.0;
        int stages = 0;
        double stageMs = 0.0;
    };
    static ShaderWork shaderWork();

    /// Shader set B (vulkan/frame/scene_shader_sets.h): the scene's shaders
    /// from another source tree, twinned beside set A's, for an A/B in one
    /// process (perf.loadShaderSet / perf.useShaderSet / perf.compareShaders).
    struct ShaderSetSummary {
        bool loaded = false;
        std::string dir;
        std::vector<std::string> sources;   // names given sources
        int shaders = 0, differing = 0, pipelines = 0, twinned = 0;
        std::vector<std::string> failed;
    };
    /// Set B from the shader tree `dir` ("" for set A's engine shaders) and/or
    /// `sources` by name (a hook's file, a module given to a hook, an engine
    /// shader file such as "common/lighting.bk").
    static bool loadShaderSet(const std::string& dir, const std::unordered_map<std::string, std::string>& sources,
                              ShaderSetSummary& out, std::string* error);
    /// 0 (A) or 1 (B, once loaded); false when it cannot be.
    static bool useShaderSet(int set);
    static int shaderSet();
    static ShaderSetSummary shaderSetSummary();
    /// The last timed render's GPU milliseconds pass by pass, added into
    /// `passes` (by name), and its async compute stream's into `compute`
    /// (`computed` set when it had one). False when no render with its
    /// passes timed has been read.
    bool gpuPasses(std::vector<std::pair<std::string, double>>& passes,
                   std::vector<std::pair<std::string, double>>& compute, bool& computed);

    /// The CPU milliseconds a render took, step by step, the mean of those on
    /// this thread since the last call (every scene's); false when none was.
    static bool cpuPasses(std::vector<std::pair<std::string, double>>& steps);

    /// One draw of the last counted render, as the camera was sent it: the
    /// instances left after the GPU's culling, of so many triangles each.
    struct DrawCount {
        uint32_t nodeId = 0;
        uint32_t level = 0;   // the node's level of detail, the finest 0
        uint32_t triangles = 0;
        uint64_t instances = 0;
        bool translucent = false;
    };
    /// Every scene renderer's renders from now on count their draws
    /// (perf.drawCounts(); nothing is counted before the first call).
    static void countDraws();
    /// The last counted render's draws, waiting for it; false before one.
    bool drawCounts(std::vector<DrawCount>& out);

    /// Read RGBA8 pixels of the LDR output (top-down row order).
    std::vector<uint8_t> readTonemapPixelsRGBA(int& outW, int& outH);
    /// The 3D renders submitted so far (0 before the first).
    uint64_t renderSerial() const;

    /// Copy the LDR output directly into a Vulkan ComputeBuffer on the GPU.
    bool copyTonemapToBuffer(render::ComputeBuffer& dst, int& outW, int& outH, std::string* err = nullptr);

    /// Unpack the last frame's HDR, LDR, world position, normal, albedo, and material
    /// directly into Vulkan ComputeBuffers on the GPU.
    bool exportGBufferToBuffers(const GBufferExportOutputs& outs, int& outW, int& outH, std::string* err = nullptr);

    /// Inspection (scene/vulkan/frame/scene_view_inspect.h): every render
    /// from the next reads its depth and result back, and inspectFrame
    /// compares the last render with the one inspected before it. `image` 0
    /// none, 1 the change map, 2 the normals; false when there is nothing new.
    void setInspect(bool on) { inspect_ = on; }

    bool inspectFrame(int image, std::vector<double>& stats, std::vector<uint8_t>& pixels);
    bool readInspectSnapshot(std::vector<uint8_t>& outRgba, std::vector<float>& outDepth,
                             int& outW, int& outH, vk::InspectCamera& outCam);
    /// Inspection as a recording (scene/vulkan/frame/scene_inspect_record.h):
    /// start one at `path` (renders cut `scale` times each way), keep the
    /// last render in it, finish it (the frames kept).
    bool recordInspect(const std::string& path, int scale, std::string& err);
    bool keepInspect();
    uint64_t stopInspectRecording();

    // --- Render settings (see SceneGraph for API docs) ---

    void setFog(float start, float end, float r, float g, float b) {
        fogStart_ = start; fogEnd_ = end;
        fogColor_[0] = r; fogColor_[1] = g; fogColor_[2] = b;
    }
    float fogStart() const { return fogStart_; }
    float fogEnd() const { return fogEnd_; }
    const float* fogColor() const { return fogColor_; }

    /// Exponential-squared + height fog. `density` > 0 selects this mode
    /// over the linear start/end ramp (factor = 1 - exp(-(density*d)^2),
    /// d = camera distance past `startDistance`). `heightFalloff` > 0
    /// scales density by exp(-heightFalloff * worldY) per fragment, so low
    /// geometry sits deeper in fog. Color is shared with setFog. Pass
    /// density 0 to fall back to the linear mode (or fully off).
    void setFogExp(float density, float heightFalloff, float startDistance) {
        fogDensity_       = density < 0.0f ? 0.0f : density;
        fogHeightFalloff_ = heightFalloff < 0.0f ? 0.0f : heightFalloff;
        fogStartDist_     = startDistance < 0.0f ? 0.0f : startDistance;
    }
    float fogDensity() const { return fogDensity_; }
    float fogHeightFalloff() const { return fogHeightFalloff_; }
    float fogStartDist() const { return fogStartDist_; }

    /// The values are post/postfx.bk's `tonemap_mode` (3 there is a raw view).
    enum class ToneMap : uint8_t { Linear = 0, Reinhard = 1, ACES = 2, AgX = 4 };

    /// `white` is the colour temperature (K) of the light the frame shows as
    /// white, 0 for the working space's own (D65). `night` (0 to 1) is how far
    /// the frame's dim parts are seen as by the rods, colourless and blue.
    void setToneMap(ToneMap mode, float gamma, float white = 0.0f, float night = 0.0f) {
        toneMap_ = mode; gamma_ = gamma; whiteBalance_ = white; nightVision_ = night;
    }
    float nightVision() const { return nightVision_; }
    ToneMap toneMap() const { return toneMap_; }
    float gamma() const { return gamma_; }
    float whiteBalance() const { return whiteBalance_; }

    /// The debug view shown (scene/debug_views.h), 0 for none. While one
    /// shows, the frame is what the custom chunks answering it put out:
    /// exposure 1, a linear tone map, no bloom, colour grading, SSR or sky
    /// (draw/mesh_main.bk, draw/volume.bk).
    void setDebugView(int id) { debugView_ = id < 0 ? 0 : id; }
    int debugView() const { return debugView_; }

    /// The exposure (scene/exposure.h): a fixed EV, or metered from each
    /// frame's luminance with eye adaptation.
    void setExposure(const ExposureSettings& e) { exposure_ = e; }
    const ExposureSettings& exposureSettings() const { return exposure_; }
    /// How bright white is, in the scene's own units: 1 in one authored in
    /// display units, thousands in one lit in lux. What is kept in bounds as
    /// "so many times white" is measured by it. Metered: as of the newest
    /// frame the GPU finished. Never under 1.
    float whiteLevel() const {
        const float scale = exposure_.mode == ExposureSettings::Mode::Fixed
                                ? exposure::scaleForEv(static_cast<double>(exposure_.ev100) - exposure_.compensation)
                                : cullStats_.exposureScale;
        return std::max(1.0f, 1.0f / std::max(scale, 1e-9f));
    }
    /// Scene time passed (the scene's tick): the eye adapts over it.
    void advanceExposureTime(float dt) { pendingExposureDt_ += std::max(dt, 0.0f); }
    /// The scene time this render adapts over: what passed since the last render.
    float exposureDt() const { return exposureDt_; }

    /// The flat ambient: without the atmosphere and an environment, or, withSky,
    /// beside the atmosphere's light too.
    void setAmbient(float r, float g, float b, bool withSky = false) {
        ambientColor_[0] = r; ambientColor_[1] = g; ambientColor_[2] = b; ambientColor_[3] = withSky ? 1.0f : 0.0f;
    }
    const float* ambient() const { return ambientColor_; }

    /// The light the ground throws back up: the albedo of a level ground lit
    /// by the sun and the sky, which lights every surface's lower hemisphere
    /// on top of the environment's (a panorama's ground is rarely the scene's,
    /// and a sky-only one has none). Under a high sun this is most of the
    /// light in the shade on anything upright: a trunk, a wall, a leaf's
    /// underside. 0, 0, 0 (the default): none.
    void setGroundBounce(float r, float g, float b) {
        groundBounce_[0] = std::max(r, 0.0f); groundBounce_[1] = std::max(g, 0.0f); groundBounce_[2] = std::max(b, 0.0f);
    }
    const float* groundBounce() const { return groundBounce_; }

    void setTiltShift(bool enabled, float focusCenter, float focusWidth,
                      float feather, float strength, float saturation,
                      float contrast) {
        tiltEnabled_     = enabled;
        tiltFocusCenter_ = focusCenter;
        tiltFocusWidth_  = focusWidth;
        tiltFeather_     = feather;
        tiltStrength_    = strength;
        tiltSaturation_  = saturation;
        tiltContrast_    = contrast;
    }
    // (Each read through the viewer's choices, quality_override.h: what the
    // app set stays, and comes back when a choice is handed back to it.)
    bool tiltShiftEnabled() const { return tiltEnabled_ && qualityOverride().lensEffects != 0; }
    float tiltShiftFocusCenter() const { return tiltFocusCenter_; }
    float tiltShiftFocusWidth() const { return tiltFocusWidth_; }
    float tiltShiftFeather() const { return tiltFeather_; }
    float tiltShiftStrength() const { return tiltStrength_; }
    float tiltShiftSaturation() const { return tiltSaturation_; }
    float tiltShiftContrast() const { return tiltContrast_; }

    void setBloom(bool enabled, float threshold, float intensity, float strength) {
        bloomEnabled_   = enabled;
        bloomThreshold_ = threshold;
        bloomIntensity_ = intensity;
        bloomStrength_  = strength;
    }
    bool bloomEnabled() const { return bloomEnabled_ && qualityOverride().bloom > 0.0f; }
    float bloomThreshold() const { return bloomThreshold_; }
    float bloomIntensity() const { return bloomIntensity_ * qualityOverride().bloom; }
    float bloomStrength() const { return bloomStrength_; }

    /// Screen-space ambient occlusion. Computed at half-res from the
    /// resolved opaque depth (hemisphere kernel + rotation noise, separable
    /// blur) and applied to the opaque surfaces' indirect (ambient + probe)
    /// light only, before translucents draw. `radius` is the world-space
    /// hemisphere radius, `intensity` scales how dark occlusion gets (0..1+,
    /// 1 = full AO), `bias` is the depth acceptance offset that suppresses
    /// self-occlusion acne.
    void setSSAO(bool enabled, float radius, float intensity, float bias) {
        ssaoEnabled_   = enabled;
        ssaoRadius_    = radius > 0.0f ? radius : 0.5f;
        ssaoIntensity_ = intensity < 0.0f ? 0.0f : intensity;
        ssaoBias_      = bias;
    }
    /// The bounce light (vulkan/lighting/scene_bounce.h): the light the
    /// surfaces send onto each other, `intensity` times (0 turns it off),
    /// gathered in voxels `voxel` m a side about the eye (each of the
    /// coarser levels twice the last's).
    void setBounce(float intensity, float voxel) {
        bounceIntensity_ = intensity < 0.0f ? 0.0f : intensity;
        bounceVoxel_ = voxel > 0.01f ? voxel : 0.5f;
    }
    void setBounceFrame(uint32_t nodeId) { bounceFrameNodeId_ = nodeId; }
    uint32_t bounceFrameNodeId() const { return bounceFrameNodeId_; }
    /// Resolve the active bounce frame (or world identity when 0/destroyed):
    /// `outAnchor` is the f64 world origin of the frame, `outRT` stores the
    /// 3 rows of R^T (world -> bounce-frame orthonormal rotation).
    void resolveBounceFrame(const std::array<double, 3>& sceneOrigin,
                            double outAnchor[3], float outRT[3][3]) const;
    float bounceIntensity() const {
        const int b = qualityOverride().bounce;
        return b < 0 ? bounceIntensity_ : b == 0 ? 0.0f : (bounceIntensity_ > 0.0f ? bounceIntensity_ : 1.0f);
    }
    float bounceVoxel() const { return bounceVoxel_; }
    bool ssaoEnabled() const { return QualityOverride::pick(qualityOverride().ssao, ssaoEnabled_ ? 1 : 0) == 1; }
    float ssaoRadius() const { return ssaoRadius_; }
    float ssaoIntensity() const { return ssaoIntensity_; }
    float ssaoBias() const { return ssaoBias_; }

    /// Screen-space reflections on opaque surfaces. Runs right after the
    /// opaque passes, SSAO and decals (before translucents): a
    /// full-screen pass ray-marches the resolved opaque depth along the
    /// reflected view ray (`steps` linear steps over `maxDistance` world
    /// units + binary refine, `thickness` view-space acceptance) and blends
    /// the hit pixel's HDR color over the surface weighted by its
    /// reflectance * `intensity`, faded near screen borders (`edgeFade`,
    /// fraction of the viewport) and for camera-facing rays. Misses change
    /// nothing. Perspective and ortho cameras both supported.
    void setSSR(bool enabled, float maxDistance, int steps, float thickness,
                float intensity, float edgeFade) {
        ssrEnabled_     = enabled;
        ssrMaxDistance_ = maxDistance > 0.0f ? maxDistance : 30.0f;
        ssrSteps_       = steps < 4 ? 4 : (steps > 256 ? 256 : steps);
        ssrThickness_   = thickness > 0.0f ? thickness : 0.3f;
        ssrIntensity_   = intensity < 0.0f ? 0.0f : intensity;
        ssrEdgeFade_    = edgeFade < 0.0f
                            ? 0.0f : (edgeFade > 0.5f ? 0.5f : edgeFade);
    }
    bool ssrEnabled() const { return QualityOverride::pick(qualityOverride().reflections, ssrEnabled_ ? 1 : 0) == 1; }
    float ssrMaxDistance() const { return ssrMaxDistance_; }
    int ssrSteps() const { return ssrSteps_; }
    float ssrThickness() const { return ssrThickness_; }
    float ssrIntensity() const { return ssrIntensity_; }
    float ssrEdgeFade() const { return ssrEdgeFade_; }

    /// Depth-based depth-of-field, applied on the HDR image before bloom +
    /// tonemap. Geometry within focusDistance +/- focusRange (eye-space
    /// distance) stays sharp; the circle of confusion ramps to fully
    /// blurred by +/- 2*focusRange. `maxBlur` is the Gaussian radius in
    /// half-res texels (blur strength of the fully-defocused image).
    void setDepthOfField(bool enabled, float focusDistance, float focusRange,
                         float maxBlur) {
        dofEnabled_       = enabled;
        dofFocusDistance_ = focusDistance > 0.0f ? focusDistance : 10.0f;
        dofFocusRange_    = focusRange > 0.0f ? focusRange : 5.0f;
        dofMaxBlur_       = maxBlur > 0.0f ? maxBlur : 4.0f;
    }
    bool depthOfFieldEnabled() const { return dofEnabled_ && qualityOverride().lensEffects != 0; }
    float depthOfFieldFocusDistance() const { return dofFocusDistance_; }
    float depthOfFieldFocusRange() const { return dofFocusRange_; }
    float depthOfFieldMaxBlur() const { return dofMaxBlur_; }

    /// Load a 3D color-grading LUT from a horizontal strip image (`size`
    /// tiles of size x size laid out left to right; tile index = blue,
    /// tile x = red, tile y = green, all increasing top-down/left-right —
    /// the standard neutral-strip convention, e.g. a 16^3 LUT is a 256x16
    /// image). size 0 infers the cube side from the image height. The LUT
    /// is applied AFTER tonemapping + gamma, sampled trilinearly from a 3D
    /// texture; `amount` lerps between ungraded and graded (1 = full).
    /// Returns false (and clears nothing) on decode or layout failure.
    bool loadColorLUT(const std::string& path, int size, float amount);
    void clearColorLUT();
    bool hasColorLUT() const { return lutSize_ > 0 && !lutVoxels_.empty(); }
    void setColorLUTAmount(float a) { lutAmount_ = a < 0.0f ? 0.0f : a; }
    int colorLUTSize() const { return lutSize_; }
    float colorLUTAmount() const { return lutAmount_; }
    const std::vector<uint8_t>& colorLUTVoxels() const { return lutVoxels_; }
    /// Moves whenever the LUT's voxels change (the renderer re-uploads).
    uint64_t colorLUTGeneration() const { return lutGeneration_; }

    /// FXAA 3.11 (quality preset) on the final LDR image — always the last
    /// pass in the post stack. Complements MSAA: MSAA resolves geometry
    /// edges in HDR, FXAA additionally smooths shader/specular/post-pass
    /// aliasing on the LDR result; both can be enabled together.
    void setFXAA(bool enabled) { fxaaEnabled_ = enabled; }
    bool fxaaEnabled() const {
        const int aa = qualityOverride().antialiasing;
        return aa == QualityOverride::AaApp ? fxaaEnabled_ : aa == QualityOverride::AaFxaa;
    }

    /// Dither the tonemapped image as it is written at 8 bits a channel (on
    /// by default): a triangular noise of one level, fixed per pixel, so a
    /// slow gradient (a sky, haze) does not band into plateaus. Off gives
    /// the exact quantised values, for tests that read single pixels.
    void setDither(bool enabled) { ditherEnabled_ = enabled; }
    bool ditherEnabled() const { return QualityOverride::pick(qualityOverride().dither, ditherEnabled_ ? 1 : 0) == 1; }

    /// Tonemap for an HDR display instead (set by the engine: Engine::
    /// setHdrOutput): the output is BT.2100 PQ in RGBA16F, SDR white at 203
    /// nits; below SDR white the picture is the SDR one, and above it the
    /// highlights the SDR curve compresses into its last few levels go on up
    /// to about 1000 nits. The compositor carries it back to sRGB for an SDR
    /// target, and reads of it (capture, inspection) are sRGB too.
    void setHdrOutput(bool on) { hdrOutput_ = on; }
    bool hdrOutput() const { return hdrOutput_; }

    /// The frame's GPU target in milliseconds (2.78 by default: 360 fps on
    /// the 4090): the world service (world/world_service.h) spends what the
    /// frame leaves under it on world tiles, and only its floor when the
    /// frame runs over it.
    void setFrameTargetMs(float ms) { frameTargetMs_ = ms > 0.0f ? ms : 2.78f; }
    float frameTargetMs() const {
        const float v = qualityOverride().frameBudgetMs;
        return v > 0.0f ? v : frameTargetMs_;
    }

    void setWind(float dirX, float dirY, float dirZ,
                 float strength, float frequency) {
        windDir_[0] = dirX; windDir_[1] = dirY; windDir_[2] = dirZ;
        windStrength_ = strength;
        windFreq_ = frequency;
    }
    void advanceWindTime(float dt) { windTime_ += static_cast<double>(dt); }
    void resetWindTime() { windTime_ = 0.0; }
    float windTime() const { return static_cast<float>(windTime_); }
    double windTimeExact() const { return windTime_; }
    /// The oscillator clock: the wind clock modulo kWindClockPeriod, reduced
    /// in double (the camera block's windParams.w).
    float windClock() const { return static_cast<float>(std::fmod(windTime_, kWindClockPeriod)); }

    /// The wind field vegetation bends with (wind_field.h). It blows along
    /// setWind's direction; a light breeze until set.
    void setWindField(const WindFieldParams& p) { windField_ = p; }
    const WindFieldParams& windFieldParams() const { return windField_; }
    WindFieldState windField() const { return windFieldState(windDir_, windField_, windTime()); }
    /// How wet what is lit is, 0 dry to 1 rained on (common/gbuffer.bk's
    /// wetted; the camera block's windGust.w).
    void setWetness(float amount) { wetness_ = std::clamp(amount, 0.0f, 1.0f); }
    float wetness() const { return wetness_; }
    /// The drawn look (drawn_look.h): surfaces lit as a drawing's are.
    void setDrawn(const DrawnLook& look) { drawn_ = look; }
    const DrawnLook& drawn() const { return drawn_; }
    /// What is seen through from the eye to a place (scene.setClearView).
    void setClearView(const ClearView& view) { clearView_ = view; }
    const ClearView& clearView() const { return clearView_; }
    /// How deep snow lies on what is level and open at y 0, 0 none to 1
    /// thick on it all (below 0: none till higher up), and how much deeper
    /// for each unit up (common/gbuffer.bk's snowed; the camera block's snow).
    void setSnow(float cover, float rise) { snow_[0] = cover; snow_[1] = rise; }
    float snowCover() const { return snow_[0]; }
    float snowRise() const { return snow_[1]; }
    /// How far a plant `height` tall (node units) under `world` can sway:
    /// the culling pad of a node carrying vegetation records (0 in a calm).
    float vegetationReach(float height, const bromath::Mat4& world) const;

    static constexpr float kDefaultContactShadowPixels = 16.0f;
    /// The side of the receiver's PCF grid: 1 (one hardware-bilinear tap), 3
    /// (3x3 taps, a 4-texel tent — default) or 5 (5x5 taps, softer). The
    /// shadow maps' resolution is not set: their pages are a texel a pixel
    /// wherever they are sampled (world/shadow_pages.h). `contactPixels`: how
    /// far, in pixels, the sun's contact shadows march toward it over the
    /// depth (0 turns them off).
    void setShadowQuality(int pcfTaps, float contactPixels) {
        shadowPCFTaps_ = (pcfTaps >= 5) ? 5 : (pcfTaps >= 3) ? 3 : 1;
        contactShadowPixels_ = contactPixels > 0.0f ? contactPixels : 0.0f;
    }
    int shadowPCFTaps() const {
        const int t = qualityOverride().shadowTaps;
        return t > 0 ? t : shadowPCFTaps_;
    }
    float contactShadowPixels() const {
        const float c = qualityOverride().contactShadows;
        return c >= 0.0f ? c : contactShadowPixels_;
    }

    void setShowLightIcons(bool on) { showLightIcons_ = on; }
    bool showLightIcons() const { return showLightIcons_; }

    /// Frustum culling for the forward + shadow passes. Default on; the
    /// escape hatch exists for debugging and regression bisecting.
    void setFrustumCulling(bool on) { frustumCullingEnabled_ = on; }
    bool frustumCullingEnabled() const { return frustumCullingEnabled_; }

    /// Internal render-resolution multiplier (clamped 0.25-2.0). Every frame
    /// target resizes to canvas*scale on the next frame; the compositor
    /// samples the result at the CSS element box, so layout, picking and
    /// camera aspect are unaffected.
    void setRenderScale(float s) {
        renderScale_ = s < 0.25f ? 0.25f : (s > 2.0f ? 2.0f : s);
    }
    float renderScale() const { return std::clamp(renderScale_ * qualityOverride().resolution, 0.25f, 2.0f); }
    /// Device px per CSS px of the display (the engine's render scale, 2 on
    /// Retina); multiplies renderScale in the render-target size.
    void setDeviceScale(float s) { deviceScale_ = s > 0.0f ? s : 1.0f; }

    /// Scaled render-target size: CSS canvas size * renderScale * deviceScale,
    /// at least 1. The canvas (CSS) size stays the contract for picking,
    /// aspect and compositing.
    int targetWidth() const;
    int targetHeight() const;

    /// MSAA sample count for the HDR 3D passes. 0/1 = off; clamped to what
    /// the device supports for the HDR formats when the targets are
    /// allocated (the stored value is the request, not the clamp).
    void setMSAA(int samples) { msaaSamples_ = samples < 2 ? 0 : samples; }
    int msaaSamples() const {
        switch (qualityOverride().antialiasing) {
        case QualityOverride::AaApp: return msaaSamples_;
        case QualityOverride::AaMsaa2: return 2;
        case QualityOverride::AaMsaa4: return 4;
        case QualityOverride::AaMsaa8: return 8;
        default: return 0;
        }
    }

    /// Temporal antialiasing (vulkan/post/pass_temporal.h): the scene is
    /// drawn at `scale` (0.5..1) of the target's size a side, through a
    /// camera moved by a part of a pixel a render, and gathered over the
    /// renders at the target's size. `sharpness` (0..1): how far the tonemap
    /// sharpens what that softens.
    void setTemporalAA(bool on, float scale, float sharpness) {
        temporalAA_ = on;
        temporalScale_ = scale < 0.5f ? 0.5f : scale > 1.0f ? 1.0f : scale;
        temporalSharpness_ = sharpness < 0.0f ? 0.0f : sharpness > 1.0f ? 1.0f : sharpness;
    }
    bool temporalAA() const {
        const int aa = qualityOverride().antialiasing;
        return aa == QualityOverride::AaApp ? temporalAA_ : aa == QualityOverride::AaTemporal;
    }
    float temporalScale() const {
        if (!temporalAA()) return 1.0f;
        const float s = qualityOverride().temporalScale;
        return s > 0.0f ? std::clamp(s, 0.5f, 1.0f) : (temporalAA_ ? temporalScale_ : 1.0f);
    }
    float temporalSharpness() const {
        if (!temporalAA()) return 0.0f;
        const float s = qualityOverride().sharpness;
        return s >= 0.0f ? std::min(s, 1.0f) : (temporalAA_ ? temporalSharpness_ : 0.3f);
    }

    /// Culling counters from the most recent render3D().
    const CullStats& cullStats() const { return cullStats_; }

    // --- Environment ---

    /// Image-based lighting from an equirect HDR (any format broimage
    /// decodes as float). The panorama is decoded here and kept as RGBA half
    /// floats until the GPU side takes it (takeEnvironmentPixels), which
    /// bakes the radiance cube, its irradiance and its GGX prefilter on the
    /// next frame (scene/vulkan/lighting/scene_environment.h). The lit shaders then
    /// use them for their ambient and the sky shows the cube when the
    /// atmosphere is off. False (and the previous environment kept) when the
    /// file does not decode or is larger than the device's image limit; an
    /// empty path clears and returns true. A bake that still fails (out of
    /// device memory) clears the environment, so hasEnvironment() turns false.
    bool loadEnvironment(const std::string& hdrPath);
    /// The same from pixels: linear radiance, `channels` floats a texel (1 to
    /// 4; alpha is not looked at), row 0 the zenith. False with the reason in
    /// `err`, and the previous environment kept, when the device cannot hold
    /// them as one image. `name` is what the log calls it, not empty.
    bool setEnvironmentPixels(const float* pixels, int width, int height, int channels, const std::string& name,
                              std::string& err);
    void clearEnvironment();
    bool hasEnvironment() const { return !envPath_.empty(); }
    const std::string& environmentPath() const { return envPath_; }
    /// Moves whenever the environment is loaded or cleared.
    uint64_t environmentGeneration() const { return envGeneration_; }
    int environmentWidth() const { return envWidth_; }
    int environmentHeight() const { return envHeight_; }
    /// The decoded panorama (RGBA16F, top row first), handed over once:
    /// empty after the first call per load.
    std::vector<uint16_t> takeEnvironmentPixels() { return std::move(envPixels_); }

    /// The atmosphere (scene/world/atmosphere.h): with it on, the sky, the
    /// air in front of every surface and the sky's light on them are its
    /// (scene/vulkan/lighting/scene_atmosphere.h).
    void setAtmosphere(const AtmosphereParams& a) { atmosphere_ = a; }
    const AtmosphereParams& atmosphere() const { return atmosphere_; }

    /// Tables of the atmosphere, read back from the GPU (waits for the last
    /// render): bro_atmosphere_test's check of them against a reference.
    /// False when nothing has been rendered with the atmosphere on.
    bool readAtmosphereTables(vk::AtmosphereTables& out);

    /// Hardware SceneRayWorld ray-query batch service (false on --no-gpu / BRO_RAY_QUERY=0).
    bool hasGpuRayWorld() const;
    /// The sample count frames draw with: msaaSamples() clamped to what the device supports (1 off the GPU).
    int msaaSamplesInUse() const;
    /// The rays of the picture need not meet all there is: a render may leave
    /// out of their world what is far off and small (buildDrawLists), and says
    /// so here. Once somebody asks with rays of their own it leaves out nothing
    /// again; a question before the next render is refused, and answered by the CPU.
    bool raysAsked() const { return raysAsked_; }
    void noteRayWorldShort(bool isShort) { rayWorldShort_ = isShort; }
    bool raycastBatchGpu(const double* origins, const float* dirs, const float* maxDists, size_t maxDistStride,
                         size_t count, uint32_t mask, float* outHits9, render::ComputeBuffer* outGpuBuf = nullptr);
    bool raycastTensorGpu(const render::ComputeBuffer& originsBuf, uint32_t origCols,
                          const render::ComputeBuffer& dirsBuf, uint32_t dirCols,
                          const render::ComputeBuffer* maxDistBuf, float sharedMax, size_t count,
                          uint32_t mask, bool maskValidW, render::ComputeBuffer& outBuf);
    uint64_t queueAsyncRays(std::span<const RtRayQueryDesc> rays, uint32_t mask = 1u);
    bool pollAsyncRays(uint64_t& outBatchId, std::vector<RtRayQueryHit>& outHits);

    void  setEnvironmentIntensity(float i) { envIntensity_ = (i < 0.0f) ? 0.0f : i; }
    float environmentIntensity() const { return envIntensity_; }

    void  setEnvironmentRotation(float r) { envRotation_ = r; }
    float environmentRotation() const { return envRotation_; }

    /// Whether the environment also draws as the sky behind the scene (the
    /// default). Off, it only lights and reflects: where nothing draws the
    /// frame stays clear and what is behind the canvas shows, while
    /// reflection probes still see the panorama.
    void setEnvironmentBackground(bool on) { envBackground_ = on; }
    bool environmentBackground() const { return envBackground_; }

    void setStarfield(const StarfieldParams& s) { starfield_ = s; }
    const StarfieldParams& starfield() const { return starfield_; }

    // --- Custom mesh shaders ---

    /// Which mesh pipeline a custom-shader variant targets: the hook entry
    /// points of draw/mesh_main.bk (mesh_hook_vert, mesh_hook_skinned_vert,
    /// mesh_hook_instanced_vert) and draw/volume.bk's for a volume.
    enum class CustomShaderTarget : uint8_t { Static, Skinned, Instanced, Volume };

    /// Compile a volume's brokernel hook module (`file` names it in
    /// diagnostics), so setShaderModule can report errors at set time.
    bool compileVolumeModule(const std::string& module, const std::string& file,
                             const std::vector<std::pair<std::string, std::string>>& modules, std::string& errOut,
                             const std::vector<std::pair<std::string, double>>& knobs = {});
    bool compileShaderModule(CustomShaderTarget target, const std::string& module, const std::string& file,
                             const std::vector<std::pair<std::string, std::string>>& modules, bool& hasVertexOut,
                             std::string& errOut,
                             const std::vector<std::pair<std::string, double>>& knobs = {});
    /// Start compiling every stage a hook set for `target` may draw with
    /// (setShaderAsync), each on a thread of its own; the function returned
    /// is true once all are built. compileShaderModule then takes them built.
    static std::function<bool()> prepareShaderModule(CustomShaderTarget target, const std::string& module,
                                                     const std::string& file,
                                                     const std::vector<std::pair<std::string, std::string>>& modules,
                                                     const std::vector<std::pair<std::string, double>>& knobs = {});

    // Every hook compiles again: its file re-read from disk when it names
    // one, and a source of `sources` ({name, source}) in place of its file's
    // or an imported module's of that name.
    void reloadShaders(const std::vector<std::pair<std::string, std::string>>& sources = {});
    bool shaderStats(uint32_t nodeId, NodeShaderStats& out);
    std::vector<SceneNodeProbeResult> probe(int x, int y);
    /// Renders `frames` frames with every custom mesh fragment stage timed by
    /// source function (the subgroup clock); empty without VK_KHR_shader_clock.
    std::vector<SceneNodeProfileResult> profileShaders(int frames);

    // --- What the GPU passes read each frame ---

    /// Conservative world-space AABB for a cullable node (Mesh incl. skinned,
    /// InstancedMesh, GaussianSplat, Particles3D, Decal). Returns nullopt when
    /// the node has no valid bounds — such nodes draw unconditionally.
    /// `margin` false leaves out a mesh's cullMargin (the sun's shadow depth
    /// range: a margin of "anywhere" would spread its precision over it).
    std::optional<bromath::AABB3> nodeWorldBounds(SceneNode* n, bool margin = true) const;

    /// Camera-frustum test for the forward passes: true when the node is
    /// provably outside this frame's view and safe to skip. Never true while
    /// culling is disabled or when the node has no valid bounds.
    bool cameraCulled(SceneNode* n) const;
    /// This frame's camera frustum while culling is active, else null.
    const bromath::Frustum* cullingFrustum() const { return cullingActive_ ? &cameraFrustum_ : nullptr; }

    const float* windDir() const { return windDir_; }
    float windStrength() const { return windStrength_; }
    float windFrequency() const { return windFreq_; }

    /// This frame's lights (at most 32, root-attached and visible), or the
    /// implicit sun when the scene declares none. The shadow plan's per-light
    /// arrays are indexed like this list. The lights that give light come
    /// first; frameLitLights() of them. Those past it (intensity or colour
    /// zero: a moon by day) are kept for their direction (the sky's sun) but
    /// not shaded, so a dark light costs a surface nothing.
    const std::vector<LightNode*>& frameLights() const { return frameLights_; }
    const std::vector<LightNode*>& frameLocalLights() const { return frameLocalLights_; }
    const std::vector<const class InteriorVolumeNode*>& frameInteriorVolumes() const { return frameInteriorVolumes_; }
    int frameLitLights() const { return frameLitLights_; }

    /// This frame's shadow plan (see shadow_plan.h).
    const ShadowPlan& shadowPlan() const { return shadowPlan_; }
    /// The cached shadow pages' policy: the world service's shadow jobs are
    /// its wants, and its grants go back to it (vk::SceneShadowPages).
    ShadowPages& shadowPages() { return shadowPages_; }
    /// How node `nodeId` casts this frame (ShadowMotion; Still for a node
    /// the planner did not meet).
    ShadowMotion shadowMotion(uint32_t nodeId) const;
    /// Every cached shadow page is redrawn (their depth is gone).
    void invalidateShadowPages() { shadowPages_.invalidateAll(); }

private:
    // The bridge made and the frame's lights, culling and shadows prepared,
    // for a frame probe / profileShaders render outside the engine's loop.
    bool prepareInspectFrame();
    // compileShaderModule's answers by all a check compiles from: a module
    // set on node after node is checked once (until reloadShaders).
    struct ShaderCheck {
        bool ok = false;
        bool hasVertex = false;
        bool hasVertexPos = false;
        std::string err;
    };
    std::unordered_map<std::string, ShaderCheck> shaderChecks_;

    // Rebuilds frameLights_ (UBO + shadowed lights) and frameLocalLights_
    // (bounded non-shadowed point/spot lights for tiled culling). Sets
    // `hasExplicitLight` if any visible LightNode exists on the graph, and
    // returns how many UBO lights cast shadows.
    int collectLights(std::vector<LightNode*>& out, std::vector<LightNode*>& outLocal,
                      bool& hasExplicitLight) const;
    void collectInteriorVolumes(std::vector<const class InteriorVolumeNode*>& out) const;

    // Implicit directional sun used when the scene declares no lights, so
    // meshes are never pitch black. Per-renderer (configured once in the
    // constructor, never mutated afterwards).
    LightNode implicitSun_;
    std::vector<LightNode*> frameLights_;
    std::vector<LightNode*> frameLocalLights_;
    std::vector<const class InteriorVolumeNode*> frameInteriorVolumes_;
    int frameLitLights_ = 0;

    // --- Shadow planner (scene_renderer_shadow.cpp) ---
    // Meets the frame's casters (their motion, and what their changes
    // invalidate), sets the shadowed lights' maps, hands the paging the
    // marking passes' requests and plans the frame (shadowPlan_ and the page
    // counters of cullStats_). The Vulkan shadow pass draws what it plans and
    // counts the casters it draws and culls.
    void prepareShadows(const std::vector<LightNode*>& lights);
    // The casters (shadowMotion_, the casters' states, the local pages what
    // moves makes stale) and their bounds' union, cull margins in (where shadows can
    // fall) and out (the sun's depth range).
    void gatherShadowCasters(bromath::AABB3& casterBounds, bromath::AABB3& depthBounds);
    /// The bounds of what the camera sees out to `reach` (0: its far plane).
    bromath::AABB3 seenBounds(float reach) const;


    /// The graph this renderer draws. Outlives the renderer (the graph owns
    /// it by value); nodes/camera/canvas state are read through it.
    SceneGraph& graph_;

    // Render-target settings
    float renderScale_ = 1.0f;   // internal-resolution multiplier
    float deviceScale_ = 1.0f;   // display device px per CSS px
    int msaaSamples_ = 0;        // requested sample count; 0/1 = off
    bool temporalAA_ = false;
    float temporalScale_ = 1.0f;
    float temporalSharpness_ = 0.3f;

    bool hasMeshContent_ = false;

    int wholeFrames_ = 0;   // drawn since one that left draws out, up to kReadBack

    // Distance fog. Linear ramp (start/end) or, when fogDensity_ > 0,
    // exponential-squared height fog (see setFogExp).
    float fogStart_ = 0.0f;
    float fogEnd_ = 0.0f;
    float fogColor_[3] = {0.0f, 0.0f, 0.0f};
    float fogDensity_ = 0.0f;
    float fogHeightFalloff_ = 0.0f;
    float fogStartDist_ = 0.0f;

    // Tonemap + exposure
    ToneMap toneMap_ = ToneMap::ACES;
    int debugView_ = 0;
    std::vector<std::pair<std::string, int>> pageWork_;   // setPageWork's, by kind in order set
    ExposureSettings exposure_;
    float pendingExposureDt_ = 0.0f;   // scene time since the last render
    CameraMotionTracker comfortTracker_;   // camera_comfort.h
    float exposureDt_ = 0.0f;          // this render's
    float gamma_ = 2.2f;
    float whiteBalance_ = 0.0f;
    float nightVision_ = 0.0f;
    float ambientColor_[4] = {0.03f, 0.03f, 0.03f, 0.0f};  // a: 1 beside the atmosphere's light
    float groundBounce_[3] = {0.0f, 0.0f, 0.0f};

    // Wind sway (vertex shader displacement)
    float windDir_[3] = {1.0f, 0.0f, 0.0f};
    float windStrength_ = 0.0f;
    float windFreq_ = 1.5f;
    double windTime_ = 0.0;   // double: the oscillators' phases stay exact after hours
    WindFieldParams windField_;
    float wetness_ = 0.0f;
    DrawnLook drawn_;
    ClearView clearView_;
    float snow_[2] = {0.0f, 0.0f};   // setSnow: cover, rise

    // Editor affordance: render a marker icon per LightNode and include
    // them in raycast results.
    bool showLightIcons_ = false;

    // --- Frustum culling ---
    bool frustumCullingEnabled_ = true;
    // Per-frame state set at the top of render3D(): world-space camera
    // frustum (valid while cullingActive_) + drawn/culled counters.
    bool cullingActive_ = false;
    bromath::Frustum cameraFrustum_;
    CullStats cullStats_;

    std::unique_ptr<vk::SceneVkBridge> vkBridge_;
    bool inspect_ = false;   // setInspect
    static inline render::VulkanContext* defaultVulkanContext_ = nullptr;

    // --- SSAO ---
    bool  ssaoEnabled_   = false;
    float ssaoRadius_    = 0.5f;
    float ssaoIntensity_ = 1.0f;
    float bounceIntensity_ = 1.0f;
    float bounceVoxel_ = 0.5f;
    uint32_t bounceFrameNodeId_ = 0;
    float ssaoBias_      = 0.025f;

    // --- SSR ---
    bool  ssrEnabled_     = false;
    float ssrMaxDistance_ = 30.0f;
    int   ssrSteps_       = 48;
    float ssrThickness_   = 0.3f;
    float ssrIntensity_   = 1.0f;
    float ssrEdgeFade_    = 0.1f;

    // --- Depth of field ---
    bool  dofEnabled_       = false;
    float dofFocusDistance_ = 10.0f;
    float dofFocusRange_    = 5.0f;
    float dofMaxBlur_       = 4.0f;

    // --- 3D color-grading LUT ---
    int    lutSize_   = 0;
    float  lutAmount_ = 1.0f;
    std::vector<uint8_t> lutVoxels_;   // size^3 RGBA8, r fastest
    uint64_t lutGeneration_ = 0;

    // --- FXAA ---
    bool  fxaaEnabled_ = false;
    bool  ditherEnabled_ = true;
    bool  hdrOutput_ = false;
    float frameTargetMs_ = 2.78f;

    // --- Tilt-shift ---
    bool  tiltEnabled_     = false;
    float tiltFocusCenter_ = 0.5f;
    float tiltFocusWidth_  = 0.12f;
    float tiltFeather_     = 0.25f;
    float tiltStrength_    = 2.0f;
    float tiltSaturation_  = 1.0f;
    float tiltContrast_    = 1.0f;

    // --- Bloom ---
    bool  bloomEnabled_   = false;
    float bloomThreshold_ = 1.0f;
    float bloomIntensity_ = 0.0f;
    float bloomStrength_  = 2.0f;

    // --- Shadow planner state ---
    int shadowPCFTaps_ = 3;       // PCF grid side: 1, 3 or 5 (see setShadowQuality)
    float contactShadowPixels_ = kDefaultContactShadowPixels;
    ShadowPages shadowPages_;
    ShadowCasters shadowCasterStates_;
    // The most instances of a moving batch told apart (ShadowCasters::caster's
    // parts), and one batch's, kept for its storage.
    static constexpr size_t kCasterParts = 64;
    std::vector<bromath::AABB3> casterParts_;
    // The voxel worlds' casting regions, keyed by node and region id.
    ShadowCasters voxelCasterStates_;
    ShadowPlan shadowPlan_;
    bool raysAsked_ = false, rayWorldShort_ = false;
    // This frame's casters that are not still (ShadowMotion), by node id.
    std::unordered_map<uint32_t, ShadowMotion> shadowMotion_;

    // --- Environment state ---
    std::string envPath_;
    std::vector<uint16_t> envPixels_;
    int envWidth_ = 0;
    int envHeight_ = 0;
    uint64_t envGeneration_ = 0;
    float  envIntensity_ = 1.0f;
    float  envRotation_ = 0.0f;
    bool   envBackground_ = true;
    AtmosphereParams atmosphere_;
    StarfieldParams starfield_;
};

} // namespace bro::scene
