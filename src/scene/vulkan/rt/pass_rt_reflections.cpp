#include "scene/vulkan/rt/pass_rt_reflections.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/rt/pass_rt_gi.h"
#include "scene/vulkan/rt/scene_ray_world.h"
#include "util/log.h"

#include "rt_reflections.bk.src.h"

#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

// Matches rt/rt_reflections.bk RtReflParams (std140).
struct alignas(16) RtReflParamsGpu {
    float prevViewProj[16] = {};
    float prevInvViewProj[16] = {};
    float eyeDelta[4] = {};
    int32_t eyeCell[4] = {};
    float eyeFrac[4] = {};
    float dims[4] = {};
    float light[4] = {};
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

void PassRtReflections::prefetch(bool rayQuery) {
    if (!rayQuery) return;
    prefetchKernelStage("rt/rt_reflections.bk", kBkRtReflectionsSrc, "rt_refl_trace");
    prefetchKernelStage("rt/rt_reflections.bk", kBkRtReflectionsSrc, "rt_refl_denoise");
}

bool PassRtReflections::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    if (!gpu.rt.available()) return true;

    VkDevice dev = gpu.device.device();
    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    for (uint32_t i = 1; i <= 8; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    }
    for (uint32_t i = 9; i <= 11; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    }
    b.addBinding(12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(13, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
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

bool PassRtReflections::ensurePipelines(SceneGpu& gpu) {
    if (tracePipe_) return true;
    if (pipelinesFailed_ || !layout_) return false;
    VkDevice dev = gpu.device.device();

    auto makeStage = [&](const char* entry) -> VkPipeline {
        VkShaderModule mod =
            createKernelStageModule(dev, "rt/rt_reflections.bk", kBkRtReflectionsSrc, entry);
        if (!mod) return VK_NULL_HANDLE;
        VkPipeline p = createComputePipeline(dev, mod, layout_, entry, entry);
        SceneVkShaderModule::destroy(dev, mod);
        return p;
    };

    tracePipe_ = makeStage("rt_refl_trace");
    denoisePipe_ = makeStage("rt_refl_denoise");
    if (!tracePipe_ || !denoisePipe_) {
        LOG_ERROR("PassRtReflections: failed creating RT reflection compute pipelines");
        pipelinesFailed_ = true;
        return false;
    }
    return true;
}

void PassRtReflections::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    if (tracePipe_) destroyScenePipeline(dev, tracePipe_, nullptr);
    if (denoisePipe_) destroyScenePipeline(dev, denoisePipe_, nullptr);
    if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    tracePipe_ = denoisePipe_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;

    gpu.allocator.destroyImage(reflRaw_);
    gpu.allocator.destroyImage(reflOut_);
    for (int i = 0; i < 2; ++i) gpu.allocator.destroyImage(reflHist_[i]);
    width_ = height_ = 0;
    pipelinesFailed_ = false;
}

bool PassRtReflections::ensureTargets(SceneGpu& gpu, uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return false;
    if (width_ == width && height_ == height && reflOut_.isValid()) return true;

    gpu.allocator.destroyImage(reflRaw_);
    gpu.allocator.destroyImage(reflOut_);
    for (int i = 0; i < 2; ++i) gpu.allocator.destroyImage(reflHist_[i]);

    bool ok = gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, reflRaw_,
                                               false) &&
              gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, reflOut_,
                                               false);
    for (int i = 0; ok && i < 2; ++i) {
        ok = gpu.allocator.createStorageImage(width, height, 1, VK_FORMAT_R16G16B16A16_SFLOAT, reflHist_[i],
                                              false);
    }
    if (!ok) {
        LOG_ERROR("PassRtReflections: failed creating reflection targets (%ux%u)", width, height);
        return false;
    }
    width_ = width;
    height_ = height;
    curSlot_ = 0;
    gpu.device.flushUploads();
    return true;
}

void PassRtReflections::resize(SceneGpu& gpu, uint32_t width, uint32_t height) {
    if (!gpu.rt.available() || width_ == 0) return;
    ensureTargets(gpu, width, height);
}

bool PassRtReflections::active(const SceneFrame& frame) const {
    return frame.rtActive && frame.rtSet != VK_NULL_HANDLE && layout_ != VK_NULL_HANDLE && !pipelinesFailed_ &&
           frame.renderer.ssrEnabled() && frame.renderer.ssrIntensity() > 0.0f &&
           frame.renderer.debugView() == 0;
}

void PassRtReflections::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(t.gbuffer[0]);
    io.sample(t.gbuffer[1]);
    io.sample(t.gbuffer[2]);
    io.sample(t.gbuffer[3]);
    io.sample(t.gbuffer[SceneTargets::kGBufferMotion]);
    io.sample(t.depthSnapshot);
}

void PassRtReflections::record(SceneFrame& frame) {
    SceneTargets& t = frame.gpu.targets;
    if (!ensurePipelines(frame.gpu) || !ensureTargets(frame.gpu, t.width(), t.height())) return;

    const bool hasGiHistory = gi_.active(frame) && gi_.prevDepth().isValid() && gi_.hasHistory();
    const uint32_t w = t.width();
    const uint32_t h = t.height();
    const double absEye[3] = {
        frame.view.origin[0] + static_cast<double>(frame.view.eye.x),
        frame.view.origin[1] + static_cast<double>(frame.view.eye.y),
        frame.view.origin[2] + static_cast<double>(frame.view.eye.z),
    };
    constexpr double kBaseCell = 0.25;
    int32_t eyeCell[3];
    float eyeFrac[3];
    for (int a = 0; a < 3; ++a) {
        const double q = std::floor(absEye[a] / kBaseCell);
        eyeCell[a] = static_cast<int32_t>(q);
        eyeFrac[a] = static_cast<float>(absEye[a] - q * kBaseCell);
    }

    const uint32_t seedFrame = hasGiHistory ? frame.view.frameIndex : 0u;
    RtReflParamsGpu u{};
    std::memcpy(u.prevViewProj, gi_.prevViewProj().data, sizeof(u.prevViewProj));
    const bromath::Mat4 prevInv = bromath::minverse(gi_.prevViewProj());
    std::memcpy(u.prevInvViewProj, prevInv.data, sizeof(u.prevInvViewProj));
    u.eyeDelta[0] = hasGiHistory ? gi_.eyeDelta()[0] : 0.0f;
    u.eyeDelta[1] = hasGiHistory ? gi_.eyeDelta()[1] : 0.0f;
    u.eyeDelta[2] = hasGiHistory ? gi_.eyeDelta()[2] : 0.0f;
    u.eyeDelta[3] = hasGiHistory ? 1.0f : 0.0f;
    u.eyeCell[0] = eyeCell[0];
    u.eyeCell[1] = eyeCell[1];
    u.eyeCell[2] = eyeCell[2];
    u.eyeCell[3] = static_cast<int32_t>(seedFrame);
    u.eyeFrac[0] = eyeFrac[0];
    u.eyeFrac[1] = eyeFrac[1];
    u.eyeFrac[2] = eyeFrac[2];
    u.eyeFrac[3] = hasGiHistory ? gi_.jumpState() : 2.0f;
    u.dims[0] = static_cast<float>(w);
    u.dims[1] = static_cast<float>(h);
    u.dims[2] = std::max(frame.renderer.ssrMaxDistance(), 120.0f);
    u.dims[3] = frame.renderer.ssrIntensity();
    u.light[0] = frame.renderer.whiteLevel();

    const VkDescriptorBufferInfo ubo = device_->frameUniform(&u, sizeof(u));
    VkDescriptorSet set2 = device_->frameSet(setLayout_);
    if (!ubo.buffer || !set2) return;

    const uint32_t dst = curSlot_;
    const uint32_t prev = 1u - curSlot_;

    SceneVkDescriptorWriter wri;
    wri.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    wri.writeImage(1, t.gbuffer[2].view, frame.gpu.defaults.nearestSampler);
    wri.writeImage(2, t.gbuffer[3].view, frame.gpu.defaults.nearestSampler);
    wri.writeImage(3, t.gbuffer[SceneTargets::kGBufferMotion].view, frame.gpu.defaults.nearestSampler);
    wri.writeImage(4, t.depthSnapshot.view, frame.gpu.defaults.nearestSampler);
    wri.writeImage(5, hasGiHistory ? gi_.prevDepth().view : t.depthSnapshot.view,
                   frame.gpu.defaults.nearestSampler,
                   hasGiHistory ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    wri.writeImage(6, hasGiHistory ? gi_.prevNormal().view : t.gbuffer[2].view,
                   frame.gpu.defaults.nearestSampler,
                   hasGiHistory ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    wri.writeImage(7, reflRaw_.view, frame.gpu.defaults.nearestSampler, VK_IMAGE_LAYOUT_GENERAL);
    wri.writeImage(8, reflHist_[prev].view, frame.gpu.defaults.sampler, VK_IMAGE_LAYOUT_GENERAL);
    wri.writeImage(9, reflRaw_.view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    wri.writeImage(10, reflHist_[dst].view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    wri.writeImage(11, reflOut_.view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    wri.writeImage(12, t.gbuffer[0].view, frame.gpu.defaults.nearestSampler);
    wri.writeImage(13, t.gbuffer[1].view, frame.gpu.defaults.nearestSampler);
    wri.updateSet(device_->device(), set2);

    VkCommandBuffer cmd = frame.cmd;
    const VkDescriptorSet sets[4] = {frame.cameraSet, frame.lightingSet, set2, frame.rtSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 4, sets, 0, nullptr);

    // 1. Hybrid VNDF GGX / mirror hardware ray_query trace
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tracePipe_);
    vkCmdDispatch(cmd, (w + 7u) / 8u, (h + 7u) / 8u, 1);
    computeBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    // 2. Roughness-adaptive bilateral + virtual reflected point temporal reprojection
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, denoisePipe_);
    vkCmdDispatch(cmd, (w + 7u) / 8u, (h + 7u) / 8u, 1);
    computeBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    curSlot_ = prev;
}

}  // namespace bro::scene::vk
