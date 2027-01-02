#include "scene/vulkan/post/pass_ssao.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_fullscreen.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "postfx.bk.src.h"
#include "util/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {
constexpr VkFormat kAoFormat = VK_FORMAT_R8_UNORM;
}  // namespace

// --- PassSSAO -----------------------------------------------------------------

namespace {

// The GL renderer's deterministic LCG, so the kernel and noise (and with them
// the AO) are the same across runs, machines and backends. [0, 1).
struct Lcg {
    uint32_t seed = 0x9e3779b9u;
    float operator()() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
    }
};

}  // namespace

// Hemisphere kernel: unit vectors with z >= 0 (tangent space, +z along the
// surface normal), each at a random length pulled toward the origin
// (lerp(0.1, 1, t^2)) so samples cluster near the fragment. Then the 4x4
// tiling rotation noise: a random xy per texel in [0, 1], which the shader
// expands to [-1, 1]. One sequence feeds both, as in GL.
void PassSSAO::generateKernel() {
    Lcg frand;
    for (int i = 0; i < 16; ++i) {
        float x = frand() * 2.0f - 1.0f;
        float y = frand() * 2.0f - 1.0f;
        float z = frand();
        float len = std::sqrt(x * x + y * y + z * z);
        if (len < 1e-4f) { x = 0; y = 0; z = 1; len = 1; }
        const float t = static_cast<float>(i) / 16.0f;
        const float scale = (0.1f + 0.9f * t * t) * frand();
        kernel_[i * 4 + 0] = (x / len) * scale;
        kernel_[i * 4 + 1] = (y / len) * scale;
        kernel_[i * 4 + 2] = (z / len) * scale;
        kernel_[i * 4 + 3] = 0.0f;
    }
    for (int i = 0; i < 16; ++i) {
        noisePixels_[i * 4 + 0] = static_cast<uint8_t>(frand() * 255.0f);
        noisePixels_[i * 4 + 1] = static_cast<uint8_t>(frand() * 255.0f);
        noisePixels_[i * 4 + 2] = 0;
        noisePixels_[i * 4 + 3] = 255;
    }
}

bool PassSSAO::createNoise(SceneGpu& gpu) {
    TextureDesc desc{};
    desc.width = 4;
    desc.height = 4;
    desc.magFilter = VK_FILTER_NEAREST;
    desc.minFilter = VK_FILTER_NEAREST;
    desc.generateMipmaps = false;
    desc.enableAnisotropy = false;
    return gpu.allocator.createTexture2D(noisePixels_, desc, noise_);
}

bool PassSSAO::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    generateKernel();
    if (!createNoise(gpu)) return false;

    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    clampSampler_ = gpu.device.sampler(sampler);
    if (clampSampler_ == VK_NULL_HANDLE) return false;

    SceneVkDescriptorLayoutBuilder ssaoSet;
    ssaoSet.addBinding(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    ssaoSet.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    ssaoSet.addBinding(2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    ssaoSetLayout_ = ssaoSet.build(dev);
    SceneVkDescriptorLayoutBuilder blurSet;
    blurSet.addBinding(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    blurSet.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    blurSetLayout_ = blurSet.build(dev);
    if (!ssaoSetLayout_ || !blurSetLayout_) return false;
    ssaoLayout_ = fullscreen::layout(dev, ssaoSetLayout_, 0);
    blurLayout_ = fullscreen::layout(dev, blurSetLayout_, 4 * sizeof(float));
    if (!ssaoLayout_ || !blurLayout_) return false;

    VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    VkShaderModule ssaoFs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "ssao_frag");
    VkShaderModule blurFs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "ao_blur_frag");
    ssaoPipeline_ = fullscreen::pipeline(dev, ssaoLayout_, vs, ssaoFs, kAoFormat, "ssao", "postfx_vert", "ssao_frag");
    blurPipeline_ = fullscreen::pipeline(dev, blurLayout_, vs, blurFs, kAoFormat, "ssao blur", "postfx_vert",
                                         "ao_blur_frag");
    for (VkShaderModule m : {vs, ssaoFs, blurFs}) SceneVkShaderModule::destroy(dev, m);
    return ssaoPipeline_ && blurPipeline_;
}

void PassSSAO::resize(SceneGpu& gpu, uint32_t width, uint32_t height) {
    for (SceneVkImage& img : ao_) gpu.allocator.destroyImage(img);
    const uint32_t w = std::max(1u, width / 2);
    const uint32_t h = std::max(1u, height / 2);
    for (SceneVkImage& img : ao_) {
        if (!gpu.allocator.createImage(w, h, kAoFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, img)) {
            LOG_ERROR("PassSSAO: Failed creating the %ux%u AO targets", w, h);
        }
    }
}

void PassSSAO::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    for (SceneVkImage& img : ao_) gpu.allocator.destroyImage(img);
    gpu.allocator.destroyImage(noise_);
    gpu.device.defer([dev, p0 = ssaoPipeline_, p1 = blurPipeline_, l0 = ssaoLayout_, l1 = blurLayout_,
                      s0 = ssaoSetLayout_, s1 = blurSetLayout_] {
        if (p0) destroyScenePipeline(dev, p0, nullptr);
        if (p1) destroyScenePipeline(dev, p1, nullptr);
        if (l0) vkDestroyPipelineLayout(dev, l0, nullptr);
        if (l1) vkDestroyPipelineLayout(dev, l1, nullptr);
        if (s0) vkDestroyDescriptorSetLayout(dev, s0, nullptr);
        if (s1) vkDestroyDescriptorSetLayout(dev, s1, nullptr);
    });
    clampSampler_ = VK_NULL_HANDLE;
    ssaoPipeline_ = blurPipeline_ = VK_NULL_HANDLE;
    ssaoLayout_ = blurLayout_ = VK_NULL_HANDLE;
    ssaoSetLayout_ = blurSetLayout_ = VK_NULL_HANDLE;
}

bool PassSSAO::active(const SceneFrame& frame) const {
    return frame.ssao && (!isSetupDone() || (ao_[0].isValid() && ao_[1].isValid()));
}

void PassSSAO::declare(const SceneFrame& frame, PassIO& io) const {
    io.sample(frame.gpu.targets.depthSnapshot);
}

void PassSSAO::draw(SceneFrame& frame, SceneVkImage& target, VkPipeline pipeline, VkPipelineLayout layout,
                    VkDescriptorSet set, const float* push) {
    SceneFrameGraph::transition(frame.cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    fullscreen::draw(*device_, frame.cmd, target, pipeline, layout, set, push, push ? 4 * sizeof(float) : 0);
    SceneFrameGraph::transition(frame.cmd, target, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void PassSSAO::record(SceneFrame& frame) {
    const SceneRenderer& r = frame.renderer;
    Uniforms u{};
    std::memcpy(u.proj, frame.view.proj.data, sizeof(u.proj));
    std::memcpy(u.invProj, frame.view.invProj.data, sizeof(u.invProj));
    std::memcpy(u.kernel, kernel_, sizeof(u.kernel));
    u.params[0] = r.ssaoRadius();
    u.params[1] = r.ssaoBias();
    u.params[2] = static_cast<float>(ao_[0].width) / 4.0f;
    u.params[3] = static_cast<float>(ao_[0].height) / 4.0f;
    const VkDescriptorBufferInfo ubo = device_->frameUniform(&u, sizeof(u));
    VkDescriptorSet ssaoSet = device_->frameSet(ssaoSetLayout_);
    if (ubo.buffer == VK_NULL_HANDLE || ssaoSet == VK_NULL_HANDLE) return;
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, frame.gpu.targets.depthSnapshot.view, frame.gpu.targets.depthSnapshot.sampler);
    writer.writeImage(1, noise_.view, noise_.sampler);
    writer.writeBuffer(2, ubo.buffer, ubo.range, ubo.offset);
    writer.updateSet(device_->device(), ssaoSet);
    draw(frame, ao_[0], ssaoPipeline_, ssaoLayout_, ssaoSet, nullptr);

    const float across[4] = {1.0f / static_cast<float>(ao_[0].width), 0.0f, 0.0f, 0.0f};
    const float down[4] = {0.0f, 1.0f / static_cast<float>(ao_[0].height), 0.0f, 0.0f};
    for (int pass = 0; pass < 2; ++pass) {
        SceneVkImage& src = ao_[pass];
        SceneVkImage& dst = ao_[1 - pass];
        VkDescriptorSet set = device_->frameSet(blurSetLayout_);
        if (set == VK_NULL_HANDLE) return;
        SceneVkDescriptorWriter blurWriter;
        blurWriter.writeImage(0, src.view, clampSampler_);
        blurWriter.writeImage(1, frame.gpu.targets.depthSnapshot.view, frame.gpu.targets.depthSnapshot.sampler);
        blurWriter.updateSet(device_->device(), set);
        draw(frame, dst, blurPipeline_, blurLayout_, set, pass == 0 ? across : down);
    }
}

}  // namespace bro::scene::vk
