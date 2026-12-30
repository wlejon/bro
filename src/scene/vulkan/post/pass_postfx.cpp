#include "scene/vulkan/post/pass_postfx.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_fullscreen.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "postfx.bk.src.h"
#include "util/log.h"

#include <algorithm>

namespace bro::scene::vk {

namespace {

constexpr VkImageUsageFlags kTargetUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

VkSampler linearClamp(SceneVkDevice& device) {
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    return device.sampler(info);
}

/// A frame set of `views` on combined-sampler bindings 0..n-1.
VkDescriptorSet samplerSet(SceneVkDevice& device, VkDescriptorSetLayout layout, VkSampler sampler,
                           std::initializer_list<VkImageView> views) {
    VkDescriptorSet set = device.frameSet(layout);
    if (set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    uint32_t binding = 0;
    for (VkImageView v : views) writer.writeImage(binding++, v, sampler);
    writer.updateSet(device.device(), set);
    return set;
}

/// A full-screen pass into `target`, left sampleable.
void drawInto(SceneFrame& frame, SceneVkImage& target, VkPipeline pipeline, VkPipelineLayout layout,
              VkDescriptorSet set, const void* push, uint32_t pushBytes) {
    if (set == VK_NULL_HANDLE || pipeline == VK_NULL_HANDLE || !target.isValid()) return;
    SceneFrameGraph::transition(frame.cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    fullscreen::draw(frame.gpu.device, frame.cmd, target, pipeline, layout, set, push, pushBytes);
    SceneFrameGraph::transition(frame.cmd, target, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void destroyPipelines(SceneVkDevice& device, std::initializer_list<VkPipeline*> pipelines) {
    VkDevice dev = device.device();
    for (VkPipeline* p : pipelines) {
        if (*p) device.defer([dev, pipeline = *p] { destroyScenePipeline(dev, pipeline, nullptr); });
        *p = VK_NULL_HANDLE;
    }
}

void destroyLayouts(SceneVkDevice& device, std::initializer_list<VkPipelineLayout*> layouts,
                    std::initializer_list<VkDescriptorSetLayout*> setLayouts) {
    VkDevice dev = device.device();
    std::vector<VkPipelineLayout> pLayouts;
    for (VkPipelineLayout* l : layouts) {
        if (*l) pLayouts.push_back(*l);
        *l = VK_NULL_HANDLE;
    }
    std::vector<VkDescriptorSetLayout> dLayouts;
    for (VkDescriptorSetLayout* l : setLayouts) {
        if (*l) dLayouts.push_back(*l);
        *l = VK_NULL_HANDLE;
    }
    if (!pLayouts.empty() || !dLayouts.empty()) {
        device.defer([dev, pLayouts = std::move(pLayouts), dLayouts = std::move(dLayouts)] {
            for (VkPipelineLayout l : pLayouts) vkDestroyPipelineLayout(dev, l, nullptr);
            for (VkDescriptorSetLayout l : dLayouts) vkDestroyDescriptorSetLayout(dev, l, nullptr);
        });
    }
}

}  // namespace

// --- Bloom + tonemap + LUT --------------------------------------------------

bool PassPostFx::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    sampler_ = linearClamp(gpu.device);
    singleSetLayout_ = fullscreen::samplerSetLayout(dev, 1);
    {
        // HDR, bloom, LUT, and the exposure's state.
        SceneVkDescriptorLayoutBuilder b;
        for (uint32_t i = 0; i < 3; ++i)
            b.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        b.addBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        tonemapSetLayout_ = b.build(dev);
    }
    if (!sampler_ || !singleSetLayout_ || !tonemapSetLayout_ || !exposure_.setup(gpu)) return false;
    brightLayout_ = fullscreen::layout(dev, singleSetLayout_, sizeof(float));
    blurLayout_ = fullscreen::layout(dev, singleSetLayout_, 4 * sizeof(float));
    tonemapLayout_ = fullscreen::layout(dev, tonemapSetLayout_, sizeof(TonemapPush));

    VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    VkShaderModule brightFs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "bloom_bright_frag");
    VkShaderModule blurFs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "blur_frag");
    brightPipeline_ = fullscreen::pipeline(dev, brightLayout_, vs, brightFs, SceneTargets::kHdrFormat, "bloom bright",
                                           "postfx_vert", "bloom_bright_frag");
    blurPipeline_ = fullscreen::pipeline(dev, blurLayout_, vs, blurFs, SceneTargets::kHdrFormat, "bloom blur",
                                         "postfx_vert", "blur_frag");
    for (VkShaderModule m : {vs, brightFs, blurFs}) SceneVkShaderModule::destroy(dev, m);

    // The tonemap's LUT binding samples this until a LUT is loaded.
    const uint8_t white[4] = {255, 255, 255, 255};
    if (!gpu.allocator.createTexture3D(white, 1, VK_FORMAT_R8G8B8A8_UNORM, lut_)) return false;
    return brightPipeline_ && blurPipeline_;
}

void PassPostFx::resize(SceneGpu& gpu, uint32_t, uint32_t) {
    const uint32_t width = gpu.targets.outputWidth(), height = gpu.targets.outputHeight();
    SceneVkAllocator& a = gpu.allocator;
    const VkFormat format = gpu.targets.ldrFormat();
    if (format != tonemapFormat_) {
        destroyPipelines(gpu.device, {&tonemapPipeline_});
        VkDevice dev = gpu.device.device();
        VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
        VkShaderModule fs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "tonemap_frag");
        tonemapPipeline_ =
            fullscreen::pipeline(dev, tonemapLayout_, vs, fs, format, "tonemap", "postfx_vert", "tonemap_frag");
        for (VkShaderModule m : {vs, fs}) SceneVkShaderModule::destroy(dev, m);
        tonemapFormat_ = tonemapPipeline_ ? format : VK_FORMAT_UNDEFINED;
    }
    for (SceneVkImage& img : bloom_) a.destroyImage(img);
    const uint32_t hw = std::max(1u, width / 2);
    const uint32_t hh = std::max(1u, height / 2);
    for (SceneVkImage& img : bloom_) {
        if (!a.createImage(hw, hh, SceneTargets::kHdrFormat, kTargetUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, img)) {
            LOG_ERROR("PassPostFx: Failed creating the %ux%u bloom targets", hw, hh);
        }
    }
}

void PassPostFx::cleanup(SceneGpu& gpu) {
    for (SceneVkImage& img : bloom_) gpu.allocator.destroyImage(img);
    gpu.allocator.destroyImage(lut_);
    exposure_.cleanup(gpu);
    destroyPipelines(gpu.device, {&brightPipeline_, &blurPipeline_, &tonemapPipeline_});
    sampler_ = VK_NULL_HANDLE;
    destroyLayouts(gpu.device, {&brightLayout_, &blurLayout_, &tonemapLayout_},
                   {&singleSetLayout_, &tonemapSetLayout_});
}

SceneVkImage& PassPostFx::source(const SceneFrame& frame) { return *frame.hdrResult; }

SceneVkImage& PassPostFx::output(const SceneFrame& frame) {
    return frame.tilt || frame.fxaa ? frame.gpu.targets.postLdr : frame.gpu.targets.ldr;
}

void PassPostFx::declare(const SceneFrame& frame, PassIO& io) const {
    io.sample(source(frame));
    io.colorTarget(output(frame));
}

bool PassPostFx::ensureLut(SceneGpu& gpu, const SceneRenderer& r) {
    if (r.colorLUTGeneration() != lutGeneration_) {
        lutGeneration_ = r.colorLUTGeneration();
        lutSize_ = 0;
        if (r.hasColorLUT() && r.colorLUTSize() > 1) {
            SceneVkImage lut;
            if (gpu.allocator.createTexture3D(r.colorLUTVoxels().data(), static_cast<uint32_t>(r.colorLUTSize()),
                                              VK_FORMAT_R8G8B8A8_UNORM, lut)) {
                gpu.allocator.destroyImage(lut_);
                lut_ = lut;
                lutSize_ = r.colorLUTSize();
            } else {
                LOG_ERROR("PassPostFx: Failed uploading the %d^3 colour LUT", r.colorLUTSize());
            }
        }
    }
    return lutSize_ > 1;
}

void PassPostFx::bloom(SceneFrame& frame, const SceneVkImage& hdr) {
    // Bright pass, then [0] -H-> [1] -V-> [0], reaching `strength` half-res texels.
    const float threshold = frame.renderer.bloomThreshold();
    drawInto(frame, bloom_[0], brightPipeline_, brightLayout_,
             samplerSet(*device_, singleSetLayout_, sampler_, {hdr.view}), &threshold, sizeof(threshold));
    const float strength = frame.renderer.bloomStrength();
    const float horizontal[4] = {strength / static_cast<float>(bloom_[0].width), 0.0f, 0.0f, 0.0f};
    drawInto(frame, bloom_[1], blurPipeline_, blurLayout_,
             samplerSet(*device_, singleSetLayout_, sampler_, {bloom_[0].view}), horizontal, sizeof(horizontal));
    const float vertical[4] = {0.0f, strength / static_cast<float>(bloom_[0].height), 0.0f, 0.0f};
    drawInto(frame, bloom_[0], blurPipeline_, blurLayout_,
             samplerSet(*device_, singleSetLayout_, sampler_, {bloom_[1].view}), vertical, sizeof(vertical));
}

namespace {

/// Linear sRGB of a black body at `kelvin` (1667-25000), its luminance 1:
/// the Planckian locus as Kim et al. fit it.
void planckian(double kelvin, double rgb[3]) {
    const double t = std::clamp(kelvin, 1667.0, 25000.0), i = 1000.0 / t;
    const double x = t <= 4000.0 ? -0.2661239 * i * i * i - 0.2343589 * i * i + 0.8776956 * i + 0.179910
                                 : -3.0258469 * i * i * i + 2.1070379 * i * i + 0.2226347 * i + 0.240390;
    const double y = t <= 2222.0   ? -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683
                     : t <= 4000.0 ? -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867
                                   : 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
    const double X = x / y, Z = (1.0 - x - y) / y;
    rgb[0] = 3.2404542 * X - 1.5371385 - 0.4985314 * Z;
    rgb[1] = -0.9692660 * X + 1.8760108 + 0.0415560 * Z;
    rgb[2] = 0.0556434 * X - 0.2040259 + 1.0572252 * Z;
}

/// The gains that show a light of `kelvin` as the working space's white and
/// keep its luminance; 1 for 0 K (no balance).
void whiteGains(float kelvin, float gain[3]) {
    gain[0] = gain[1] = gain[2] = 1.0f;
    if (kelvin <= 0.0f) return;
    double light[3], white[3];
    planckian(kelvin, light);
    planckian(6504.0, white);
    for (int c = 0; c < 3; ++c) gain[c] = static_cast<float>(white[c] / std::max(light[c], 0.02));
}

}  // namespace

void PassPostFx::record(SceneFrame& frame) {
    const SceneRenderer& r = frame.renderer;
    const SceneVkImage& hdr = source(frame);
    SceneVkImage& out = output(frame);
    // A debug view's values show as they are (SceneRenderer::setDebugView).
    const bool debug = r.debugView() != 0;
    const bool bloomOn =
        !debug && r.bloomEnabled() && r.bloomIntensity() > 0.0f && bloom_[0].isValid() && bloom_[1].isValid();
    if (bloomOn) bloom(frame, hdr);
    const bool lut = !debug && ensureLut(frame.gpu, r) && r.colorLUTAmount() > 0.0f;
    exposure_.record(frame, hdr);

    TonemapPush push{};
    const bool rawId = r.debugView() == 6 || r.debugView() == 7;
    push.gamma = rawId ? 1.0f : r.gamma();
    push.bloomIntensity = bloomOn ? r.bloomIntensity() : 0.0f;
    push.tonemapMode = rawId ? 3 : static_cast<int32_t>(debug ? SceneRenderer::ToneMap::Linear : r.toneMap());
    push.dither = (!rawId && r.ditherEnabled()) ? 1.0f : 0.0f;
    push.hdr = frame.gpu.targets.hdrOutput() ? 1.0f : 0.0f;
    whiteGains(debug ? 0.0f : r.whiteBalance(), push.white);
    push.night = debug ? 0.0f : r.nightVision();
    push.sharpen = frame.temporal ? r.temporalSharpness() : 0.0f;
    push.brush = !debug && r.drawn().on ? r.drawn().brush : 0.0f;
    if (lut) {
        const auto size = static_cast<float>(lutSize_);
        push.lutAmount = r.colorLUTAmount();
        push.lutScale = (size - 1.0f) / size;
        push.lutOffset = 0.5f / size;
    }
    VkDescriptorSet set = device_->frameSet(tonemapSetLayout_);
    if (set == VK_NULL_HANDLE) return;
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, hdr.view, sampler_);
    writer.writeImage(1, bloomOn ? bloom_[0].view : hdr.view, sampler_);
    writer.writeImage(2, lut_.view, lut_.sampler ? lut_.sampler : sampler_);
    writer.writeBuffer(3, exposure_.state(), SceneExposure::kStateBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    writer.updateSet(device_->device(), set);
    // The graph moved `out` to COLOR_ATTACHMENT_OPTIMAL (declare).
    fullscreen::draw(*device_, frame.cmd, out, tonemapPipeline_, tonemapLayout_, set, &push, sizeof(push));
    frame.ldrResult = &out;
}

void PassPostFx::submitted(SceneGpu&, uint64_t ticket) { exposure_.submitted(ticket); }

// --- Tilt-shift ---------------------------------------------------------------

bool PassTiltShift::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    sampler_ = linearClamp(gpu.device);
    singleSetLayout_ = fullscreen::samplerSetLayout(dev, 1);
    compositeSetLayout_ = fullscreen::samplerSetLayout(dev, 2);   // sharp, blurred
    if (!sampler_ || !singleSetLayout_ || !compositeSetLayout_) return false;
    blurLayout_ = fullscreen::layout(dev, singleSetLayout_, 4 * sizeof(float));
    compositeLayout_ = fullscreen::layout(dev, compositeSetLayout_, 5 * sizeof(float));
    return blurLayout_ && compositeLayout_;
}

void PassTiltShift::resize(SceneGpu& gpu, uint32_t, uint32_t) {
    const uint32_t width = gpu.targets.outputWidth(), height = gpu.targets.outputHeight();
    SceneVkAllocator& a = gpu.allocator;
    const VkFormat format = gpu.targets.ldrFormat();
    if (format != format_) {
        destroyPipelines(gpu.device, {&blurPipeline_, &compositePipeline_});
        VkDevice dev = gpu.device.device();
        VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
        VkShaderModule blurFs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "blur_frag");
        VkShaderModule compositeFs =
            createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "tilt_composite_frag");
        blurPipeline_ =
            fullscreen::pipeline(dev, blurLayout_, vs, blurFs, format, "tilt blur", "postfx_vert", "blur_frag");
        compositePipeline_ = fullscreen::pipeline(dev, compositeLayout_, vs, compositeFs, format, "tilt composite",
                                                  "postfx_vert", "tilt_composite_frag");
        for (VkShaderModule m : {vs, blurFs, compositeFs}) SceneVkShaderModule::destroy(dev, m);
        format_ = blurPipeline_ && compositePipeline_ ? format : VK_FORMAT_UNDEFINED;
    }
    for (SceneVkImage& img : blur_) a.destroyImage(img);
    a.destroyImage(out_);
    const uint32_t hw = std::max(1u, width / 2);
    const uint32_t hh = std::max(1u, height / 2);
    constexpr VkMemoryPropertyFlags kLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (!a.createImage(hw, hh, format, kTargetUsage, kLocal, blur_[0]) ||
        !a.createImage(hw, hh, format, kTargetUsage, kLocal, blur_[1]) ||
        !a.createImage(width, height, format, kTargetUsage, kLocal, out_)) {
        LOG_ERROR("PassTiltShift: Failed creating the %ux%u targets", width, height);
    }
}

void PassTiltShift::cleanup(SceneGpu& gpu) {
    for (SceneVkImage& img : blur_) gpu.allocator.destroyImage(img);
    gpu.allocator.destroyImage(out_);
    destroyPipelines(gpu.device, {&blurPipeline_, &compositePipeline_});
    sampler_ = VK_NULL_HANDLE;
    destroyLayouts(gpu.device, {&blurLayout_, &compositeLayout_}, {&singleSetLayout_, &compositeSetLayout_});
}

bool PassTiltShift::active(const SceneFrame& frame) const {
    return frame.tilt && frame.ldrResult &&
           (!isSetupDone() || (out_.isValid() && blur_[0].isValid() && blur_[1].isValid() && compositePipeline_));
}

void PassTiltShift::declare(const SceneFrame& frame, PassIO& io) const {
    io.sample(*frame.ldrResult);
    if (!frame.fxaa) io.colorTarget(frame.gpu.targets.ldr);
}

void PassTiltShift::record(SceneFrame& frame) {
    const SceneRenderer& r = frame.renderer;
    const SceneVkImage& sharp = *frame.ldrResult;
    const float strength = r.tiltShiftStrength();
    const float horizontal[4] = {strength / static_cast<float>(blur_[0].width), 0.0f, 0.0f, 0.0f};
    drawInto(frame, blur_[0], blurPipeline_, blurLayout_,
             samplerSet(*device_, singleSetLayout_, sampler_, {sharp.view}), horizontal, sizeof(horizontal));
    const float vertical[4] = {0.0f, strength / static_cast<float>(blur_[0].height), 0.0f, 0.0f};
    drawInto(frame, blur_[1], blurPipeline_, blurLayout_,
             samplerSet(*device_, singleSetLayout_, sampler_, {blur_[0].view}), vertical, sizeof(vertical));

    const float push[5] = {r.tiltShiftFocusCenter(), r.tiltShiftFocusWidth(), r.tiltShiftFeather(),
                           r.tiltShiftSaturation(), r.tiltShiftContrast()};
    VkDescriptorSet set = samplerSet(*device_, compositeSetLayout_, sampler_, {sharp.view, blur_[1].view});
    if (set == VK_NULL_HANDLE) return;
    if (frame.fxaa) {
        drawInto(frame, out_, compositePipeline_, compositeLayout_, set, push, sizeof(push));
        frame.ldrResult = &out_;
    } else {
        fullscreen::draw(*device_, frame.cmd, frame.gpu.targets.ldr, compositePipeline_, compositeLayout_, set, push,
                         sizeof(push));
        frame.ldrResult = &frame.gpu.targets.ldr;
    }
}

// --- FXAA ---------------------------------------------------------------------

bool PassFxaa::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    sampler_ = linearClamp(gpu.device);
    setLayout_ = fullscreen::samplerSetLayout(dev, 1);
    if (!sampler_ || !setLayout_) return false;
    layout_ = fullscreen::layout(dev, setLayout_, 4 * sizeof(float));
    return layout_ != VK_NULL_HANDLE;
}

void PassFxaa::resize(SceneGpu& gpu, uint32_t, uint32_t) {
    const VkFormat format = gpu.targets.ldrFormat();
    if (format == format_) return;
    destroyPipelines(gpu.device, {&pipeline_});
    VkDevice dev = gpu.device.device();
    VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    VkShaderModule fs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "fxaa_frag");
    pipeline_ = fullscreen::pipeline(dev, layout_, vs, fs, format, "fxaa", "postfx_vert", "fxaa_frag");
    SceneVkShaderModule::destroy(dev, vs);
    SceneVkShaderModule::destroy(dev, fs);
    format_ = pipeline_ ? format : VK_FORMAT_UNDEFINED;
}

void PassFxaa::cleanup(SceneGpu& gpu) {
    destroyPipelines(gpu.device, {&pipeline_});
    sampler_ = VK_NULL_HANDLE;
    destroyLayouts(gpu.device, {&layout_}, {&setLayout_});
}

bool PassFxaa::active(const SceneFrame& frame) const {
    return frame.fxaa && frame.ldrResult && frame.ldrResult != &frame.gpu.targets.ldr && (!isSetupDone() || pipeline_);
}

void PassFxaa::declare(const SceneFrame& frame, PassIO& io) const {
    io.sample(*frame.ldrResult);
    io.colorTarget(frame.gpu.targets.ldr);
}

void PassFxaa::record(SceneFrame& frame) {
    SceneVkImage& out = frame.gpu.targets.ldr;
    const float texel[4] = {1.0f / static_cast<float>(out.width), 1.0f / static_cast<float>(out.height), 0.0f, 0.0f};
    fullscreen::draw(*device_, frame.cmd, out, pipeline_, layout_,
                     samplerSet(*device_, setLayout_, sampler_, {frame.ldrResult->view}), texel, sizeof(texel));
    frame.ldrResult = &out;
}

}  // namespace bro::scene::vk
