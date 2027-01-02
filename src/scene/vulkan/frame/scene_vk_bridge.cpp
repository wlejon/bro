#include "scene/vulkan/frame/scene_vk_bridge.h"

#include "render/pixel_convert.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_util.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/pass_billboard.h"
#include "scene/vulkan/draw/pass_decal.h"
#include "scene/vulkan/draw/pass_volume.h"
#include "scene/vulkan/draw/pass_voxel_dag.h"
#include "scene/vulkan/post/pass_dof.h"
#include "scene/vulkan/lighting/pass_atmosphere.h"
#include "scene/vulkan/lighting/pass_deferred_light.h"
#include "scene/vulkan/lighting/pass_environment.h"
#include "scene/vulkan/lighting/pass_light_cull.h"
#include "scene/vulkan/draw/pass_gaussian_splat.h"
#include "scene/vulkan/draw/pass_opaque_splat.h"
#include "scene/vulkan/draw/pass_mesh.h"
#include "scene/vulkan/draw/pass_draw_counts.h"
#include "scene/vulkan/draw/pass_particles.h"
#include "scene/vulkan/post/pass_postfx.h"
#include "scene/vulkan/lighting/pass_reflection_probe.h"
#include "scene/vulkan/shadow/pass_shadow.h"
#include "scene/vulkan/shadow/pass_shadow_copy.h"
#include "scene/vulkan/shadow/pass_shadow_history.h"
#include "scene/vulkan/shadow/pass_shadow_mark.h"
#include "scene/vulkan/frame/pass_snapshot.h"
#include "scene/vulkan/post/pass_ssao.h"
#include "scene/vulkan/post/pass_ssr.h"
#include "scene/vulkan/post/pass_temporal.h"
#include "scene/vulkan/rt/pass_rt_gi.h"
#include "scene/vulkan/rt/pass_rt_reflections.h"
#include "scene/vulkan/world/pass_world_service.h"
#include "scene/vulkan/draw/scene_draw_list.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/lighting/scene_lighting.h"
#include "util/log.h"

#include "scene/vulkan/frame/scene_cpu_stalls.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"
#include <algorithm>
#include <cmath>

namespace bro::scene::vk {

SceneVkBridge::SceneVkBridge(render::VulkanContext& context)
    : device_(context),
      allocator_(device_),
      resources_(allocator_),
      gpu_{device_, allocator_, defaults_, targets_, resources_, meshes_, environment_, world_, atmosphere_, shadows_, casters_,
           deferred_, layers_, bounce_, rt_},
      timer_(context) {
    // The frame, in order. A pass draws into the HDR scope or brings its own
    // targets; the graph does every shared transition (scene_frame_graph.h).
    // The shadow pages the frame draws are drawn into the scratch target,
    // the redrawn ones then copied into the pool; the overlays are sampled
    // where they were drawn. The atmosphere's froxels run on the async
    // compute queue where there is one, and the graphics waits for them at
    // their first reader (the opaque meshes; the sky itself on a frame the
    // world service remade the atmosphere's tables). GPU-counted draws get
    // their commands before any pass draws them.
    auto voxelDag = std::make_unique<PassVoxelDag>();
    PassVoxelDag& voxelDagPass = *voxelDag;
    auto& drawCounts = static_cast<PassDrawCounts&>(graph_.add(std::make_unique<PassDrawCounts>()));
    graph_.add(std::make_unique<PassShadowCopyIn>());
    graph_.add(std::make_unique<PassShadow>());
    // The voxel worlds cast into the same pages (their pools synced here
    // first, for the colour pass later the same frame).
    graph_.add(std::make_unique<PassVoxelShadow>(voxelDagPass));
    graph_.add(std::make_unique<PassShadowCopy>());
    graph_.add(std::make_unique<PassLightCull>());
    graph_.add(std::make_unique<PassFrameUniforms>());
    graph_.add(std::make_unique<PassRtBuild>(voxelDagPass));   // (its hooks read the frame's uniforms alone)
    graph_.add(std::make_unique<PassWorldService>());
    graph_.add(std::make_unique<PassAtmosphere>());
    graph_.add(std::make_unique<PassReflectionProbe>());
    graph_.add(std::make_unique<PassEnvironment>());
    auto opaqueSplats = std::make_unique<PassOpaqueSplat>();
    graph_.add(std::make_unique<PassOpaqueSplatRaster>(*opaqueSplats));
    graph_.add(std::make_unique<PassOpaque>());
    graph_.add(std::move(opaqueSplats));
    graph_.add(std::make_unique<PassVoxelDagPreDepth>());
    graph_.add(std::move(voxelDag));
    // The opaque culled draws' instances that this depth shows and the
    // opaque pass, drawing the ones seen last frame, left out.
    graph_.add(std::make_unique<PassInstanceOcclusion>(drawCounts));
    graph_.add(std::make_unique<PassOpaqueLate>());
    // The pages the opaque surfaces' pixels need, for the next plans.
    graph_.add(std::make_unique<PassShadowMark>());
    graph_.add(std::make_unique<PassDepthSnapshot>());
    // Decals paint the G-buffer, so the light lights them as the surface
    // under them; SSR runs before anything blended, which draws over both.
    graph_.add(std::make_unique<PassDecal>());
    auto& ssao = static_cast<PassSSAO&>(graph_.add(std::make_unique<PassSSAO>()));
    auto& shadowHistory = static_cast<PassShadowHistory&>(graph_.add(std::make_unique<PassShadowHistory>()));
    graph_.together();   // (the rays' world, and the shadows, are written by here)
    auto& rtGi = static_cast<PassRtGi&>(graph_.add(std::make_unique<PassRtGi>()));
    auto& rtRefl = static_cast<PassRtReflections&>(graph_.add(std::make_unique<PassRtReflections>(rtGi)));
    graph_.add(std::make_unique<PassDeferredLight>(ssao, shadowHistory, &rtGi, &rtRefl));
    // The light the surfaces just sent out, gathered for the next frame's
    // bounce (scene_bounce.h).
    graph_.add(std::make_unique<PassBounce>());
    auto& near = static_cast<PassVolumeNear&>(graph_.add(std::make_unique<PassVolumeNear>()));
    auto& volumes = static_cast<PassVolume&>(graph_.add(std::make_unique<PassVolume>(near)));
    graph_.add(std::make_unique<PassVolumeComposite>(volumes));
    graph_.add(std::make_unique<PassColorSnapshot>());
    graph_.add(std::make_unique<PassSSR>());
    auto& translucent = static_cast<PassTranslucent&>(graph_.add(std::make_unique<PassTranslucent>()));
    graph_.add(std::make_unique<PassTranslucentComposite>(translucent));
    auto splatsPass = std::make_unique<PassGaussianSplat>();
    auto& splatsRef = *splatsPass;
    graph_.add(std::make_unique<PassGaussianSplatSort>(splatsRef));
    graph_.add(std::move(splatsPass));
    graph_.add(std::make_unique<PassParticles>());
    graph_.add(std::make_unique<PassBillboard>());
    // (Before the renders are gathered: a render's depth is its own, moved by
    // its jitter, and what it says is out of focus flickers until gathered.)
    graph_.add(std::make_unique<PassDoF>());
    auto& temporal = static_cast<PassTemporal&>(graph_.add(std::make_unique<PassTemporal>()));
    graph_.add(std::make_unique<PassFleeting>());
    graph_.add(std::make_unique<PassParticles>(true));   // under temporal AA: over the gathered frame
    temporal.readExposure(static_cast<PassPostFx&>(graph_.add(std::make_unique<PassPostFx>())));
    graph_.add(std::make_unique<PassOverlay>());
    graph_.add(std::make_unique<PassTiltShift>());
    graph_.add(std::make_unique<PassFxaa>());
}

SceneVkBridge::~SceneVkBridge() {
    device_.waitIdle();
    allocator_.destroyBuffer(readbackBuffer_);
    allocator_.destroyBuffer(inspectBuffer_);
    drawStats_.cleanup(allocator_);
    graph_.cleanup(gpu_);
    casters_.cleanup(gpu_);
    shadows_.cleanup(gpu_);
    atmosphere_.cleanup(gpu_);
    meshes_.cleanup(gpu_);
    deferred_.cleanup(device_);
    layers_.cleanup();
    bounce_.cleanup(allocator_);
    rt_.cleanup(gpu_);
    gbufferExport_.cleanup(gpu_);
    environment_.cleanup(device_, allocator_);
    resources_.cleanup();
    targets_.cleanup(allocator_);
    defaults_.cleanup(device_, allocator_);
    device_.shutdown();
}

bool SceneVkBridge::init() {
    if (!device_.init()) {
        LOG_ERROR("SceneVkBridge: Failed initializing the scene device");
        return false;
    }
    // The slowest stages a scene compiles, begun beside one another on the
    // compile pool while the setup below compiles the rest in turn.
    const bool hasRayQuery = device_.context().hasRayQuery();
    SceneDeferredLight::prefetch(hasRayQuery);
    SceneLayers::prefetch();
    SceneRayWorld::prefetch(hasRayQuery);
    PassRtGi::prefetch(hasRayQuery);
    PassRtReflections::prefetch(hasRayQuery);
    if (!defaults_.setup(device_, allocator_) || !targets_.setup(device_, allocator_) || !meshes_.setup(gpu_) ||
        !environment_.setup(device_, allocator_, defaults_) || !atmosphere_.setup(gpu_) || !shadows_.setup(gpu_) ||
        !casters_.setup(gpu_) || !deferred_.setup(device_, defaults_) ||
        !layers_.setup(device_, allocator_, defaults_) || !bounce_.setup(allocator_) || !rt_.setup(gpu_) ||
        !gbufferExport_.setup(gpu_) || !graph_.setup(gpu_)) {
        LOG_ERROR("SceneVkBridge: Failed setting up the scene renderer");
        return false;
    }
    timer_.init();   // a queue without timestamps leaves gpuMs() at -1
    ready_ = true;
    return true;
}

bool SceneVkBridge::lastRenderOverflowed() {
    if (!ready_ || layers_.uses() == layerUsesBefore_ || device_.lastFrameTicket() == 0) return false;
    return device_.context().queue().wait(device_.lastFrameTicket()) && layers_.overflowed();
}

bool SceneVkBridge::render3D(SceneGraph& graph, SceneRenderer& renderer, CullStats& stats) {
    layerUsesBefore_ = layers_.uses();
    if (!ready_) return false;
    const uint32_t outWidth = static_cast<uint32_t>(renderer.targetWidth());
    const uint32_t outHeight = static_cast<uint32_t>(renderer.targetHeight());
    if (outWidth == 0 || outHeight == 0) return false;
    // (Temporal upsampling draws the scene smaller than its output.)
    const float scale = renderer.temporalScale();
    const uint32_t width = std::max(1u, static_cast<uint32_t>(static_cast<float>(outWidth) * scale + 0.5f));
    const uint32_t height = std::max(1u, static_cast<uint32_t>(static_cast<float>(outHeight) * scale + 0.5f));

    // (The clock from here: a resize, every target rebuilt, is a stall too.)
    stalls::RenderClock clock;
    stalls::current() = &clock;
    const VkSampleCountFlagBits samples = targets_.supportedSamples(renderer.msaaSamples());
    const bool resized =
        targets_.ensure(allocator_, width, height, outWidth, outHeight, samples, renderer.hdrOutput());
    if (!targets_.valid() || !bounce_.ensure(allocator_, width, height)) {
        LOG_ERROR("SceneVkBridge: no render: the %ux%u %s could not be made", width, height,
                  targets_.valid() ? "bounce targets" : "render targets");
        stalls::current() = nullptr;
        return false;
    }
    if (resized) graph_.resize(gpu_, width, height);
    clock.step("targets");

    ++renderSerial_;
    resources_.beginRender();
    const bool readbackInline = readSinceRender_;
    readSinceRender_ = false;

    pipeline_async::takeSkips();   // (the frame's own from here)
    VkCommandBuffer cmd = device_.beginFrame();
    if (cmd == VK_NULL_HANDLE) {
        LOG_ERROR("SceneVkBridge: no render: no command buffer for frame %llu",
                  static_cast<unsigned long long>(renderSerial_));
        clock.finish();
        stalls::current() = nullptr;
        return false;
    }
    clock.step("begin frame");
    timer_.begin(cmd);
    SceneFrame frame(cmd, gpu_, graph, renderer);
    frame.stats = stats;
    frame.timer = &timer_;
    graph.rebaseOrigins();
    frame.view = SceneView::fromCamera(graph, width, height);
    // A fixed exposure set half a stop or more from the last render's is a
    // cut: the hour or the place jumped, and the light every history holds
    // (the temporal gather's, the volumes', the shadows') is another scene's;
    // at edges it would outline what is there in the old light. The index
    // skips one, and no history follows across it.
    {
        const ExposureSettings& ex = renderer.exposureSettings();
        const bool fixed = ex.mode == ExposureSettings::Mode::Fixed;
        const float ev = ex.ev100 - ex.compensation;
        if (fixed && lastFixed_ && std::fabs(ev - lastEv_) > 0.5f) ++historyCuts_;
        lastFixed_ = fixed;
        lastEv_ = ev;
    }
    frame.view.frameIndex = static_cast<uint32_t>(renderSerial_ + historyCuts_);
    frame.temporal = renderer.temporalAA() && renderer.debugView() == 0;
    frame.hdrResult = &targets_.hdr;
    if (frame.temporal) {
        frame.view.jitterBy(PassTemporal::jitter(frame.view.frameIndex, scale));
        const double since = renderer.windTimeExact() - gatheredTime_;
        if (since > 0.0 && since < 0.5) frame.view.sinceLast = static_cast<float>(since);
        gatheredTime_ = renderer.windTimeExact();
    }
    shadows_.beginFrame(gpu_, renderer);
    environment_.update(gpu_, cmd, renderer);
    atmosphere_.beginFrame(frame);
    clock.step("frame setup");
    gpu_.sunCover = sunCoverBuffer(renderer);
    frame.lighting = sceneLighting(renderer, gpu_, frame.view);
    writeCameraSet(frame);
    frame.rtActive = rt_.available() && qualityOverride().rayTracing && renderer.debugView() == 0;
    frame.ssao = renderer.ssaoEnabled();
    frame.ssr = !frame.rtActive && renderer.ssrEnabled() && renderer.ssrIntensity() > 0.0f && renderer.debugView() == 0;
    frame.dof = renderer.depthOfFieldEnabled() && renderer.debugView() == 0;
    frame.tilt = renderer.tiltShiftEnabled() && renderer.debugView() == 0;
    frame.fxaa = renderer.fxaaEnabled() && renderer.debugView() == 0;
    clock.step("lighting");
    buildDrawLists(frame, graph_.lanes());
    timer_.mark(cmd, "setup");
    clock.step("draw lists");

    graph_.run(frame);   // (each pass a step)

    // A frame whose compute no pass read (none declared it) still waits for
    // it before its end.
    frame.joinCompute();
    cmd = frame.cmd;

    lastCamera_.invProj = bromath::minverse(frame.view.steady().proj);
    lastCamera_.relView = frame.view.relView;
    lastCamera_.relViewProj = frame.view.steadyViewProj;
    lastCamera_.eye[0] = frame.view.origin[0] + static_cast<double>(frame.view.eye.x);
    lastCamera_.eye[1] = frame.view.origin[1] + static_cast<double>(frame.view.eye.y);
    lastCamera_.eye[2] = frame.view.origin[2] + static_cast<double>(frame.view.eye.z);

    // Inspection copies the render's result and depth out with it, with its
    // camera.
    const bool inspectCopy = (inspect_ || recorder_.isOpen()) && ensureInspectBuffer();
    if (inspectCopy) {
        recordInspectCopy(cmd);
        inspectCamera_ = lastCamera_;
    }
    // The result stays on the GPU for the compositor; it is copied out for
    // the CPU only when someone read the previous render's pixels.
    if (readbackInline && ensureReadbackBuffer()) {
        recordReadback(cmd);
    } else {
        SceneFrameGraph::transition(cmd, targets_.ldr, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    timer_.end(cmd);
    drawStats_.record(frame);
    const bool computeApart = frame.computeApart();
    if (computeApart) timer_.endCompute(frame.computeCmd);
    if (!device_.submitFrame(cmd)) {
        LOG_ERROR("SceneVkBridge: no render: frame %llu was not submitted",
                  static_cast<unsigned long long>(renderSerial_));
    } else {
        ++submittedRenders_;
        timer_.submitted(device_.lastFrameTicket());
        drawStats_.submitted(device_.lastFrameTicket());
        graph_.submitted(gpu_, device_.lastFrameTicket());
        shadows_.submitted(device_.lastFrameTicket());
        rt_.submitted(device_.lastFrameTicket());
        if (readbackInline && readbackBuffer_.isValid()) {
            readbackRecordedSerial_ = renderSerial_;
            readbackTicket_ = device_.lastFrameTicket();
        }
        if (inspectCopy) {
            inspectSerial_ = renderSerial_;
            inspectTicket_ = device_.lastFrameTicket();
            inspectW_ = targets_.outputWidth();
            inspectH_ = targets_.outputHeight();
        }
    }
    clock.step("submit");
    clock.finish();
    stalls::current() = nullptr;
    // What the frame skipped for want of a pipeline or a shader set: the
    // shadow pages drawn while a caster was skipped (PassShadow) lack it, so
    // once a frame skips nothing they are drawn again.
    frame.stats.pipelineSkips = pipeline_async::takeSkips();
    if (skippedLastFrame_ && frame.stats.pipelineSkips == 0) renderer.shadowPages().redrawLacking();
    skippedLastFrame_ = frame.stats.pipelineSkips > 0;
    stats = frame.stats;
    return frame.drewContent;
}

render::LayerImage SceneVkBridge::outputImage() const {
    const SceneVkImage& ldr = targets_.ldr;
    if (!ldr.isValid() || renderSerial_ == 0) return {};
    render::LayerImage out;
    out.image = ldr.image;
    out.view = ldr.view;
    out.sampler = ldr.sampler;
    out.layout = ldr.currentLayout;
    out.format = ldr.format;
    out.width = ldr.width;
    out.height = ldr.height;
    out.pq = targets_.hdrOutput();
    return out;
}

void SceneVkBridge::releaseNodes(std::span<const uint32_t> ids) {
    if (!ready_ || ids.empty()) return;
    resources_.releaseNodes(ids);
    graph_.releaseNodes(gpu_, ids);
}

bool SceneVkBridge::ensureReadbackBuffer() {
    const VkDeviceSize size =
        static_cast<VkDeviceSize>(targets_.outputWidth()) * targets_.outputHeight() * targets_.ldrBytes();
    if (readbackBuffer_.isValid() && readbackBuffer_.size >= size) return true;
    allocator_.destroyBuffer(readbackBuffer_);
    const auto& memProps = device_.context().memoryProperties();
    constexpr VkMemoryPropertyFlags kCached = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                              VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    const VkMemoryPropertyFlags flags = render::findMemoryType(memProps, ~0u, kCached)
        ? kCached
        : VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (!allocator_.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, flags, readbackBuffer_) ||
        !readbackBuffer_.mappedData) {
        LOG_ERROR("SceneVkBridge: Failed creating the readback buffer");
        allocator_.destroyBuffer(readbackBuffer_);
        return false;
    }
    return true;
}

// Copy the LDR result into the readback buffer, leaving the image sampleable.
void SceneVkBridge::recordReadback(VkCommandBuffer cmd) {
    SceneVkImage& ldr = targets_.ldr;
    SceneFrameGraph::transition(cmd, ldr, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    // The previous copy into the buffer (a frame the CPU never read) is done.
    render::cmdBufferBarrier(cmd, readbackBuffer_.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy region{};
    region.bufferRowLength = ldr.width;
    region.bufferImageHeight = ldr.height;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {ldr.width, ldr.height, 1};
    vkCmdCopyImageToBuffer(cmd, ldr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readbackBuffer_.buffer, 1, &region);
    render::cmdBufferBarrier(cmd, readbackBuffer_.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    SceneFrameGraph::transition(cmd, ldr, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void SceneVkBridge::setInspect(bool on) {
    if (inspect_ == on) return;
    inspect_ = on;
    inspector_.reset();
    inspectedSerial_ = inspectSerial_;   // (a copy before the switch is not compared)
    if (!on && !recorder_.isOpen()) releaseInspectBuffer();
}

bool SceneVkBridge::recordInspect(const std::string& path, int scale, std::string& err) {
    stopInspectRecording();
    keptSerial_ = inspectSerial_;   // (a copy before the recording is not kept)
    return recorder_.open(path, scale, err);
}

bool SceneVkBridge::keepInspect() {
    if (!recorder_.isOpen() || inspectSerial_ == 0 || inspectSerial_ == keptSerial_ || !inspectBuffer_.isValid())
        return false;
    if (inspectTicket_ == 0 || !device_.context().queue().wait(inspectTicket_)) {
        LOG_ERROR("SceneVkBridge: waiting for the inspection copy failed");
        return false;
    }
    keptSerial_ = inspectSerial_;
    const auto* base = static_cast<const uint8_t*>(inspectBuffer_.mappedData);
    recorder_.add(inspectCamera_, inspectW_, inspectH_, inspectDepth(), base);
    return true;
}

uint64_t SceneVkBridge::stopInspectRecording() {
    if (!recorder_.isOpen()) return 0;
    recorder_.close();
    if (!inspect_) releaseInspectBuffer();
    return recorder_.frames();
}

// Once the last render that copied into it is done.
void SceneVkBridge::releaseInspectBuffer() {
    if (!inspectBuffer_.isValid()) return;
    if (inspectTicket_ != 0) device_.context().queue().wait(inspectTicket_);
    allocator_.destroyBuffer(inspectBuffer_);
}

bool SceneVkBridge::ensureInspectBuffer() {
    // The output, then the depth (4 bytes).
    const VkDeviceSize size =
        static_cast<VkDeviceSize>(targets_.outputWidth()) * targets_.outputHeight() * (targets_.ldrBytes() + 4);
    if (inspectBuffer_.isValid() && inspectBuffer_.size >= size) return true;
    releaseInspectBuffer();
    const auto& memProps = device_.context().memoryProperties();
    constexpr VkMemoryPropertyFlags kCached = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                              VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    const VkMemoryPropertyFlags flags = render::findMemoryType(memProps, ~0u, kCached)
        ? kCached
        : VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (!allocator_.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, flags, inspectBuffer_) ||
        !inspectBuffer_.mappedData) {
        LOG_ERROR("SceneVkBridge: Failed creating the inspection buffer");
        allocator_.destroyBuffer(inspectBuffer_);
        return false;
    }
    return true;
}

// The LDR result, then the depth, into the inspection buffer; each image is
// left in the layout it was in.
void SceneVkBridge::recordInspectCopy(VkCommandBuffer cmd) {
    SceneVkImage& ldr = targets_.ldr;
    SceneVkImage& depth = targets_.depth;
    const VkImageLayout ldrWas = ldr.currentLayout;
    const VkImageLayout depthWas = depth.currentLayout;
    SceneFrameGraph::transition(cmd, ldr, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    SceneFrameGraph::transition(cmd, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    render::cmdBufferBarrier(cmd, inspectBuffer_.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy regions[2]{};
    regions[0].bufferRowLength = ldr.width;
    regions[0].bufferImageHeight = ldr.height;
    regions[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    regions[0].imageExtent = {ldr.width, ldr.height, 1};
    vkCmdCopyImageToBuffer(cmd, ldr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, inspectBuffer_.buffer, 1,
                           &regions[0]);
    regions[1].bufferOffset = static_cast<VkDeviceSize>(ldr.width) * ldr.height * targets_.ldrBytes();
    regions[1].bufferRowLength = depth.width;
    regions[1].bufferImageHeight = depth.height;
    regions[1].imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    regions[1].imageExtent = {depth.width, depth.height, 1};
    vkCmdCopyImageToBuffer(cmd, depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, inspectBuffer_.buffer, 1,
                           &regions[1]);
    render::cmdBufferBarrier(cmd, inspectBuffer_.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    if (ldrWas != VK_IMAGE_LAYOUT_UNDEFINED) SceneFrameGraph::transition(cmd, ldr, ldrWas);
    if (depthWas != VK_IMAGE_LAYOUT_UNDEFINED) SceneFrameGraph::transition(cmd, depth, depthWas);
}

// The inspection copy's depth, a value each output pixel: in place, or (a
// frame drawn smaller than its output) the nearest texel's, spread out.
const float* SceneVkBridge::inspectDepth() {
    const size_t n = static_cast<size_t>(inspectW_) * inspectH_;
    const auto* depth = reinterpret_cast<const float*>(static_cast<const uint8_t*>(inspectBuffer_.mappedData) +
                                                       n * targets_.ldrBytes());
    const uint32_t w = targets_.width(), h = targets_.height();
    if (w == inspectW_ && h == inspectH_) return depth;
    inspectDepth_.resize(n);
    for (uint32_t y = 0; y < inspectH_; ++y) {
        const float* row = depth + static_cast<size_t>(static_cast<uint64_t>(y) * h / inspectH_) * w;
        for (uint32_t x = 0; x < inspectW_; ++x)
            inspectDepth_[static_cast<size_t>(y) * inspectW_ + x] = row[static_cast<uint64_t>(x) * w / inspectW_];
    }
    return inspectDepth_.data();
}

// The inspection copy's output as RGBA8: in place, or (an HDR output)
// carried to sRGB into `sdr`.
const uint8_t* SceneVkBridge::inspectRgba(std::vector<uint8_t>& sdr) const {
    const auto* base = static_cast<const uint8_t*>(inspectBuffer_.mappedData);
    if (!targets_.hdrOutput()) return base;
    const size_t n = static_cast<size_t>(inspectW_) * inspectH_;
    sdr.resize(n * 4);
    render::pqHalfToRgba8(sdr.data(), base, n);
    return sdr.data();
}

bool SceneVkBridge::inspect(ViewInspector::Image image, std::vector<double>& stats, std::vector<uint8_t>& pixels) {
    stats.clear();
    pixels.clear();
    if (!inspect_ || inspectSerial_ == 0 || inspectSerial_ == inspectedSerial_ || !inspectBuffer_.isValid())
        return false;
    if (inspectTicket_ == 0 || !device_.context().queue().wait(inspectTicket_)) {
        LOG_ERROR("SceneVkBridge: waiting for the inspection copy failed");
        return false;
    }
    inspectedSerial_ = inspectSerial_;
    const size_t n = static_cast<size_t>(inspectW_) * inspectH_;
    std::vector<uint8_t> sdr;
    const uint8_t* base = inspectRgba(sdr);
    const float* depth = inspectDepth();
    inspectLuma_.resize(n);
    for (size_t i = 0; i < n; ++i) inspectLuma_[i] = ViewInspector::lumaOf(base + i * 4);
    inspector_.inspect(inspectCamera_, inspectW_, inspectH_, depth, inspectLuma_.data(), image, stats, pixels);
    return true;
}

bool SceneVkBridge::readInspectSnapshot(std::vector<uint8_t>& outRgba,
                                        std::vector<float>& outDepth,
                                        int& outW, int& outH,
                                        InspectCamera& outCam) {
    outRgba.clear();
    outDepth.clear();
    outW = outH = 0;
    const SceneVkImage& ldr = targets_.ldr;
    const SceneVkImage& depth = targets_.depth;
    if (!ready_ || renderSerial_ == 0 || !ldr.isValid() || !depth.isValid()) return false;

    const uint32_t w = targets_.outputWidth();
    const uint32_t h = targets_.outputHeight();
    if (w == 0 || h == 0) return false;

    if (inspectSerial_ != renderSerial_ || !inspectBuffer_.isValid() ||
        inspectW_ != w || inspectH_ != h) {
        if (!ensureInspectBuffer()) return false;
        VkCommandBuffer cmd = device_.frames().beginCommands();
        if (cmd == VK_NULL_HANDLE) return false;
        recordInspectCopy(cmd);
        inspectTicket_ = device_.frames().submit(cmd);
        inspectSerial_ = renderSerial_;
        inspectW_ = w;
        inspectH_ = h;
        inspectCamera_ = lastCamera_;
    }

    if (inspectTicket_ == 0 || !device_.context().queue().wait(inspectTicket_)) {
        LOG_ERROR("SceneVkBridge: waiting for the inspection snapshot failed");
        return false;
    }

    const size_t pixelCount = static_cast<size_t>(inspectW_) * inspectH_;
    std::vector<uint8_t> sdr;
    const uint8_t* base = inspectRgba(sdr);
    const float* depthPtr = inspectDepth();
    outRgba.assign(base, base + pixelCount * 4);
    outDepth.assign(depthPtr, depthPtr + pixelCount);
    outW = static_cast<int>(inspectW_);
    outH = static_cast<int>(inspectH_);
    outCam = inspectCamera_;
    return true;
}

std::vector<uint8_t> SceneVkBridge::readTonemapPixelsRGBA(int& outW, int& outH) {
    outW = outH = 0;
    const SceneVkImage& ldr = targets_.ldr;
    if (renderSerial_ == 0 || !ldr.isValid()) return {};
    readSinceRender_ = true;

    if (pixelsSerial_ != renderSerial_) {
        if (readbackRecordedSerial_ != renderSerial_) {
            // Not predicted: copy now, in a submission of its own.
            if (!ensureReadbackBuffer()) return {};
            VkCommandBuffer cmd = device_.frames().beginCommands();
            if (cmd == VK_NULL_HANDLE) return {};
            recordReadback(cmd);
            readbackTicket_ = device_.frames().submit(cmd);
            readbackRecordedSerial_ = renderSerial_;
        }
        if (readbackTicket_ == 0 || !device_.context().queue().wait(readbackTicket_)) {
            LOG_ERROR("SceneVkBridge: waiting for the tonemap readback failed");
            return {};
        }
        const size_t n = static_cast<size_t>(ldr.width) * ldr.height;
        const auto* src = static_cast<const uint8_t*>(readbackBuffer_.mappedData);
        if (targets_.hdrOutput()) {
            pixels_.resize(n * 4);
            render::pqHalfToRgba8(pixels_.data(), src, n);
        } else {
            pixels_.assign(src, src + n * 4);
        }
        pixelsSerial_ = renderSerial_;
    }
    outW = static_cast<int>(ldr.width);
    outH = static_cast<int>(ldr.height);
    return pixels_;
}

bool SceneVkBridge::copyTonemapToBuffer(render::ComputeBuffer& dst, int& outW, int& outH, std::string* err) {
    outW = outH = 0;
    SceneVkImage& ldr = targets_.ldr;
    if (renderSerial_ == 0 || !ldr.isValid() || ldr.width == 0 || ldr.height == 0) {
        if (err) *err = "scene has no rendered frame";
        return false;
    }
    const size_t needBytes = static_cast<size_t>(ldr.width) * ldr.height * 4;
    if (dst.buffer() == VK_NULL_HANDLE || static_cast<size_t>(dst.size()) < needBytes) {
        if (err) *err = "destination KernelBuffer is smaller than frame (" + std::to_string(needBytes) + " B)";
        return false;
    }

    if (targets_.hdrOutput()) {
        std::vector<uint8_t> px = readTonemapPixelsRGBA(outW, outH);
        if (px.empty()) {
            if (err) *err = "failed reading HDR tonemap output";
            return false;
        }
        if (!device_.context().compute().write(dst, 0, px.data(), px.size())) {
            if (err) *err = "failed uploading tonemap pixels to KernelBuffer";
            return false;
        }
        return true;
    }

    device_.context().compute().flush();
    VkCommandBuffer cmd = device_.frames().beginCommands();
    if (cmd == VK_NULL_HANDLE) {
        if (err) *err = "failed to begin Vulkan command buffer";
        return false;
    }
    const VkImageLayout ldrWas = ldr.currentLayout;
    SceneFrameGraph::transition(cmd, ldr, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    render::cmdBufferBarrier(cmd, dst.buffer(), 0, static_cast<VkDeviceSize>(needBytes),
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy region{};
    region.bufferRowLength = ldr.width;
    region.bufferImageHeight = ldr.height;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {ldr.width, ldr.height, 1};
    vkCmdCopyImageToBuffer(cmd, ldr.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.buffer(), 1, &region);
    render::cmdBufferBarrier(cmd, dst.buffer(), 0, static_cast<VkDeviceSize>(needBytes),
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    if (ldrWas != VK_IMAGE_LAYOUT_UNDEFINED) SceneFrameGraph::transition(cmd, ldr, ldrWas);
    const uint64_t ticket = device_.frames().submit(cmd);
    if (ticket == 0 || !device_.context().queue().wait(ticket)) {
        if (err) *err = "waiting for GPU tonemap buffer copy failed";
        return false;
    }
    outW = static_cast<int>(ldr.width);
    outH = static_cast<int>(ldr.height);
    return true;
}

bool SceneVkBridge::exportGBufferToBuffers(const GBufferExportOutputs& outs, int& outW, int& outH, std::string* err) {
    outW = outH = 0;
    if (!ready_ || renderSerial_ == 0) {
        if (err) *err = "scene has no rendered frame";
        return false;
    }
    return gbufferExport_.exportFrame(gpu_, defaults_, targets_, lastCamera_, outs, outW, outH, err);
}

std::vector<SceneNodeProbeResult> SceneVkBridge::probe(SceneGraph& graph, SceneRenderer& renderer, int x, int y) {
    if (!ready_) return {};
    const int cw = graph.canvasWidth() > 0 ? graph.canvasWidth() : renderer.targetWidth();
    const int ch = graph.canvasHeight() > 0 ? graph.canvasHeight() : renderer.targetHeight();
    const int tw = renderer.targetWidth();
    const int th = renderer.targetHeight();
    const int tx = cw > 0 ? (x * tw) / cw : x;
    const int ty = ch > 0 ? (y * th) / ch : y;
    const float scale = renderer.temporalScale();
    meshes_.beginProbe(static_cast<int>(static_cast<float>(tx) * scale), static_cast<int>(static_cast<float>(ty) * scale));
    CullStats stats{};
    render3D(graph, renderer, stats);
    if (device_.lastFrameTicket() != 0) {
        device_.context().queue().wait(device_.lastFrameTicket());
    }
    return meshes_.endProbe(graph);
}

std::vector<SceneNodeProfileResult> SceneVkBridge::profileShaders(SceneGraph& graph, SceneRenderer& renderer,
                                                                 int frames) {
    if (!ready_ || !device_.context().computeFeatures().shaderSubgroupClock) return {};
    meshes_.beginProfile();
    for (int f = 0; f < std::max(frames, 1); ++f) {
        CullStats stats{};
        render3D(graph, renderer, stats);
        if (device_.lastFrameTicket() != 0) {
            device_.context().queue().wait(device_.lastFrameTicket());
        }
        meshes_.collectProfile();
    }
    return meshes_.endProfile(graph);
}

}  // namespace bro::scene::vk
