#include "scene/vulkan/rt/pass_rt_gi.h"

#include "render/vulkan_util.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/lighting/scene_bounce.h"
#include "scene/vulkan/rt/scene_ray_world.h"
#include "util/log.h"

#include "rt_gi.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

// Matches rt/rt_gi.bk RtGiParams (std140).
struct alignas(16) RtGiParamsGpu {
    float prevViewProj[16] = {};
    float eyeDelta[4] = {};
    int32_t eyeCell[4] = {};
    float eyeFrac[4] = {};
    float dims[4] = {};
    float extra[4] = {};
};

void computeBarrier(VkCommandBuffer cmd, VkPipelineStageFlags dstStage) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, dstStage, 0, 1, &b, 0, nullptr, 0,
                         nullptr);
}

}  // namespace

void PassRtGi::prefetch(bool rayQuery) {
    if (!rayQuery) return;
    prefetchKernelStage("rt/rt_gi.bk", kBkRtGiSrc, "rt_gi_trace");
    prefetchKernelStage("rt/rt_gi.bk", kBkRtGiSrc, "rt_gi_cache_resolve");
    prefetchKernelStage("rt/rt_gi.bk", kBkRtGiSrc, "rt_gi_denoise");
    prefetchKernelStage("rt/rt_gi.bk", kBkRtGiSrc, "rt_gi_bounce_probes");
}

bool PassRtGi::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    if (!gpu.rt.available()) return true;

    VkDevice dev = gpu.device.device();
    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    for (uint32_t i = 1; i <= 7; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    }
    for (uint32_t i = 8; i <= 12; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    }
    b.addBinding(13, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    setLayout_ = b.build(dev);
    if (!setLayout_) return false;

    const VkDescriptorSetLayout sets[4] = {
        gpu.defaults.cameraLayout,
        gpu.defaults.lightingLayout,
        setLayout_,
        gpu.rt.rtSetLayout(),
    };
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 4;
    li.pSetLayouts = sets;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &layout_) != VK_SUCCESS) return false;
    return true;
}

bool PassRtGi::ensurePipelines(SceneGpu& gpu) {
    if (tracePipe_) return true;
    if (pipelinesFailed_ || !layout_) return false;
    VkDevice dev = gpu.device.device();

    auto makeStage = [&](const char* entry) -> VkPipeline {
        VkShaderModule mod = createKernelStageModule(dev, "rt/rt_gi.bk", kBkRtGiSrc, entry);
        if (!mod) return VK_NULL_HANDLE;
        VkPipeline p = createComputePipeline(dev, mod, layout_, entry, entry);
        SceneVkShaderModule::destroy(dev, mod);
        return p;
    };

    tracePipe_ = makeStage("rt_gi_trace");
    resolvePipe_ = makeStage("rt_gi_cache_resolve");
    denoisePipe_ = makeStage("rt_gi_denoise");
    probesPipe_ = makeStage("rt_gi_bounce_probes");
    if (!tracePipe_ || !resolvePipe_ || !denoisePipe_ || !probesPipe_) {
        LOG_ERROR("PassRtGi: failed creating one or more RT GI compute pipelines");
        pipelinesFailed_ = true;
        return false;
    }
    return true;
}

void PassRtGi::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    for (VkPipeline* p : {&tracePipe_, &resolvePipe_, &denoisePipe_, &probesPipe_}) {
        if (*p) {
            destroyScenePipeline(dev, *p, nullptr);
            *p = VK_NULL_HANDLE;
        }
    }
    if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;

    gpu.allocator.destroyImage(giRaw_);
    gpu.allocator.destroyImage(giOut_);
    for (int i = 0; i < 2; ++i) {
        gpu.allocator.destroyImage(giHist_[i]);
        gpu.allocator.destroyImage(prevDepth_[i]);
        gpu.allocator.destroyImage(prevNormal_[i]);
    }
    width_ = height_ = 0;
    hasHistory_ = false;
    pipelinesFailed_ = false;
}

bool PassRtGi::ensureTargets(SceneGpu& gpu, uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return false;
    if (width_ == width && height_ == height && giOut_.isValid()) return true;

    gpu.allocator.destroyImage(giRaw_);
    gpu.allocator.destroyImage(giOut_);
    for (int i = 0; i < 2; ++i) {
        gpu.allocator.destroyImage(giHist_[i]);
        gpu.allocator.destroyImage(prevDepth_[i]);
        gpu.allocator.destroyImage(prevNormal_[i]);
    }

    const uint32_t hw = (width + 1u) / 2u;
    const uint32_t hh = (height + 1u) / 2u;
    bool ok = gpu.allocator.createStorageImage(hw, hh, 1, VK_FORMAT_R16G16B16A16_SFLOAT, giRaw_, false) &&
              gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, giOut_, false);
    for (int i = 0; ok && i < 2; ++i) {
        ok = gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, giHist_[i],
                                              false) &&
             // (Depth, and the GI's sky share there: rt_gi.bk's history of it.)
             gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R32G32_SFLOAT, prevDepth_[i], false) &&
             gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, prevNormal_[i],
                                              false);
    }
    if (!ok) {
        LOG_ERROR("PassRtGi: failed creating RT GI targets (%ux%u)", width, height);
        return false;
    }
    width_ = width;
    height_ = height;
    hasHistory_ = false;
    curSlot_ = 0;
    prevSlot_ = 1;
    gpu.device.flushUploads();
    return true;
}

void PassRtGi::resize(SceneGpu& gpu, uint32_t width, uint32_t height) {
    if (!gpu.rt.available() || width_ == 0) return;
    ensureTargets(gpu, width, height);
}

bool PassRtGi::active(const SceneFrame& frame) const {
    return frame.rtActive && frame.rtSet != VK_NULL_HANDLE && layout_ != VK_NULL_HANDLE && !pipelinesFailed_ &&
           frame.renderer.bounceIntensity() > 0.0f && frame.renderer.debugView() == 0;
}

void PassRtGi::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(t.gbuffer[2]);
    io.sample(t.gbuffer[SceneTargets::kGBufferMotion]);
    io.sample(t.depthSnapshot);
}

void PassRtGi::record(SceneFrame& frame) {
    SceneTargets& t = frame.gpu.targets;
    if (!ensurePipelines(frame.gpu) || !ensureTargets(frame.gpu, t.width(), t.height())) return;

    const uint32_t fw = t.width();
    const uint32_t fh = t.height();
    const uint32_t hw = (fw + 1u) / 2u;
    const uint32_t hh = (fh + 1u) / 2u;

    const double absEye[3] = {
        frame.view.origin[0] + static_cast<double>(frame.view.eye.x),
        frame.view.origin[1] + static_cast<double>(frame.view.eye.y),
        frame.view.origin[2] + static_cast<double>(frame.view.eye.z),
    };

    // Reuse SceneBounce::follow() luminance-jump detection for instant day->night catchUp!
    frame.gpu.bounce.follow(frame.lighting);
    const bool jumped = frame.gpu.bounce.justJumped();
    const bool catchUp = frame.gpu.bounce.catchingUp();
    frame.gpu.bounce.caughtUp();
    const float jumpState = jumped ? 2.0f : (catchUp ? 1.0f : 0.0f);

    if (jumped && frame.gpu.rt.cacheBuffer().isValid()) {
        vkCmdFillBuffer(frame.cmd, frame.gpu.rt.cacheBuffer().buffer, 0, SceneRayWorld::kCacheBytes, 0);
        render::cmdBufferBarrier(frame.cmd, frame.gpu.rt.cacheBuffer().buffer, 0, SceneRayWorld::kCacheBytes,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }

    constexpr double kBaseCell = 0.25;
    int32_t eyeCell[3];
    float eyeFrac[3];
    for (int a = 0; a < 3; ++a) {
        const double q = std::floor(absEye[a] / kBaseCell);
        eyeCell[a] = static_cast<int32_t>(q);
        eyeFrac[a] = static_cast<float>(absEye[a] - q * kBaseCell);
    }

    const float eyeDelta[3] = {
        hasHistory_ ? static_cast<float>(absEye[0] - prevAbsEye_[0]) : 0.0f,
        hasHistory_ ? static_cast<float>(absEye[1] - prevAbsEye_[1]) : 0.0f,
        hasHistory_ ? static_cast<float>(absEye[2] - prevAbsEye_[2]) : 0.0f,
    };

    prevViewProjUsed_ = prevViewProj_;
    std::memcpy(eyeDeltaUsed_, eyeDelta, sizeof(eyeDeltaUsed_));
    hasHistoryUsed_ = hasHistory_;
    jumpStateUsed_ = jumpState;

    const uint32_t seedFrame = hasHistory_ ? frame.view.frameIndex : 0u;
    RtGiParamsGpu u{};
    std::memcpy(u.prevViewProj, prevViewProj_.data, sizeof(u.prevViewProj));
    u.eyeDelta[0] = eyeDelta[0];
    u.eyeDelta[1] = eyeDelta[1];
    u.eyeDelta[2] = eyeDelta[2];
    u.eyeDelta[3] = hasHistory_ ? 1.0f : 0.0f;
    u.eyeCell[0] = eyeCell[0];
    u.eyeCell[1] = eyeCell[1];
    u.eyeCell[2] = eyeCell[2];
    u.eyeCell[3] = static_cast<int32_t>(seedFrame);
    u.eyeFrac[0] = eyeFrac[0];
    u.eyeFrac[1] = eyeFrac[1];
    u.eyeFrac[2] = eyeFrac[2];
    u.eyeFrac[3] = jumpState;
    u.dims[0] = static_cast<float>(fw);
    u.dims[1] = static_cast<float>(fh);
    u.dims[2] = static_cast<float>(hw);
    u.dims[3] = static_cast<float>(hh);
    u.extra[0] = std::max(frame.renderer.bounceIntensity(), 1.0f);
    u.extra[1] = 80.0f;
    u.extra[2] = static_cast<float>(SceneBounce::kLevels);
    u.extra[3] = static_cast<float>(seedFrame & 255u);

    const VkDescriptorBufferInfo ubo = device_->frameUniform(&u, sizeof(u));
    VkDescriptorSet set2 = device_->frameSet(setLayout_);
    if (!ubo.buffer || !set2) return;

    const uint32_t dst = curSlot_;
    const uint32_t prev = 1u - curSlot_;
    prevSlot_ = prev;

    SceneVkDescriptorWriter w;
    w.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    w.writeImage(1, t.gbuffer[2].view, frame.gpu.defaults.nearestSampler);
    w.writeImage(2, t.gbuffer[SceneTargets::kGBufferMotion].view, frame.gpu.defaults.nearestSampler);
    w.writeImage(3, t.depthSnapshot.view, frame.gpu.defaults.nearestSampler);
    w.writeImage(4, prevDepth_[prev].view, frame.gpu.defaults.nearestSampler, VK_IMAGE_LAYOUT_GENERAL);
    w.writeImage(5, prevNormal_[prev].view, frame.gpu.defaults.nearestSampler, VK_IMAGE_LAYOUT_GENERAL);
    w.writeImage(6, giRaw_.view, frame.gpu.defaults.nearestSampler, VK_IMAGE_LAYOUT_GENERAL);
    w.writeImage(7, giHist_[prev].view, frame.gpu.defaults.sampler, VK_IMAGE_LAYOUT_GENERAL);
    w.writeImage(8, giRaw_.view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeImage(9, giHist_[dst].view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeImage(10, giOut_.view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeImage(11, prevDepth_[dst].view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeImage(12, prevNormal_[dst].view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeBuffer(13, frame.gpu.bounce.probes().buffer, frame.gpu.bounce.probes().size, 0,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(device_->device(), set2);

    VkCommandBuffer cmd = frame.cmd;
    const VkDescriptorSet sets[4] = {frame.cameraSet, frame.lightingSet, set2, frame.rtSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 4, sets, 0, nullptr);

    // 1. Half-res hardware ray_query hemisphere trace + atomic cache accumulation
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tracePipe_);
    vkCmdDispatch(cmd, (hw + 7u) / 8u, (hh + 7u) / 8u, 1);
    computeBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    // 2. Resolve per-frame spatial-hash cache sums into EMA cells
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, resolvePipe_);
    vkCmdDispatch(cmd, (SceneRayWorld::kCacheCells + 63u) / 64u, 1, 1);
    computeBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    // 3. Full-res plane-distance/normal bilateral filter + temporal reprojection
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, denoisePipe_);
    vkCmdDispatch(cmd, (fw + 7u) / 8u, (fh + 7u) / 8u, 1);

    // 4. Populate SceneBounce L1-SH probes from rt_cache for translucent layers & volumes
    const uint32_t totalProbes = static_cast<uint32_t>(
        SceneBounce::kLevels * SceneBounce::kProbes * SceneBounce::kProbes * SceneBounce::kProbes);
    SceneBounce::Window wins[SceneBounce::kLevels];
    SceneBounce::windowsFor(absEye, std::max(frame.renderer.bounceVoxel(), 0.25f), wins);
    frame.gpu.bounce.publish(wins);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, probesPipe_);
    vkCmdDispatch(cmd, (totalProbes + 63u) / 64u, 1, 1);

    computeBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    prevViewProj_ = frame.view.steadyViewProj;
    prevAbsEye_[0] = absEye[0];
    prevAbsEye_[1] = absEye[1];
    prevAbsEye_[2] = absEye[2];
    hasHistory_ = true;
    curSlot_ = prev;
}

}  // namespace bro::scene::vk
