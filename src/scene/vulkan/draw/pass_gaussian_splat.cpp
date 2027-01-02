#include "scene/vulkan/draw/pass_gaussian_splat.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "render/vulkan_util.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/draw/kernel_pipeline.h"
#include "scene/vulkan/draw/splat_pass_util.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_depth.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "util/log.h"
#include "gaussian_splat.bk.src.h"
#include "gaussian_splat_project.bk.src.h"
#include "gaussian_splat_sort.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace bro::scene::vk {

namespace {
constexpr VkDeviceSize kRecordBytes = 48;          // gaussian_splat_project.bk's record
constexpr uint32_t kMaxSplats = 65535u * 256u;     // one dispatch of the projection
constexpr uint32_t kLarge = 1u << 16;              // a smaller cloud is not thinned, nor asks what hides it
// gaussian_splat_sort.bk's.
constexpr uint32_t kBlock = 1024;
constexpr uint32_t kChunk = 1024;
constexpr uint32_t kDigits = 64;
constexpr uint32_t kDigitBits = 6;
constexpr uint32_t kPasses = 4;
static_assert(kPasses % 2 == 0);   // the order ends in the buffers it began in
constexpr VkDeviceSize kBlocksArgs = 0, kChunksArgs = 12, kDrawArgs = 24, kArgsBytes = 44;

// The node as this pass draws it, or none: one drawn as a surface is PassOpaqueSplat's.
const GaussianSplatNode* blended(const SceneVkDevice& device, const SceneNode* node) {
    if (node->type() != SceneNode::Type::GaussianSplat) return nullptr;
    const auto* splat = static_cast<const GaussianSplatNode*>(node);
    return drawnOpaque(device, *splat) ? nullptr : splat;
}

void computeBarrier(VkCommandBuffer cmd) {
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                 VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
}
}  // namespace

bool PassGaussianSplat::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    allocator_ = &gpu.allocator;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder draw;
    draw.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    draw.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    draw.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    setLayout_ = draw.build(dev);
    if (!setLayout_) return false;
    layout_ = kernelPipelineLayout(dev, {setLayout_});
    vs_ = createKernelStageModule(dev, "draw/gaussian_splat.bk", kBkGaussianSplatSrc, "gaussian_splat_vert");
    fs_ = createKernelStageModule(dev, "draw/gaussian_splat.bk", kBkGaussianSplatSrc, "gaussian_splat_frag");
    if (!layout_ || !vs_ || !fs_) return false;

    // Accumulate blended splats in FP32 when the device supports blending into
    // R32G32B32A32_SFLOAT, avoiding systematic FP16 round-toward-zero darkening
    // across hundreds of overlapping splats on AMD RDNA and software rasterizers.
    VkFormatProperties fp32Props{};
    vkGetPhysicalDeviceFormatProperties(gpu.device.physicalDevice(), VK_FORMAT_R32G32B32A32_SFLOAT, &fp32Props);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((fp32Props.optimalTilingFeatures & need) == need) {
        SceneVkDescriptorLayoutBuilder comp;
        comp.addBinding(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        compSetLayout_ = comp.build(dev);
        compLayout_ = compSetLayout_ ? kernelPipelineLayout(dev, {compSetLayout_}) : VK_NULL_HANDLE;
        compVs_ = createKernelStageModule(dev, "draw/gaussian_splat.bk", kBkGaussianSplatSrc,
                                          "gaussian_splat_comp_vert");
        compFs_ = createKernelStageModule(dev, "draw/gaussian_splat.bk", kBkGaussianSplatSrc,
                                          "gaussian_splat_comp_frag");
        accumSupported_ = (compSetLayout_ && compLayout_ && compVs_ && compFs_);
    }

    SceneVkDescriptorLayoutBuilder project;
    project.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    for (uint32_t i = 1; i <= 5; ++i)
        project.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    projectSetLayout_ = project.build(dev);
    if (!projectSetLayout_) return false;
    projectLayout_ = kernelPipelineLayout(dev, {projectSetLayout_});
    if (!projectLayout_) return false;
    projectPipe_ = kernelComputePipeline(dev, projectLayout_, "draw/gaussian_splat_project.bk",
                                         kBkGaussianSplatProjectSrc, "splat_project");
    if (!projectPipe_ || !pyramid_.setup(gpu)) return false;

    SceneVkDescriptorLayoutBuilder sorting;
    for (uint32_t i = 0; i <= 6; ++i)
        sorting.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    sortSetLayout_ = sorting.build(dev);
    if (!sortSetLayout_) return false;
    sortLayout_ = kernelPipelineLayout(dev, {sortSetLayout_}, sizeof(SortPush));
    if (!sortLayout_) return false;
    static const char* const kStages[5] = {"splat_sort_count", "splat_sort_reduce", "splat_sort_sums",
                                           "splat_sort_scan", "splat_sort_scatter"};
    for (int i = 0; i < 5; ++i) {
        sortPipes_[i] = kernelComputePipeline(dev, sortLayout_, "draw/gaussian_splat_sort.bk",
                                              kBkGaussianSplatSortSrc, kStages[i]);
        if (!sortPipes_[i]) return false;
    }
    return true;
}

void PassGaussianSplat::destroy(Splats& s) {
    for (SceneVkBuffer* b : {&s.rows, &s.harmonics, &s.records, &s.keys[0], &s.keys[1], &s.values[0], &s.values[1],
                             &s.counts, &s.sums, &s.args})
        allocator_->destroyBuffer(*b);
    s = {};
}

void PassGaussianSplat::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    pipelines_.destroy(gpu.device);
    if (accum_.isValid()) gpu.allocator.destroyImage(accum_);
    accumSupported_ = false;
    accumReady_ = false;
    for (auto& [id, s] : splats_) destroy(s);
    splats_.clear();
    pyramid_.cleanup(gpu);
    std::vector<VkPipeline> pipes;
    if (projectPipe_) pipes.push_back(projectPipe_);
    for (VkPipeline& p : sortPipes_) {
        if (p) pipes.push_back(p);
        p = VK_NULL_HANDLE;
    }
    projectPipe_ = VK_NULL_HANDLE;
    std::vector<VkPipelineLayout> layouts;
    for (VkPipelineLayout* l : {&layout_, &compLayout_, &projectLayout_, &sortLayout_}) {
        if (*l) layouts.push_back(*l);
        *l = VK_NULL_HANDLE;
    }
    std::vector<VkDescriptorSetLayout> setLayouts;
    for (VkDescriptorSetLayout* l : {&setLayout_, &compSetLayout_, &projectSetLayout_, &sortSetLayout_}) {
        if (*l) setLayouts.push_back(*l);
        *l = VK_NULL_HANDLE;
    }
    if (!pipes.empty() || !layouts.empty() || !setLayouts.empty()) {
        gpu.device.defer([dev, pipes = std::move(pipes), layouts = std::move(layouts),
                          setLayouts = std::move(setLayouts)] {
            for (VkPipeline old : pipes) destroyScenePipeline(dev, old, nullptr);
            for (VkPipelineLayout l : layouts) vkDestroyPipelineLayout(dev, l, nullptr);
            for (VkDescriptorSetLayout l : setLayouts) vkDestroyDescriptorSetLayout(dev, l, nullptr);
        });
    }
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, fs_);
    SceneVkShaderModule::destroy(dev, compVs_);
    SceneVkShaderModule::destroy(dev, compFs_);
    vs_ = fs_ = compVs_ = compFs_ = VK_NULL_HANDLE;
}

void PassGaussianSplat::releaseNodes(SceneGpu&, std::span<const uint32_t> ids) {
    for (uint32_t id : ids) {
        auto it = splats_.find(id);
        if (it == splats_.end()) continue;
        destroy(it->second);
        splats_.erase(it);
    }
}

bool PassGaussianSplat::active(const SceneFrame& frame) const {
    for (SceneNode* n : frame.lists.nodes) {
        const GaussianSplatNode* node = blended(frame.gpu.device, n);
        if (node && node->splatCount() > 0) return true;
    }
    return false;
}

bool PassGaussianSplat::asksDepth(const SceneFrame& frame) const {
    for (SceneNode* n : frame.lists.nodes) {
        const GaussianSplatNode* node = blended(frame.gpu.device, n);
        if (node && node->splatCount() >= kLarge) return true;
    }
    return false;
}

void PassGaussianSplat::declare(const SceneFrame&, PassIO& io) const {
    io.hdr();
}

bool PassGaussianSplat::reserve(Splats& s, uint32_t count) {
    if (s.capacity >= count) return true;
    for (SceneVkBuffer* b : {&s.records, &s.keys[0], &s.keys[1], &s.values[0], &s.values[1], &s.counts, &s.sums,
                             &s.args})
        allocator_->destroyBuffer(*b);
    s.capacity = 0;
    s.ready = false;
    const VkDeviceSize n = count;
    const VkDeviceSize entries = (n + kBlock - 1) / kBlock * kDigits;
    const auto make = [&](SceneVkBuffer& b, VkDeviceSize bytes, VkBufferUsageFlags more = 0) {
        return allocator_->createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | more,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, b);
    };
    if (!make(s.records, n * kRecordBytes) || !make(s.keys[0], n * 4) || !make(s.keys[1], n * 4) ||
        !make(s.values[0], n * 4) || !make(s.values[1], n * 4) || !make(s.counts, entries * 4) ||
        !make(s.sums, (entries + kChunk - 1) / kChunk * 4) ||
        !make(s.args, kArgsBytes, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT))
        return false;
    s.capacity = count;
    return true;
}

// A held cloud's rows and harmonics, when the node's splats are others.
bool PassGaussianSplat::uploadCloud(Splats& s, const GaussianSplatNode& node) {
    if (s.uploaded == node.sourceGeneration()) return true;
    allocator_->destroyBuffer(s.rows);
    allocator_->destroyBuffer(s.harmonics);
    s.uploaded = 0;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkDeviceSize rows = node.cloud().count() * kSplatRowBytes;
    if (!allocator_->createBuffer(rows, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, s.rows) ||
        !allocator_->stageAndUploadBuffer(s.rows.buffer, rows, 0,
                                          [&](uint8_t* to) { node.writeRows(reinterpret_cast<float*>(to)); }))
        return false;
    if (const VkDeviceSize bytes = node.cloud().count() * node.harmonicWords() * sizeof(uint32_t)) {
        if (!allocator_->createBuffer(bytes, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, s.harmonics) ||
            !allocator_->stageAndUploadBuffer(s.harmonics.buffer, bytes, 0, [&](uint8_t* to) {
                node.writeHarmonics(reinterpret_cast<uint32_t*>(to));
            }))
            return false;
    }
    s.uploaded = node.sourceGeneration();
    return true;
}

void PassGaussianSplat::prepare(SceneFrame& frame) {
    if (!projectPipe_ || !sortPipes_[4] || frame.view.width == 0 || frame.view.height == 0) return;
    const SceneView view = frame.view.steady();
    pyramidBuilt_ = false;
    for (SceneNode* node : frame.lists.nodes) {
        const GaussianSplatNode* splat = blended(*device_, node);
        if (splat && !frame.renderer.cameraCulled(node)) prepareNode(frame, view, *splat);
    }
}

void PassGaussianSplat::prepareNode(SceneFrame& frame, const SceneView& view, const GaussianSplatNode& node) {
    const uint32_t count = drawnSplats(node, kMaxSplats);
    if (count == 0) return;
    if (count < node.splatCount() && !warned_) {
        LOG_WARN("PassGaussianSplat: '%s' draws %u of its %zu splats (its buffer's, %u at most)", node.name().c_str(),
                 count, node.splatCount(), kMaxSplats);
        warned_ = true;
    }
    Splats& s = splats_[node.id()];
    const auto& bound = node.externalSplatBuffer();
    if (bound) {
        allocator_->destroyBuffer(s.rows);
        allocator_->destroyBuffer(s.harmonics);
        s.uploaded = 0;
    } else if (!uploadCloud(s, node)) {
        s.ready = false;
        return;
    }
    if (!reserve(s, count)) return;

    const bromath::Mat4& model = node.worldMatrix();
    Projection p{};
    // Camera-relative: the eye comes off the model, so the view is rotation only.
    std::memcpy(p.model, view.relative(model).data, sizeof(p.model));
    std::memcpy(p.view, view.relView.data, sizeof(p.view));
    std::memcpy(p.proj, view.proj.data, sizeof(p.proj));
    const bromath::Vec3 eye = bromath::mtransformPoint(bromath::minverse(model), view.eye);
    p.eye[0] = eye.x;
    p.eye[1] = eye.y;
    p.eye[2] = eye.z;
    p.focal[0] = 0.5f * static_cast<float>(view.width) * std::fabs(view.proj.data[0]);
    // Signed: Vulkan's clip y points down (proj[5] < 0), so the footprint's
    // pixel offsets, projected through the same focal lengths, must too, or
    // every tilted splat draws mirrored about its row.
    p.focal[1] = 0.5f * static_cast<float>(view.height) * view.proj.data[5];
    p.viewport[0] = static_cast<float>(view.width);
    p.viewport[1] = static_cast<float>(view.height);
    p.a[0] = count;
    p.a[1] = node.harmonicCoefficients();
    p.a[2] = node.harmonicWords();
    p.a[3] = view.perspective ? 1 : 0;
    p.b[0] = count >= kLarge ? 1 : 0;

    const bool sameSource = s.source == node.sourceGeneration();
    if (!bound) s.watch = nullptr;
    else if (!sameSource || !s.watch) s.watch = device_->context().compute().watchWrites(*bound);
    const bool seen = !bound || s.watch;   // every write to the splats shows
    const uint64_t writes = s.watch ? s.watch->count() : 0;
    const bool same = s.ready && seen && sameSource && s.writes == writes &&
                      std::memcmp(&s.projection, &p, sizeof(p)) == 0;
    if (same && s.whole) return;
    s.projection = p;   // (what hides them is not of it)
    s.whole = false;

    bool hides = !same && count >= kLarge && frame.gpu.targets.width() == view.width &&
                 frame.gpu.targets.height() == view.height;
    if (hides && !pyramidBuilt_) pyramidBuilt_ = pyramid_.reserve(frame.gpu) && pyramid_.build(frame);
    hides = hides && pyramidBuilt_;
    if (hides) {
        p.b[1] = pyramid_.width();
        p.b[2] = pyramid_.height();
        p.b[3] = pyramid_.levels();
    }

    const VkBuffer rows = bound ? bound->buffer() : s.rows.buffer;
    const SceneVkBuffer& harmonics = s.harmonics.buffer ? s.harmonics : s.sums;   // (any: none are read)
    const VkDescriptorBufferInfo ubo = device_->frameUniform(&p, sizeof(p));
    VkDescriptorSet set = device_->frameSet(projectSetLayout_);
    if (!ubo.buffer || !set) return;
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    w.writeBuffer(1, rows, count * kSplatRowBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(2, harmonics.buffer, harmonics.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(3, s.records.buffer, s.records.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(4, s.keys[0].buffer, s.keys[0].size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(5, hides ? pyramid_.buffer() : s.sums.buffer, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(device_->device(), set);

    // After the last draw of them, and whatever wrote a bound buffer.
    VkCommandBuffer cmd = frame.cmd;
    render::cmdMemoryBarrier(cmd,
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, projectPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, projectLayout_, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(cmd, (count + 255) / 256, 1, 1);
    computeBarrier(cmd);
    sort(cmd, s, count);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);

    s.whole = !hides;
    s.source = node.sourceGeneration();
    s.writes = writes;
    s.ready = true;
}

// keys[0] into values[0] (kPasses is even), the far first: the places of the splats whose key
// is not CULLED, and in args the draw of them.
void PassGaussianSplat::sort(VkCommandBuffer cmd, Splats& s, uint32_t count) {
    const uint32_t blocks = (count + kBlock - 1) / kBlock;
    const uint32_t chunks = (blocks * kDigits + kChunk - 1) / kChunk;
    for (uint32_t pass = 0; pass < kPasses; ++pass) {
        const uint32_t from = pass & 1, to = from ^ 1;
        VkDescriptorSet set = device_->frameSet(sortSetLayout_);
        if (!set) return;
        SceneVkDescriptorWriter w;
        const SceneVkBuffer* const bound[7] = {&s.keys[from], &s.values[from], &s.keys[to], &s.values[to],
                                               &s.counts, &s.sums, &s.args};
        for (uint32_t i = 0; i < 7; ++i)
            w.writeBuffer(i, bound[i]->buffer, bound[i]->size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.updateSet(device_->device(), set);
        const SortPush push{pass == 0 ? count : 0, pass * kDigitBits};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortLayout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, sortLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        const auto run = [&](int stage, uint32_t groups, VkDeviceSize args) {
            bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortPipes_[stage]);
            if (pass == 0 || args == kArgsBytes) vkCmdDispatch(cmd, groups, 1, 1);
            else vkCmdDispatchIndirect(cmd, s.args.buffer, args);
            computeBarrier(cmd);
        };
        run(0, blocks, kBlocksArgs);
        run(1, chunks, kChunksArgs);
        run(2, 1, kArgsBytes);
        run(3, chunks, kChunksArgs);
        run(4, blocks, kBlocksArgs);
    }
}

bool PassGaussianSplat::ensureAccum(uint32_t width, uint32_t height) {
    if (!accumSupported_ || width == 0 || height == 0) return false;
    if (accum_.isValid() && accum_.width == width && accum_.height == height) return true;
    if (accum_.isValid()) allocator_->destroyImage(accum_);
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    return allocator_->createImage(width, height, VK_FORMAT_R32G32B32A32_SFLOAT, usage,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, accum_, VK_SAMPLE_COUNT_1_BIT);
}

void PassGaussianSplat::drawSplats(SceneFrame& frame, const TargetFormat& target) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorBufferInfo ubo{};
    for (SceneNode* node : frame.lists.nodes) {
        const GaussianSplatNode* splat = blended(*device_, node);
        if (!splat) continue;
        if (frame.renderer.cameraCulled(node)) {
            frame.stats.splatCulled++;
            continue;
        }
        frame.stats.splatDrawn++;
        const auto it = splats_.find(node->id());
        if (it == splats_.end() || !it->second.ready || drawnSplats(*splat, kMaxSplats) == 0) continue;
        const Splats& s = it->second;
        if (!pipeline) {
            pipeline = pipelines_.get(0, target, [&] {
                VkPipelineColorBlendAttachmentState blend{};
                blend.blendEnable = VK_TRUE;
                blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                blend.colorBlendOp = VK_BLEND_OP_ADD;
                blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                blend.alphaBlendOp = VK_BLEND_OP_ADD;
                blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                       VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
                SceneVkPipelineBuilder b;
                b.setLabel("gaussian splat")
                 .setShaderStages(vs_, fs_, "gaussian_splat_vert", "gaussian_splat_frag")
                 .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP)
                 .setPolygonMode(VK_POLYGON_MODE_FILL)
                 .setCullMode(VK_CULL_MODE_NONE)
                 .setTarget(target)
                 .setColorBlendAttachment(0, blend)
                 .enableDepthTest(/*depthWrite=*/false, depth::compareCloser());
                return b.build(device_->device(), layout_);
            });
            if (!pipeline) return;
            // The jitter moves the picture by the same share of it at any depth.
            const float jitter[4] = {2.0f * frame.view.jitter[0] / static_cast<float>(frame.view.width),
                                     2.0f * frame.view.jitter[1] / static_cast<float>(frame.view.height), 0.0f, 0.0f};
            ubo = device_->frameUniform(jitter, sizeof(jitter));
            if (!ubo.buffer) return;
            bindScenePipeline(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        }
        VkDescriptorSet set = device_->frameSet(setLayout_);
        if (!set) return;
        SceneVkDescriptorWriter w;
        w.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
        w.writeBuffer(1, s.records.buffer, s.records.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(2, s.values[0].buffer, s.values[0].size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.updateSet(device_->device(), set);
        vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
        vkCmdDrawIndirect(frame.cmd, s.args.buffer, kDrawArgs, 1, 0);
        frame.drewContent = true;
    }
}

void PassGaussianSplat::accumulate(SceneFrame& frame) {
    accumReady_ = false;
    const uint32_t w = frame.view.width;
    const uint32_t h = frame.view.height;
    if (!ensureAccum(w, h)) return;

    SceneVkImage& depthImg = frame.gpu.targets.depth;
    if (depthImg.currentLayout != VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL) {
        VkImageMemoryBarrier2 db{};
        db.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        db.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        db.srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        db.dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        db.dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        db.oldLayout = depthImg.currentLayout;
        db.newLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
        db.image = depthImg.image;
        db.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &db;
        vkCmdPipelineBarrier2(frame.cmd, &dep);
        depthImg.currentLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    }
    {
        VkImageMemoryBarrier2 cb{};
        cb.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        cb.srcStageMask = (accum_.currentLayout == VK_IMAGE_LAYOUT_UNDEFINED)
                              ? VK_PIPELINE_STAGE_2_NONE
                              : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        cb.srcAccessMask = (accum_.currentLayout == VK_IMAGE_LAYOUT_UNDEFINED)
                               ? VK_ACCESS_2_NONE
                               : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        cb.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        cb.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
        cb.oldLayout = accum_.currentLayout;
        cb.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        cb.image = accum_.image;
        cb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &cb;
        vkCmdPipelineBarrier2(frame.cmd, &dep);
        accum_.currentLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    VkRenderingAttachmentInfo colorAtt{};
    colorAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAtt.imageView = accum_.view;
    colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAtt.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};

    VkRenderingAttachmentInfo depthAtt{};
    depthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAtt.imageView = depthImg.view;
    depthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_NONE;

    VkRenderingInfo ri{};
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea = {{0, 0}, {w, h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &colorAtt;
    ri.pDepthAttachment = &depthAtt;

    vkCmdBeginRendering(frame.cmd, &ri);
    VkViewport vp{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {w, h}};
    vkCmdSetViewport(frame.cmd, 0, 1, &vp);
    vkCmdSetScissor(frame.cmd, 0, 1, &sc);

    TargetFormat accumFmt = TargetFormat::colorOnly(VK_FORMAT_R32G32B32A32_SFLOAT, VK_SAMPLE_COUNT_1_BIT);
    accumFmt.depth = depthImg.format;
    drawSplats(frame, accumFmt);
    vkCmdEndRendering(frame.cmd);

    VkImageMemoryBarrier2 done{};
    done.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    done.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    done.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    done.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    done.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    done.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    done.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    done.image = accum_.image;
    done.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &done;
    vkCmdPipelineBarrier2(frame.cmd, &dep);
    accum_.currentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    accumReady_ = true;
}

bool PassGaussianSplatSort::active(const SceneFrame& frame) const { return splats_.active(frame); }

void PassGaussianSplatSort::declare(const SceneFrame& frame, PassIO& io) const {
    // Always synchronize depth before PassGaussianSplatSort: both the optional
    // depth pyramid and the FP32 splat accumulation pass read targets.depth.
    io.sample(frame.gpu.targets.depth);
}

void PassGaussianSplatSort::record(SceneFrame& frame) {
    if (!splats_.isSetupDone()) {
        if (!splats_.setup(frame.gpu)) return;
        splats_.markSetupDone(true);
    }
    splats_.prepare(frame);
    splats_.accumulate(frame);
}

void PassGaussianSplat::record(SceneFrame& frame) {
    if (!accumReady_) {
        drawSplats(frame, frame.hdrTarget);
        return;
    }
    VkPipeline pipeline = pipelines_.get(1, frame.hdrTarget, [&] {
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        SceneVkPipelineBuilder b;
        b.setLabel("gaussian splat composite")
         .setShaderStages(compVs_, compFs_, "gaussian_splat_comp_vert", "gaussian_splat_comp_frag")
         .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
         .setPolygonMode(VK_POLYGON_MODE_FILL)
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(frame.hdrTarget)
         .disableBlending(frame.hdrTarget.colorCount)
         .setColorBlendAttachment(0, blend)
         .disableDepthTest();
        return b.build(device_->device(), compLayout_);
    });
    if (!pipeline) return;
    VkDescriptorSet set = device_->frameSet(compSetLayout_);
    if (!set) return;
    SceneVkDescriptorWriter w;
    w.writeImage(0, accum_.view, frame.gpu.defaults.nearestSampler);
    w.updateSet(device_->device(), set);
    bindScenePipeline(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compLayout_, 0, 1, &set, 0, nullptr);
    vkCmdDraw(frame.cmd, 3, 1, 0, 0);
    frame.drewContent = true;
}

}  // namespace bro::scene::vk
