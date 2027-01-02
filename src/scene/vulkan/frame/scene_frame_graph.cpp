#include "scene/vulkan/frame/scene_frame_graph.h"

#include "render/gpu_breadcrumbs.h"
#include "render/vulkan_util.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_timer.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_depth.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_cpu_stalls.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <optional>
#include <thread>
#include <unordered_map>

namespace bro::scene::vk {

namespace {

VkImageLayout layoutFor(ImageAccess access) {
    switch (access) {
    case ImageAccess::Sampled: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case ImageAccess::ColorTarget: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case ImageAccess::DepthTarget: return VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    case ImageAccess::TransferSrc: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case ImageAccess::TransferDst: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case ImageAccess::Storage: return VK_IMAGE_LAYOUT_GENERAL;
    }
    return VK_IMAGE_LAYOUT_GENERAL;
}

bool isWritableAccess(ImageAccess access) noexcept {
    switch (access) {
    case ImageAccess::ColorTarget:
    case ImageAccess::DepthTarget:
    case ImageAccess::TransferDst:
    case ImageAccess::Storage:
        return true;
    case ImageAccess::Sampled:
    case ImageAccess::TransferSrc:
        return false;
    }
    return false;
}

void emitSameLayoutWriteBarrier(VkCommandBuffer cmd, ImageAccess prevWrite, ImageAccess nextUse) {
    VkPipelineStageFlags srcStage = 0;
    VkAccessFlags srcAccess = 0;
    switch (prevWrite) {
    case ImageAccess::ColorTarget:
        srcStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        srcAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case ImageAccess::DepthTarget:
        // Include COLOR_ATTACHMENT_OUTPUT_BIT for MSAA depth resolve writes.
        srcStage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        srcAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case ImageAccess::TransferDst:
        srcStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case ImageAccess::Storage:
        srcStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        srcAccess = VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case ImageAccess::Sampled:
    case ImageAccess::TransferSrc:
        return;
    }
    VkPipelineStageFlags dstStage = 0;
    VkAccessFlags dstAccess = 0;
    switch (nextUse) {
    case ImageAccess::ColorTarget:
        dstStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dstAccess = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case ImageAccess::DepthTarget:
        dstStage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        dstAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
    case ImageAccess::TransferDst:
        dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        dstAccess = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case ImageAccess::TransferSrc:
        dstStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        dstAccess = VK_ACCESS_TRANSFER_READ_BIT;
        break;
    case ImageAccess::Storage:
        dstStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dstAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case ImageAccess::Sampled:
        dstStage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        dstAccess = VK_ACCESS_SHADER_READ_BIT;
        break;
    }
    render::cmdMemoryBarrier(cmd, srcStage, srcAccess, dstStage, dstAccess);
}

VkRenderingAttachmentInfo attachment(const SceneVkImage& drawn, const SceneVkImage* resolve,
                                     VkResolveModeFlagBits mode, VkImageLayout layout, bool clear,
                                     VkClearValue clearValue) {
    VkRenderingAttachmentInfo a{};
    a.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    a.imageView = drawn.view;
    a.imageLayout = layout;
    a.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a.clearValue = clearValue;
    if (resolve) {
        a.resolveMode = mode;
        a.resolveImageView = resolve->view;
        a.resolveImageLayout = layout;
    }
    return a;
}

/// How many draws a frame has before its passes are recorded apart: waking a
/// thread costs as much as recording a few dozen. BRO_SCENE_LANES=0: never,
/// =1: always.
size_t apartFrom() {
    static const size_t from = [] {
        const char* set = std::getenv("BRO_SCENE_LANES");
        if (set && *set) return *set == '0' ? SIZE_MAX : size_t{0};
        return std::thread::hardware_concurrency() >= 4 ? size_t{192} : SIZE_MAX;
    }();
    return from;
}

}  // namespace

VkCommandBuffer SceneFrame::computeStream() {
    if (computeCmd != VK_NULL_HANDLE) return computeCmd;
    computeCmd = gpu.device.computeCommands(cmd);
    if (timer && computeApart()) timer->beginCompute(computeCmd);
    return computeCmd;
}

void SceneFrame::joinCompute() {
    if (computeJoined || !computeApart()) return;
    computeJoined = true;
    cmd = gpu.device.joinCompute(cmd);
}

ScenePass& SceneFrameGraph::add(std::unique_ptr<ScenePass> pass) {
    passes_.push_back(std::move(pass));
    return *passes_.back();
}

bool SceneFrameGraph::setup(SceneGpu& gpu) {
    for (auto& pass : passes_) {
        if (pass->lazySetup()) continue;
        if (!pass->setup(gpu)) {
            LOG_ERROR("SceneFrameGraph: Failed setting up the %s pass", pass->name());
            return false;
        }
        pass->markSetupDone(true);
        // A cold setup compiles each pass's stages in turn (~10-20 ms each,
        // over 100 ms in all): the page thread pumps between passes, as it
        // does in a compile's wait (util/page_pump.h), so a window stays
        // answering and its splash moving.
        if (util::msSinceLastPagePump() >= util::kPumpIntervalMs) util::pumpPageThread(util::PumpReason::InFrame);
    }
    return true;
}

void SceneFrameGraph::resize(SceneGpu& gpu, uint32_t width, uint32_t height) {
    lastWidth_ = width;
    lastHeight_ = height;
    for (auto& pass : passes_) {
        if (pass->isSetupDone()) pass->resize(gpu, width, height);
    }
}

void SceneFrameGraph::releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) {
    for (auto& pass : passes_) pass->releaseNodes(gpu, ids);
}

void SceneFrameGraph::submitted(SceneGpu& gpu, uint64_t ticket) {
    for (auto& pass : passes_) pass->submitted(gpu, ticket);
}

void SceneFrameGraph::cleanup(SceneGpu& gpu) {
    for (auto it = passes_.rbegin(); it != passes_.rend(); ++it) (*it)->cleanup(gpu);
    passes_.clear();
}

void SceneFrameGraph::transition(VkCommandBuffer cmd, SceneVkImage& image, VkImageLayout layout) {
    if (image.currentLayout == layout) return;
    const VkImageSubresourceRange range{render::imageAspectFor(image.format), 0, image.mipLevels, 0,
                                        image.arrayLayers};
    render::cmdTransitionImage(cmd, image.image, range, image.currentLayout, layout);
    image.currentLayout = layout;
}

void SceneFrameGraph::run(SceneFrame& frame) {
    // The process's scene renders, counted for the breadcrumbs' reports.
    static std::atomic<uint64_t> s_renders{0};
    const uint64_t renderNo = s_renders.fetch_add(1, std::memory_order_relaxed) + 1;
    scopeOpen_ = false;
    firstScope_ = true;
    hdrCleared_ = false;
    gbufferCleared_ = false;
    pendingWrites_.clear();

    // Make preceding VulkanCompute writes (KernelBuffer bound via MeshNode::setExternalVertexBuffer
    // or InstancedMeshNode::setInstanceRows / setInstanceCountBuffer) visible to vertex fetch,
    // vertex shaders, RT bake/instance-emit compute, and acceleration-structure builds.
    bool hasDynBuffers = false;
    for (const auto& m : frame.lists.meshes) {
        if (m.dynamicVertices || m.dynamicInstances) {
            hasDynBuffers = true;
            break;
        }
    }
    if (hasDynBuffers) {
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        VkPipelineStageFlags dstStage = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                                        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        if (frame.gpu.device.context().hasRayQuery()) {
            mb.dstAccessMask |= VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            dstStage |= VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        }
        vkCmdPipelineBarrier(frame.cmd,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             dstStage, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // (Timed passes are recorded in order on one thread: each mark is the
    // time since the one before.)
    const bool mayPart = frame.lists.meshes.size() >= apartFrom() && !SceneGpuTimer::timingPasses();
    for (size_t i = 0; i < passes_.size(); ++i) {
        ScenePass& pass = *passes_[i];
        if (std::find(joinAt_.begin(), joinAt_.end(), i) != joinAt_.end()) joinApart(frame);
        if (!pass.active(frame)) continue;
        if (!pass.isSetupDone()) {
            if (pass.isSetupFailed()) continue;
            if (scopeOpen_) closeScope(frame);
            if (!pass.setup(frame.gpu)) {
                LOG_ERROR("SceneFrameGraph: Failed lazily setting up the %s pass", pass.name());
                pass.markSetupFailed(true);
                continue;
            }
            pass.markSetupDone(true);
            if (lastWidth_ > 0 && lastHeight_ > 0) pass.resize(frame.gpu, lastWidth_, lastHeight_);
            if (!pass.active(frame)) continue;
        }
        PassIO io;
        pass.declare(frame, io);

        // The frame's first reader of its compute results: the graphics is
        // split here, the rest waiting for the compute (outside rendering).
        // Close any open HDR scope before any layout transition OR same-layout
        // write barrier so vkCmdPipelineBarrier is never emitted inside an
        // active vkCmdBeginRendering pass!
        const bool join = io.readsComputeResults() && frame.computeApart() && !frame.computeJoined;
        if (scopeOpen_ && (join || needsScopeCloseForIO(io) || !io.drawsHdr() || !(io.scope() == scope_))) {
            closeScope(frame);
        }
        if (join) frame.joinCompute();
        for (const auto& use : io.uses()) {
            prepareImage(frame.cmd, *use.image, use.access, layoutFor(use.access));
        }
        if (io.drawsHdr() && !scopeOpen_) openScope(frame, io.scope());

        if (stalls::RenderClock* clock = stalls::current()) clock->step("between passes");
        if (mayPart && pass.apart(frame) && recordApart(frame, pass, renderNo)) {
            for (const auto& use : io.uses()) {
                if (isWritableAccess(use.access)) pendingWrites_[use.image] = use.access;
            }
            continue;
        }
        const uint32_t crumb = render::gpuCrumbBegin(frame.cmd, pass.name(), renderNo);
        pass.record(frame);
        render::gpuCrumbEnd(frame.cmd, crumb);
        if (stalls::RenderClock* clock = stalls::current()) clock->step(pass.name());
        if (frame.timer) frame.timer->mark(frame.cmd, pass.name());

        for (const auto& use : io.uses()) {
            if (isWritableAccess(use.access)) pendingWrites_[use.image] = use.access;
        }
    }
    joinApart(frame);
    if (scopeOpen_) closeScope(frame);
    frame.gpu.meshes.recordMotionCopies(frame.cmd);
}

bool SceneFrameGraph::worthLanes(size_t draws) { return draws >= apartFrom(); }

bool SceneFrameGraph::recordApart(SceneFrame& frame, ScenePass& pass, uint64_t renderNo) {
    uint32_t lane = 1;
    while (lane <= SceneLanes::kHands && onLane_[lane - 1]) ++lane;
    if (lane > SceneLanes::kHands) return false;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    frame.cmd = frame.gpu.device.cut(frame.cmd, lane, cmd);
    if (cmd == VK_NULL_HANDLE) return false;
    ScenePass* p = &pass;
    SceneFrame* f = &frame;
    // (A frame that waits for its pipelines does so on every lane.)
    const bool holds = pipeline_async::held();
    const auto record = [p, f, cmd, renderNo, holds] {
        std::optional<pipeline_async::Hold> hold;
        if (holds) hold.emplace();
        const uint32_t crumb = render::gpuCrumbBegin(cmd, p->name(), renderNo);
        p->recordApart(*f, cmd);
        render::gpuCrumbEnd(cmd, crumb);
    };
    if (!lanes_.start(lane, record)) {
        record();
        pass.joined(frame);
        return true;
    }
    onLane_[lane - 1] = p;
    return true;
}

void SceneFrameGraph::joinApart(SceneFrame& frame) {
    for (uint32_t lane = 1; lane <= SceneLanes::kHands; ++lane) {
        ScenePass*& pass = onLane_[lane - 1];
        if (!pass) continue;
        lanes_.wait(lane);
        pass->joined(frame);
        pass = nullptr;
    }
    if (stalls::RenderClock* clock = stalls::current()) clock->step("passes apart");
}

void SceneFrameGraph::prepareImage(VkCommandBuffer cmd, SceneVkImage& image, ImageAccess access,
                                   VkImageLayout targetLayout) {
    if (image.currentLayout != targetLayout) {
        transition(cmd, image, targetLayout);
        pendingWrites_.erase(&image);
    } else if (auto it = pendingWrites_.find(&image); it != pendingWrites_.end()) {
        emitSameLayoutWriteBarrier(cmd, it->second, access);
        pendingWrites_.erase(it);
    }
}

bool SceneFrameGraph::needsScopeCloseForIO(const PassIO& io) const {
    for (const auto& use : io.uses()) {
        if (use.image->currentLayout != layoutFor(use.access)) return true;
        if (pendingWrites_.find(use.image) != pendingWrites_.end()) return true;
    }
    return false;
}

void SceneFrameGraph::openScope(SceneFrame& frame, const HdrScope& scope) {
    SceneTargets& t = frame.gpu.targets;
    VkCommandBuffer cmd = frame.cmd;
    // (MSAA scopes resolve into the single-sample images as they close.)
    const bool msaa = t.msaa();
    const bool resolving = msaa;
    constexpr VkImageLayout kColor = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    constexpr VkImageLayout kDepth = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;

    const bool gbuffer = scope.gbuffer;
    const VkImageLayout depthLayout = scope.readOnlyDepth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : kDepth;
    prepareImage(cmd, t.depthDrawn(), scope.readOnlyDepth ? ImageAccess::Sampled : ImageAccess::DepthTarget, depthLayout);
    if (msaa && !scope.readOnlyDepth) prepareImage(cmd, t.depth, ImageAccess::DepthTarget, kDepth);
    if (gbuffer) {
        for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
            prepareImage(cmd, t.gbufferDrawn(i), ImageAccess::ColorTarget, kColor);
            if (msaa) prepareImage(cmd, t.gbuffer[i], ImageAccess::ColorTarget, kColor);
        }
    } else {
        prepareImage(cmd, t.hdrDrawn(), ImageAccess::ColorTarget, kColor);
        if (msaa) prepareImage(cmd, t.hdr, ImageAccess::ColorTarget, kColor);
    }

    VkClearValue clearColor{};
    VkClearValue clearDepth{};
    clearDepth.depthStencil = {depth::clearFar(), 0};

    VkRenderingAttachmentInfo colors[SceneTargets::kGBufferCount];
    uint32_t colorCount = 0;
    if (gbuffer) {
        // (The flags are integers: a resolve takes sample 0's.)
        for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
            const bool integer = SceneTargets::kGBufferFormats[i] == VK_FORMAT_R16_UINT;
            colors[i] = attachment(t.gbufferDrawn(i), resolving ? &t.gbuffer[i] : nullptr,
                                   integer ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT, kColor,
                                   !gbufferCleared_, clearColor);
        }
        colorCount = SceneTargets::kGBufferCount;
        gbufferCleared_ = true;
    } else {
        colors[0] = attachment(t.hdrDrawn(), resolving ? &t.hdr : nullptr, VK_RESOLVE_MODE_AVERAGE_BIT, kColor,
                               !hdrCleared_, clearColor);
        colorCount = 1;
        hdrCleared_ = true;
    }
    VkRenderingAttachmentInfo depthAtt = attachment(t.depthDrawn(), resolving ? &t.depth : nullptr,
                                                    t.depthResolve(), kDepth, firstScope_, clearDepth);
    if (scope.readOnlyDepth) {
        // (Read and sampled, never written: nothing to store or resolve.)
        depthAtt.imageLayout = depthLayout;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
        depthAtt.resolveMode = VK_RESOLVE_MODE_NONE;
        depthAtt.resolveImageView = VK_NULL_HANDLE;
    }

    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {t.width(), t.height()}};
    info.layerCount = 1;
    info.colorAttachmentCount = colorCount;
    info.pColorAttachments = colors;
    info.pDepthAttachment = &depthAtt;
    frame.gpu.device.cmdBeginRendering(cmd, &info);

    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(t.width()), static_cast<float>(t.height()), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {t.width(), t.height()}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    frame.hdrTarget = t.hdrTarget(gbuffer);
    scopeOpen_ = true;
    scope_ = scope;
    firstScope_ = false;
}

void SceneFrameGraph::closeScope(SceneFrame& frame) {
    frame.gpu.device.cmdEndRendering(frame.cmd);
    // Attachment writes and resolves (a depth resolve runs in the colour
    // output stage) are visible to downstream fragment/compute/transfer/attachment passes.
    render::cmdMemoryBarrier(
        frame.cmd,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    for (auto it = pendingWrites_.begin(); it != pendingWrites_.end();) {
        if (it->second == ImageAccess::ColorTarget || it->second == ImageAccess::DepthTarget) {
            it = pendingWrites_.erase(it);
        } else {
            ++it;
        }
    }
    scopeOpen_ = false;
}

}  // namespace bro::scene::vk
