#include "scene/vulkan/draw/pass_gaussian_splat.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/nodes/gaussian_splat_node.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_pipeline_cache.h"
#include "render/vulkan_util.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_depth.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "gaussian_splat.bk.src.h"
#include "gaussian_splat_sort.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace bro::scene::vk {

namespace {
constexpr uint32_t kInstanceFloats = 14;   // centre 3, scale 3, quaternion 4, colour 4
constexpr uint32_t kExternalFloats = 16;   // (N, 16) shared GPU splat tensor row

uint32_t nextPow2AtLeast2(uint32_t n) {
    uint32_t p = 2u;
    while (p < n && p < (1u << 26u)) p <<= 1u;
    return p;
}

void deferSplatBuf(SceneVkDevice& dev, SceneVkAllocator& alloc, SceneVkBuffer& buf) {
    if (!buf.isValid()) return;
    SceneVkBuffer old = buf;
    buf = {};
    SceneVkAllocator* a = &alloc;
    dev.defer([a, old]() mutable { a->destroyBuffer(old); });
}

VkPipeline makeSortComputePipe(VkDevice dev, VkPipelineLayout pipeLayout, const char* entry) {
    VkShaderModule mod = createKernelStageModule(dev, "draw/gaussian_splat_sort.bk", kBkGaussianSplatSortSrc, entry);
    if (!mod) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = mod;
    stage.pName = entry;
    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage = stage;
    ci.layout = pipeLayout;
    VkPipeline pipe = VK_NULL_HANDLE;
    vkCreateComputePipelines(dev, render::VulkanPipelineCache::forDevice(dev), 1, &ci, nullptr, &pipe);
    SceneVkShaderModule::destroy(dev, mod);
    return pipe;
}
}

bool PassGaussianSplat::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    allocator_ = &gpu.allocator;
    VkDevice dev = gpu.device.device();

    static const float quad[8] = {-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};
    if (!gpu.allocator.createVertexBuffer(sizeof(quad), quad, quad_)) return false;

    SceneVkDescriptorLayoutBuilder sets;
    sets.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    setLayout_ = sets.build(dev);
    if (!setLayout_) return false;
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 1;
    info.pSetLayouts = &setLayout_;
    if (vkCreatePipelineLayout(dev, &info, nullptr, &layout_) != VK_SUCCESS) return false;

    vs_ = createKernelStageModule(dev, "draw/gaussian_splat.bk", kBkGaussianSplatSrc, "gaussian_splat_vert");
    fs_ = createKernelStageModule(dev, "draw/gaussian_splat.bk", kBkGaussianSplatSrc, "gaussian_splat_frag");
    if (!vs_ || !fs_) return false;

    SceneVkDescriptorLayoutBuilder sb;
    sb.addBinding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // src_splats
    sb.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // sort_keys
    sb.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // sort_indices
    sb.addBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // dst_instances
    sortSetLayout_ = sb.build(dev);
    if (!sortSetLayout_) return false;

    VkPushConstantRange spush{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SortPush)};
    VkPipelineLayoutCreateInfo sli{};
    sli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    sli.setLayoutCount = 1;
    sli.pSetLayouts = &sortSetLayout_;
    sli.pushConstantRangeCount = 1;
    sli.pPushConstantRanges = &spush;
    if (vkCreatePipelineLayout(dev, &sli, nullptr, &sortPipeLayout_) != VK_SUCCESS) return false;

    sortInitPipe_ = makeSortComputePipe(dev, sortPipeLayout_, "splat_init_keys");
    sortStepPipe_ = makeSortComputePipe(dev, sortPipeLayout_, "splat_bitonic_step");
    sortScatterPipe_ = makeSortComputePipe(dev, sortPipeLayout_, "splat_scatter_sorted");
    return sortInitPipe_ && sortStepPipe_ && sortScatterPipe_;
}

void PassGaussianSplat::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    pipelines_.destroy(gpu.device);
    for (auto& [id, inst] : instances_) {
        gpu.allocator.destroyBuffer(inst.buffer);
        gpu.allocator.destroyBuffer(inst.keyBuf);
        gpu.allocator.destroyBuffer(inst.idxBuf);
    }
    instances_.clear();
    gpu.allocator.destroyBuffer(quad_);
    if (sortInitPipe_) vkDestroyPipeline(dev, sortInitPipe_, nullptr);
    if (sortStepPipe_) vkDestroyPipeline(dev, sortStepPipe_, nullptr);
    if (sortScatterPipe_) vkDestroyPipeline(dev, sortScatterPipe_, nullptr);
    sortInitPipe_ = sortStepPipe_ = sortScatterPipe_ = VK_NULL_HANDLE;
    if (sortPipeLayout_) vkDestroyPipelineLayout(dev, sortPipeLayout_, nullptr);
    if (sortSetLayout_) vkDestroyDescriptorSetLayout(dev, sortSetLayout_, nullptr);
    sortPipeLayout_ = VK_NULL_HANDLE;
    sortSetLayout_ = VK_NULL_HANDLE;
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, fs_);
    vs_ = fs_ = VK_NULL_HANDLE;
    if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
}

void PassGaussianSplat::releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) {
    for (uint32_t id : ids) {
        auto it = instances_.find(id);
        if (it == instances_.end()) continue;
        gpu.allocator.destroyBuffer(it->second.buffer);
        gpu.allocator.destroyBuffer(it->second.keyBuf);
        gpu.allocator.destroyBuffer(it->second.idxBuf);
        instances_.erase(it);
    }
}

bool PassGaussianSplat::active(const SceneFrame& frame) const {
    for (SceneNode* n : frame.lists.nodes) {
        if (n->type() == SceneNode::Type::GaussianSplat &&
            static_cast<const GaussianSplatNode*>(n)->splatCount() > 0) {
            return true;
        }
    }
    return false;
}

void PassGaussianSplat::declare(const SceneFrame&, PassIO& io) const {
    io.hdr();
}

void PassGaussianSplat::record(SceneFrame& frame) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    for (SceneNode* node : frame.lists.nodes) {
        if (node->type() != SceneNode::Type::GaussianSplat) continue;
        if (frame.renderer.cameraCulled(node)) {
            frame.stats.splatCulled++;
            continue;
        }
        frame.stats.splatDrawn++;
        auto& splat = static_cast<GaussianSplatNode&>(*node);
        if (splat.splatCount() == 0) continue;
        if (!pipeline) {
            pipeline = pipelines_.get(0, frame.hdrTarget, [&] {
                const std::vector<VkVertexInputBindingDescription> bindings = {
                    {0, sizeof(float) * 2, VK_VERTEX_INPUT_RATE_VERTEX},
                    {1, sizeof(float) * kInstanceFloats, VK_VERTEX_INPUT_RATE_INSTANCE},
                };
                const std::vector<VkVertexInputAttributeDescription> attributes = {
                    {0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
                    {1, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
                    {2, 1, VK_FORMAT_R32G32B32_SFLOAT, sizeof(float) * 3},
                    {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, sizeof(float) * 6},
                    {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, sizeof(float) * 10},
                };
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
                 .setVertexInput(bindings, attributes)
                 .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP)
                 .setPolygonMode(VK_POLYGON_MODE_FILL)
                 .setCullMode(VK_CULL_MODE_NONE)
                 .setTarget(frame.hdrTarget)
                 .setColorBlendAttachment(0, blend)
                 .enableDepthTest(/*depthWrite=*/false, depth::compareCloser());
                return b.build(device_->device(), layout_);
            });
            if (!pipeline) return;
        }
        drawNode(frame, pipeline, splat);
    }
}

void PassGaussianSplat::recordGpuSorts(SceneFrame& frame) {
    if (!sortInitPipe_ || !sortStepPipe_ || !sortScatterPipe_) return;
    const SceneView& view = frame.view;
    if (view.width == 0 || view.height == 0) return;

    VkCommandBuffer cmd = frame.cmd;
    for (SceneNode* node : frame.lists.nodes) {
        if (node->type() != SceneNode::Type::GaussianSplat) continue;
        if (frame.renderer.cameraCulled(node)) continue;
        auto& splat = static_cast<GaussianSplatNode&>(*node);
        const auto& extBuf = splat.externalSplatBuffer();
        const uint32_t count = static_cast<uint32_t>(splat.externalSplatCount());
        if (!extBuf || extBuf->buffer() == VK_NULL_HANDLE || count == 0u) continue;
        if (extBuf->size() < static_cast<VkDeviceSize>(count) * kExternalFloats * sizeof(float)) continue;

        const uint32_t padded = nextPow2AtLeast2(count);
        const size_t instBytes = static_cast<size_t>(count) * kInstanceFloats * sizeof(float);
        Instances& inst = instances_[splat.id()];
        if (!inst.buffer.buffer || inst.capacity < instBytes) {
            deferSplatBuf(*device_, *allocator_, inst.buffer);
            inst.capacity = std::max<size_t>(instBytes * 2u, 256u);
            if (!allocator_->createBuffer(
                    inst.capacity,
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, inst.buffer)) {
                inst.capacity = 0;
                continue;
            }
        }
        if (!inst.keyBuf.buffer || !inst.idxBuf.buffer || inst.sortCap < padded) {
            deferSplatBuf(*device_, *allocator_, inst.keyBuf);
            deferSplatBuf(*device_, *allocator_, inst.idxBuf);
            inst.sortCap = padded;
            const VkDeviceSize sBytes = static_cast<VkDeviceSize>(padded) * sizeof(uint32_t);
            if (!allocator_->createBuffer(sBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, inst.keyBuf) ||
                !allocator_->createBuffer(sBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, inst.idxBuf)) {
                deferSplatBuf(*device_, *allocator_, inst.keyBuf);
                deferSplatBuf(*device_, *allocator_, inst.idxBuf);
                inst.sortCap = 0;
                continue;
            }
        }

        // Make preceding bro.kernel / brotensor writes to the external buffer visible.
        render::cmdBufferBarrier(cmd, extBuf->buffer(), 0, extBuf->size(),
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

        VkDescriptorSet set = device_->frameSet(sortSetLayout_);
        if (set == VK_NULL_HANDLE) continue;
        SceneVkDescriptorWriter writer;
        writer.writeBuffer(0, extBuf->buffer(), extBuf->size(), 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writer.writeBuffer(1, inst.keyBuf.buffer, inst.keyBuf.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writer.writeBuffer(2, inst.idxBuf.buffer, inst.idxBuf.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writer.writeBuffer(3, inst.buffer.buffer, inst.buffer.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        writer.updateSet(device_->device(), set);

        const bromath::Mat4& model = splat.worldMatrix();
        const float* view16 = view.view.data;
        const float vz[3] = {view16[2], view16[6], view16[10]};
        SortPush push{};
        push.count = count;
        push.paddedCount = padded;
        for (int j = 0; j < 3; ++j) {
            push.axis[j] = model.at(0, j) * vz[0] + model.at(1, j) * vz[1] + model.at(2, j) * vz[2];
        }
        push.axis[3] = view16[14] + (vz[0] * model.at(0, 3) + vz[1] * model.at(1, 3) + vz[2] * model.at(2, 3));

        const uint32_t padGroups = (padded + 255u) / 256u;
        const uint32_t cntGroups = (count + 255u) / 256u;
        auto computeBarrier = [&]() {
            render::cmdMemoryBarrier(cmd,
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        };

        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortPipeLayout_, 0, 1, &set, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortInitPipe_);
        vkCmdPushConstants(cmd, sortPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, padGroups, 1, 1);
        computeBarrier();

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortStepPipe_);
        for (uint32_t k = 2u; k <= padded; k <<= 1u) {
            for (uint32_t j = k >> 1u; j > 0u; j >>= 1u) {
                push.j = j;
                push.k = k;
                vkCmdPushConstants(cmd, sortPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
                vkCmdDispatch(cmd, padGroups, 1, 1);
                computeBarrier();
            }
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortScatterPipe_);
        vkCmdPushConstants(cmd, sortPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, cntGroups, 1, 1);

        render::cmdBufferBarrier(cmd, inst.buffer.buffer, 0, instBytes,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT);
    }
}

bool PassGaussianSplatSort::active(const SceneFrame& frame) const {
    for (SceneNode* n : frame.lists.nodes) {
        if (n->type() == SceneNode::Type::GaussianSplat && !frame.renderer.cameraCulled(n)) {
            const auto* gs = static_cast<const GaussianSplatNode*>(n);
            if (gs->externalSplatBuffer() && gs->externalSplatCount() > 0) return true;
        }
    }
    return false;
}

void PassGaussianSplatSort::record(SceneFrame& frame) {
    if (!splats_.isSetupDone()) {
        if (!splats_.setup(frame.gpu)) return;
        splats_.markSetupDone(true);
    }
    splats_.recordGpuSorts(frame);
}

void PassGaussianSplat::drawNode(SceneFrame& frame, VkPipeline pipeline, GaussianSplatNode& node) {
    const SceneView& view = frame.view;
    if (view.width == 0 || view.height == 0) return;
    const bromath::Mat4& model = node.worldMatrix();
    Instances& inst = instances_[node.id()];

    if (node.externalSplatBuffer()) {
        if (!inst.buffer.buffer || node.externalSplatCount() == 0) return;
    } else {
        const float eye[3] = {view.eye.x, view.eye.y, view.eye.z};
        const bool resorted = node.needsResort(view.view.data, eye, model);
        if (resorted) node.resort(view.view.data, eye, model);
        const auto& data = node.instanceData();
        if (data.empty()) return;

        const size_t bytes = data.size() * sizeof(float);
        bool upload = resorted;
        if (!inst.buffer.buffer || inst.capacity < bytes) {
            deferSplatBuf(*device_, *allocator_, inst.buffer);
            inst.capacity = bytes * 2;
            if (!allocator_->createBuffer(
                    inst.capacity,
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, inst.buffer)) {
                inst.capacity = 0;
                return;
            }
            upload = true;
        }
        if (upload) allocator_->stageAndUploadBuffer(inst.buffer.buffer, data.data(), bytes);
    }

    Uniforms u{};
    // Camera-relative: the eye comes off the model, so the view is rotation only.
    std::memcpy(u.model, view.relative(model).data, sizeof(u.model));
    std::memcpy(u.view, view.relView.data, sizeof(u.view));
    std::memcpy(u.proj, view.proj.data, sizeof(u.proj));
    u.focal[0] = 0.5f * static_cast<float>(view.width) * std::fabs(view.proj.data[0]);
    // Signed: Vulkan's clip y points down (proj[5] < 0), so the footprint's
    // pixel offsets, projected through the same focal lengths, must too, or
    // every tilted splat draws mirrored about its row.
    u.focal[1] = 0.5f * static_cast<float>(view.height) * view.proj.data[5];
    u.viewport[0] = static_cast<float>(view.width);
    u.viewport[1] = static_cast<float>(view.height);
    const VkDescriptorBufferInfo ubo = device_->frameUniform(&u, sizeof(u));
    VkDescriptorSet set = device_->frameSet(setLayout_);
    if (ubo.buffer == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    writer.updateSet(device_->device(), set);

    VkCommandBuffer cmd = frame.cmd;
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    const VkBuffer buffers[2] = {quad_.buffer, inst.buffer.buffer};
    const VkDeviceSize offsets[2] = {0, 0};
    vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
    vkCmdDraw(cmd, 4, static_cast<uint32_t>(node.splatCount()), 0, 0);
    frame.drewContent = true;
}

}  // namespace bro::scene::vk
