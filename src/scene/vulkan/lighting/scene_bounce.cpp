#include "scene/vulkan/lighting/scene_bounce.h"

#include "render/vulkan_util.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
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
                                     SceneBounce::kVoxels * SceneBounce::kVoxels * 2 * 16;
constexpr VkDeviceSize kProbeBytes = static_cast<VkDeviceSize>(SceneBounce::kLevels) * SceneBounce::kProbes *
                                     SceneBounce::kProbes * SceneBounce::kProbes * SceneBounce::kProbeWords * 16;

// lighting/bounce.bk's BounceBlock.
struct alignas(16) BounceBlockGpu {
    float viewProj[16];
    float invViewProj[16];
    float rotation[16];
    float params[4];
    float levels[3 * SceneBounce::kLevels][4];
    float probeFirst[SceneBounce::kLevels][4];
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

uint32_t hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

// A rotation that turns the probes' rays each update, so their few
// directions cover the sphere over the updates the history blends.
void rayTurn(uint32_t update, float out[16]) {
    const float u1 = static_cast<float>(hash(update) & 0xffff) / 65535.0f;
    const float u2 = static_cast<float>(hash(update + 7919u) & 0xffff) / 65535.0f;
    const float u3 = static_cast<float>(hash(update + 104729u) & 0xffff) / 65535.0f;
    // A uniform random unit quaternion (Shoemake).
    const float a = std::sqrt(1.0f - u1), b = std::sqrt(u1);
    const float x = a * std::sin(6.2831853f * u2), y = a * std::cos(6.2831853f * u2);
    const float z = b * std::sin(6.2831853f * u3), w = b * std::cos(6.2831853f * u3);
    const float m[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),
                        2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                        2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y)};
    std::memset(out, 0, 16 * sizeof(float));
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r) out[c * 4 + r] = m[c * 3 + r];
    out[15] = 1.0f;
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
    allocator.destroyImage(leaving_);
    published_ = false;
}

bool SceneBounce::ensure(SceneVkAllocator& allocator, uint32_t width, uint32_t height) {
    const uint32_t w = (width + 1) / 2, h = (height + 1) / 2;
    if (leaving_.isValid() && leaving_.width == w && leaving_.height == h) return true;
    allocator.destroyImage(leaving_);
    if (!allocator.createStorageImage(w, h, 1, VK_FORMAT_R16G16B16A16_SFLOAT, leaving_, false)) {
        LOG_ERROR("SceneBounce: Failed creating the leaving light's image (%ux%u)", w, h);
        return false;
    }
    return true;
}

void SceneBounce::windowsFor(const bromath::Vec3& eye, float voxel, Window out[kLevels]) {
    const double e[3] = {eye.x, eye.y, eye.z};
    for (int l = 0; l < kLevels; ++l) {
        out[l].size = static_cast<double>(voxel) * static_cast<double>(1 << l);
        for (int a = 0; a < 3; ++a) {
            const int64_t cell = static_cast<int64_t>(std::floor(e[a] / out[l].size));
            // (Centred on the eye, in steps of 4 voxels: a probe's block.)
            out[l].origin[a] = floorDiv(cell - kVoxels / 2, 4) * 4;
        }
    }
}

void SceneBounce::publish(const Window windows[kLevels]) {
    for (int l = 0; l < kLevels; ++l) windows_[l] = windows[l];
    published_ = true;
}

void SceneBounce::fillLighting(SceneLightingUniforms& light, const bromath::Vec3& eye, float intensity) const {
    std::memset(light.bounce, 0, sizeof(light.bounce));
    std::memset(light.bounceLevels, 0, sizeof(light.bounceLevels));
    if (!published_ || intensity <= 0.0f) return;
    light.bounce[0] = intensity;
    light.bounce[1] = static_cast<float>(kLevels);
    const double e[3] = {eye.x, eye.y, eye.z};
    for (int l = 0; l < kLevels; ++l) {
        const Window& w = windows_[l];
        for (int a = 0; a < 3; ++a) {
            light.bounceLevels[2 * l][a] = static_cast<float>(static_cast<double>(w.origin[a]) * w.size - e[a]);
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
    setLayout_ = b.build(dev);
    if (!setLayout_) return false;
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 1;
    li.pSetLayouts = &setLayout_;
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
    return build("bounce_gather", gather_) && build("bounce_probes", probes_);
}

void PassBounce::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    for (VkPipeline p : {gather_, probes_}) {
        if (p) gpu.device.defer([dev, p] { destroyScenePipeline(dev, p, nullptr); });
    }
    if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    gather_ = probes_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
}

bool PassBounce::active(const SceneFrame& frame) const {
    return frame.renderer.bounceIntensity() > 0.0f && frame.gpu.bounce.leaving().isValid();
}

void PassBounce::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(t.depthSnapshot);
    io.sample(t.gbuffer[2]);
    io.storage(frame.gpu.bounce.leaving());
}

void PassBounce::record(SceneFrame& frame) {
    SceneBounce& bounce = frame.gpu.bounce;
    VkCommandBuffer cmd = frame.cmd;
    const SceneView& view = frame.view;
    const float voxel = frame.renderer.bounceVoxel();
    if (voxel != voxel_) {
        bounce.reset();
        voxel_ = voxel;
    }

    SceneBounce::Window windows[SceneBounce::kLevels];
    SceneBounce::windowsFor(view.eye, voxel, windows);
    BounceBlockGpu u{};
    std::memcpy(u.viewProj, view.relViewProj.data, sizeof(u.viewProj));
    const bromath::Mat4 inv = bromath::minverse(view.relViewProj);
    std::memcpy(u.invViewProj, inv.data, sizeof(u.invViewProj));
    rayTurn(view.frameIndex, u.rotation);
    u.params[0] = static_cast<float>(frame.gpu.targets.width());
    u.params[1] = static_cast<float>(frame.gpu.targets.height());
    u.params[2] = static_cast<float>(view.frameIndex);
    u.params[3] = static_cast<float>(SceneBounce::kLevels);
    const double e[3] = {view.eye.x, view.eye.y, view.eye.z};
    const bool held = bounce.published();
    for (int l = 0; l < SceneBounce::kLevels; ++l) {
        const SceneBounce::Window& w = windows[l];
        for (int a = 0; a < 3; ++a) {
            u.levels[3 * l][a] = static_cast<float>(static_cast<double>(w.origin[a]) * w.size - e[a]);
            u.levels[3 * l + 1][a] = static_cast<float>(mod(w.origin[a], SceneBounce::kVoxels));
            u.levels[3 * l + 2][a] =
                held ? static_cast<float>(w.origin[a] - bounce.publishedWindows()[l].origin[a]) : 0.0f;
            u.probeFirst[l][a] = static_cast<float>(mod(floorDiv(w.origin[a], 4), SceneBounce::kProbes));
        }
        u.levels[3 * l][3] = static_cast<float>(w.size);
        u.probeFirst[l][3] = probeTagBase(w);
        u.levels[3 * l + 2][3] = held ? 0.0f : 1.0f;
    }

    const VkDescriptorBufferInfo ubo = frame.gpu.device.frameUniform(&u, sizeof(u));
    VkDescriptorSet set = frame.gpu.device.frameSet(setLayout_);
    if (!ubo.buffer || !set) return;
    SceneTargets& t = frame.gpu.targets;
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    w.writeImage(1, t.depthSnapshot.view, sampler_);
    w.writeImage(2, t.gbuffer[2].view, sampler_);
    w.writeImage(3, bounce.leaving().view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    w.writeBuffer(4, bounce.voxels().buffer, bounce.voxels().size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(5, bounce.probes().buffer, bounce.probes().size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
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
    // The deferred light's leaving light (a fragment stage's storage writes)
    // and every read of the probes so far this frame, before the gather.
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gather_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    constexpr uint32_t groups = SceneBounce::kVoxels / 4;
    vkCmdDispatch(cmd, groups, groups, groups * SceneBounce::kLevels);
    if (frame.timer) frame.timer->mark(cmd, "bounce:gather");
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    // An eighth of the probes, a workgroup each.
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, probes_);
    constexpr uint32_t probeGroups = SceneBounce::kProbes * SceneBounce::kProbes * SceneBounce::kProbes / 8;
    vkCmdDispatch(cmd, probeGroups * SceneBounce::kLevels, 1, 1);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT);
    bounce.publish(windows);
}

}  // namespace bro::scene::vk
