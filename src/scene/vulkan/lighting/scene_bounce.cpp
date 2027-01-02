#include "scene/vulkan/lighting/scene_bounce.h"

#include "render/vulkan_util.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_timer.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "util/log.h"

#include "bounce.bk.src.h"

#include <bromath/mat.h>

#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

constexpr VkDeviceSize kVoxelBytes = static_cast<VkDeviceSize>(SceneBounce::kLevels) * SceneBounce::kVoxels *
                                     SceneBounce::kVoxels * SceneBounce::kVoxels * SceneBounce::kVoxelWords * 16;
constexpr VkDeviceSize kProbeBytes = static_cast<VkDeviceSize>(SceneBounce::kLevels) * SceneBounce::kProbes *
                                     SceneBounce::kProbes * SceneBounce::kProbes * SceneBounce::kProbeWords * 16;

// lighting/bounce.bk's BounceBlock.
struct alignas(16) BounceBlockGpu {
    float viewProj[16];
    float invViewProj[16];
    float params[4];
    float levels[3 * SceneBounce::kLevels][4];
    float probeFirst[SceneBounce::kLevels][4];
    float probePass[4];
};

int64_t floorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
int64_t mod(int64_t a, int64_t n) { return a - floorDiv(a, n) * n; }

// A window's least probe's world cell, modulo 256 an axis, packed (the
// probes' tags: lighting/bounce.bk's probe_tag).
float probeTagBase(const SceneBounce::Window& w) {
    int64_t packed = 0;
    for (int a = 0; a < 3; ++a) packed |= mod(floorDiv(w.origin[a], 4), 256) << (8 * a);
    return static_cast<float>(packed);
}

}  // namespace

bool SceneBounce::setup(SceneVkAllocator& allocator) {
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!allocator.createBuffer(kVoxelBytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, voxels_) ||
        !allocator.createBuffer(kProbeBytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, probes_)) {
        LOG_ERROR("SceneBounce: Failed creating the voxels and probes");
        return false;
    }
    return true;
}

void SceneBounce::cleanup(SceneVkAllocator& allocator) {
    allocator.destroyBuffer(voxels_);
    allocator.destroyBuffer(probes_);
    allocator.destroyImage(own_);
    published_ = false;
}

bool SceneBounce::ensure(SceneVkAllocator& allocator, uint32_t width, uint32_t height) {
    const uint32_t w = (width + 1) / 2, h = (height + 1) / 2;
    if (own_.isValid() && own_.width == w && own_.height == h) return true;
    allocator.destroyImage(own_);
    if (!allocator.createStorageImage(w, h, 1, VK_FORMAT_R16G16B16A16_SFLOAT, own_, false)) {
        LOG_ERROR("SceneBounce: Failed creating the surfaces' own light (%ux%u)", w, h);
        return false;
    }
    return true;
}

void SceneBounce::windowsFor(const double absEye[3], float voxel, Window out[kLevels]) {
    for (int l = 0; l < kLevels; ++l) {
        out[l].size = static_cast<double>(voxel) * static_cast<double>(1 << l);
        for (int a = 0; a < 3; ++a) {
            const int64_t cell = static_cast<int64_t>(std::floor(absEye[a] / out[l].size));
            // (Centred on the eye, in steps of 4 voxels: a probe's block.)
            out[l].origin[a] = floorDiv(cell - kVoxels / 2, 4) * 4;
        }
    }
}

void SceneBounce::publish(const Window windows[kLevels]) {
    for (int l = 0; l < kLevels; ++l) windows_[l] = windows[l];
    published_ = true;
}

void SceneBounce::follow(const SceneLightingUniforms& light) {
    auto luminance = [](const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
    // The sun by how far down its light goes (its direction is the light's
    // way), the flat ambient, the environment's light.
    float sky = luminance(light.ambientColor);
    if (light.iblParams[0] > 0.5f) sky += light.iblParams[1];
    float level = sky;
    if (light.sunDirection[3] > 0.0f)
        level += luminance(light.sunColor) * light.sunColor[3] * std::max(-light.sunDirection[1], 0.0f);
    level = std::max(level, 1e-4f);
    sky = std::max(sky, 0.05f * level);
    const auto doubled = [](float now, float was) { return was > 0.0f && (now > 2.0f * was || now < 0.5f * was); };
    if (doubled(level, level_) || doubled(sky, sky_)) catchUp_ = kCatchUp;
    level_ = level;
    sky_ = sky;

    if (light.sunDirection[3] <= 0.0f) return;
    float turned = 0.0f;
    for (int a = 0; a < 3; ++a) turned += (light.sunDirection[a] - sun_[a]) * (light.sunDirection[a] - sun_[a]);
    std::memcpy(sun_, light.sunDirection, sizeof(sun_));
    sunLooks_ = std::min(sunLooks_, std::floor(kSunTurn / std::max(std::sqrt(turned), 1e-6f)));
}

void SceneBounce::fillLighting(SceneLightingUniforms& light, const double absEye[3], float intensity) const {
    std::memset(light.bounce, 0, sizeof(light.bounce));
    std::memset(light.bounceLevels, 0, sizeof(light.bounceLevels));
    // (Nothing held, or the sun and sky just changed sharply: the probes hold
    // the light as it was, so this frame reads none, and its relight starts
    // the bounce again from the light as it is.)
    if (!published_ || intensity <= 0.0f || catchUp_ == kCatchUp) return;
    light.bounce[0] = intensity;
    light.bounce[1] = static_cast<float>(kLevels);
    for (int l = 0; l < kLevels; ++l) {
        const Window& w = windows_[l];
        for (int a = 0; a < 3; ++a) {
            light.bounceLevels[2 * l][a] = static_cast<float>(static_cast<double>(w.origin[a]) * w.size - absEye[a]);
            light.bounceLevels[2 * l + 1][a] = static_cast<float>(mod(floorDiv(w.origin[a], 4), kProbes));
        }
        light.bounceLevels[2 * l][3] = static_cast<float>(4.0 * w.size);
        light.bounceLevels[2 * l + 1][3] = probeTagBase(w);
    }
}

bool PassBounce::setup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxAnisotropy = 1.0f;
    sampler_ = gpu.device.sampler(si);
    if (!sampler_) return false;

    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    for (uint32_t g = 6; g <= 8; ++g)   // the G-buffer's g1, g3 and flags
        b.addBinding(g, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    setLayout_ = b.build(dev);
    if (!setLayout_) return false;
    // Sets 0 and 1 the frame's camera and lighting (bounce_relight lights
    // the voxels with the lighting), 2 the bounce light's own.
    const VkDescriptorSetLayout sets[3] = {gpu.defaults.cameraLayout, gpu.defaults.lightingLayout, setLayout_};
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 3;
    li.pSetLayouts = sets;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &layout_) != VK_SUCCESS) return false;

    auto build = [&](const char* entry, VkPipeline& out) {
        KernelHookStage stage;
        std::string err;
        if (!compileKernelStage("lighting/bounce.bk", kBkBounceSrc, entry, stage, err)) {
            LOG_ERROR("PassBounce: bounce.bk %s failed: %s", entry, err.c_str());
            return false;
        }
        VkShaderModule mod = SceneVkShaderModule::create(dev, stage.spirv);
        out = createComputePipeline(dev, mod, layout_, entry, stage.entry.c_str());
        SceneVkShaderModule::destroy(dev, mod);
        return out != VK_NULL_HANDLE;
    };
    return build("bounce_gather", gather_) && build("bounce_relight", relight_) && build("bounce_probes", probes_);
}

void PassBounce::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    gpu.device.defer([dev, p0 = gather_, p1 = relight_, p2 = probes_, lay = layout_, set = setLayout_] {
        for (VkPipeline p : {p0, p1, p2})
            if (p) destroyScenePipeline(dev, p, nullptr);
        if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
        if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
    });
    gather_ = relight_ = probes_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
}

bool PassBounce::active(const SceneFrame& frame) const {
    return !frame.rtActive && frame.renderer.bounceIntensity() > 0.0f && frame.gpu.bounce.own().isValid();
}

void PassBounce::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(t.depthSnapshot);
    io.sample(t.gbuffer[2]);
    io.sample(t.gbuffer[1]);
    io.sample(t.gbuffer[3]);
    io.sample(t.gbuffer[5]);
    io.storage(frame.gpu.bounce.own());
}

void PassBounce::record(SceneFrame& frame) {
    SceneBounce& bounce = frame.gpu.bounce;
    VkCommandBuffer cmd = frame.cmd;
    const SceneView& view = frame.view;
    const float voxel = frame.renderer.bounceVoxel();
    const uint32_t frameNodeId = frame.renderer.bounceFrameNodeId();
    if (voxel != voxel_ || frameNodeId != frameNodeId_) {
        bounce.reset();
        voxel_ = voxel;
        frameNodeId_ = frameNodeId;
    }

    double anchor[3];
    float rt[3][3];
    frame.renderer.resolveBounceFrame(view.origin, anchor, rt);
    const double relAbs[3] = {
        (view.origin[0] + static_cast<double>(view.eye.x)) - anchor[0],
        (view.origin[1] + static_cast<double>(view.eye.y)) - anchor[1],
        (view.origin[2] + static_cast<double>(view.eye.z)) - anchor[2],
    };
    const double bounceEye[3] = {
        rt[0][0] * relAbs[0] + rt[0][1] * relAbs[1] + rt[0][2] * relAbs[2],
        rt[1][0] * relAbs[0] + rt[1][1] * relAbs[1] + rt[1][2] * relAbs[2],
        rt[2][0] * relAbs[0] + rt[2][1] * relAbs[1] + rt[2][2] * relAbs[2],
    };
    bromath::Mat4 rMat = bromath::midentity();
    bromath::Mat4 rTMat = bromath::midentity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            rTMat.at(r, c) = rt[r][c];
            rMat.at(c, r) = rt[r][c];
        }
    }

    SceneBounce::Window windows[SceneBounce::kLevels];
    SceneBounce::windowsFor(bounceEye, voxel, windows);
    BounceBlockGpu u{};
    const bromath::Mat4 vp = bromath::mmul(view.relViewProj, rMat);
    const bromath::Mat4 invVp = bromath::mmul(rTMat, bromath::minverse(view.relViewProj));
    std::memcpy(u.viewProj, vp.data, sizeof(u.viewProj));
    std::memcpy(u.invViewProj, invVp.data, sizeof(u.invViewProj));
    u.params[0] = static_cast<float>(frame.gpu.targets.width());
    u.params[1] = static_cast<float>(frame.gpu.targets.height());
    u.params[2] = static_cast<float>(view.frameIndex);
    u.params[3] = static_cast<float>(SceneBounce::kLevels);
    const bool held = bounce.published();
    for (int l = 0; l < SceneBounce::kLevels; ++l) {
        const SceneBounce::Window& w = windows[l];
        for (int a = 0; a < 3; ++a) {
            u.levels[3 * l][a] = static_cast<float>(static_cast<double>(w.origin[a]) * w.size - bounceEye[a]);
            u.levels[3 * l + 1][a] = static_cast<float>(mod(w.origin[a], SceneBounce::kVoxels));
            u.levels[3 * l + 2][a] =
                held ? static_cast<float>(w.origin[a] - bounce.publishedWindows()[l].origin[a]) : 0.0f;
            u.probeFirst[l][a] = static_cast<float>(mod(floorDiv(w.origin[a], 4), SceneBounce::kProbes));
        }
        u.levels[3 * l][3] = static_cast<float>(w.size);
        u.probeFirst[l][3] = probeTagBase(w);
        u.levels[3 * l + 2][3] = held ? 0.0f : 1.0f;
    }

    const uint32_t probeStride = bounce.catchingUp() ? 1u : 8u;
    u.probePass[0] = static_cast<float>(probeStride);
    u.probePass[1] = static_cast<float>(view.frameIndex % probeStride);
    u.probePass[2] = bounce.sunLooks();
    const VkDescriptorBufferInfo ubo = frame.gpu.device.frameUniform(&u, sizeof(u));
    VkDescriptorSet set = frame.gpu.device.frameSet(setLayout_);
    if (!ubo.buffer || !set) return;
    SceneTargets& t = frame.gpu.targets;
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    w.writeImage(1, t.depthSnapshot.view, sampler_);
    w.writeImage(2, t.gbuffer[2].view, sampler_);
    w.writeImage(3, bounce.own().view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeBuffer(4, bounce.voxels().buffer, bounce.voxels().size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(5, bounce.probes().buffer, bounce.probes().size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeImage(6, t.gbuffer[1].view, sampler_);
    w.writeImage(7, t.gbuffer[3].view, sampler_);
    w.writeImage(8, t.gbuffer[5].view, sampler_);
    w.updateSet(frame.gpu.device.device(), set);

    // Nothing held yet: the probes start empty (a probe waits for its
    // quarter's update; the voxels are all cleared by this gather).
    if (!held) {
        render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdFillBuffer(cmd, bounce.probes().buffer, 0, VK_WHOLE_SIZE, 0u);
        render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    // The deferred light's records (a fragment stage's storage writes) and
    // every read of the probes so far this frame, before the gather.
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gather_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &frame.cameraSet, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 1, 1, &frame.lightingSet, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 2, 1, &set, 0, nullptr);
    constexpr uint32_t groups = SceneBounce::kVoxels / 4;
    vkCmdDispatch(cmd, groups, groups, groups * SceneBounce::kLevels);
    if (frame.timer) frame.timer->mark(cmd, "bounce:gather");
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    // Every voxel held lit by the light as it is now (out of view too).
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, relight_);
    vkCmdDispatch(cmd, groups, groups, groups * SceneBounce::kLevels);
    if (frame.timer) frame.timer->mark(cmd, "bounce:relight");
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    // An eighth of the probes (all, catching up), a workgroup each.
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, probes_);
    constexpr uint32_t perLevel = SceneBounce::kProbes * SceneBounce::kProbes * SceneBounce::kProbes;
    vkCmdDispatch(cmd, perLevel / probeStride * SceneBounce::kLevels, 1, 1);
    bounce.caughtUp();
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT);
    bounce.publish(windows);
}

}  // namespace bro::scene::vk
