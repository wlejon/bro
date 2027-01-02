#include "scene/vulkan/draw/pass_opaque_splat.h"

#include "render/vulkan_util.h"
#include "scene/scene_graph.h"
#include "scene/vulkan/draw/kernel_pipeline.h"
#include "scene/vulkan/draw/splat_pass_util.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_vk_depth.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "util/log.h"
#include "opaque_splat.bk.src.h"
#include "opaque_splat_raster.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {
constexpr uint32_t kMaxSplats = 1u << 28;
constexpr uint32_t kRowGroups = 65535;   // the most a dispatch has along one axis
constexpr uint32_t kGroup = GaussianSplatNode::kChunkSplats;
constexpr VkBufferUsageFlags kUploaded = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
}  // namespace

bool PassOpaqueSplat::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    allocator_ = &gpu.allocator;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder raster;
    raster.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    for (uint32_t i = 1; i <= 5; ++i)
        raster.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    rasterSetLayout_ = raster.build(dev);
    if (!rasterSetLayout_) return false;
    rasterLayout_ = kernelPipelineLayout(dev, {rasterSetLayout_});
    if (!rasterLayout_) return false;
    rasterPipe_ = kernelComputePipeline(dev, rasterLayout_, "draw/opaque_splat_raster.bk", kBkOpaqueSplatRasterSrc,
                                        "opaque_splat_raster");
    if (!rasterPipe_) return false;

    const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    SceneVkDescriptorLayoutBuilder draw;
    draw.addBinding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both);
    for (uint32_t i = 1; i <= 3; ++i) draw.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, both);
    setLayout_ = draw.build(dev);
    if (!setLayout_) return false;
    layout_ = kernelPipelineLayout(dev, {gpu.defaults.cameraLayout, gpu.defaults.lightingLayout, setLayout_});
    const auto stage = [&](const char* entry) {
        return createKernelStageModule(dev, "draw/opaque_splat.bk", kBkOpaqueSplatSrc, entry);
    };
    vs_ = stage("opaque_splat_vert");
    fs_ = stage("opaque_splat_frag");
    wideVs_ = stage("opaque_splat_wide_vert");
    wideFs_ = stage("opaque_splat_wide_frag");
    return layout_ && vs_ && fs_ && wideVs_ && wideFs_;
}

void PassOpaqueSplat::destroy(Splats& s) {
    for (SceneVkBuffer* b : {&s.rows, &s.chunks, &s.wide, &s.wideArgs}) allocator_->destroyBuffer(*b);
    s = {};
}

void PassOpaqueSplat::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    pipelines_.destroy(gpu.device);
    motion_.cleanup(gpu);
    for (auto& [id, s] : splats_) destroy(s);
    splats_.clear();
    draws_.clear();
    gpu.allocator.destroyBuffer(seen_);
    VkPipeline oldPipe = rasterPipe_;
    rasterPipe_ = VK_NULL_HANDLE;
    std::vector<VkPipelineLayout> layouts;
    for (VkPipelineLayout* l : {&layout_, &rasterLayout_}) {
        if (*l) layouts.push_back(*l);
        *l = VK_NULL_HANDLE;
    }
    std::vector<VkDescriptorSetLayout> setLayouts;
    for (VkDescriptorSetLayout* l : {&setLayout_, &rasterSetLayout_}) {
        if (*l) setLayouts.push_back(*l);
        *l = VK_NULL_HANDLE;
    }
    if (oldPipe || !layouts.empty() || !setLayouts.empty()) {
        gpu.device.defer([dev, oldPipe, layouts = std::move(layouts), setLayouts = std::move(setLayouts)] {
            if (oldPipe) destroyScenePipeline(dev, oldPipe, nullptr);
            for (VkPipelineLayout l : layouts) vkDestroyPipelineLayout(dev, l, nullptr);
            for (VkDescriptorSetLayout l : setLayouts) vkDestroyDescriptorSetLayout(dev, l, nullptr);
        });
    }
    for (VkShaderModule* m : {&vs_, &fs_, &wideVs_, &wideFs_}) {
        SceneVkShaderModule::destroy(dev, *m);
        *m = VK_NULL_HANDLE;
    }
}

void PassOpaqueSplat::releaseNodes(SceneGpu&, std::span<const uint32_t> ids) {
    for (uint32_t id : ids) {
        auto it = splats_.find(id);
        if (it == splats_.end()) continue;
        destroy(it->second);
        splats_.erase(it);
    }
}

bool PassOpaqueSplat::active(const SceneFrame& frame) const {
    for (SceneNode* n : frame.lists.nodes) {
        if (n->type() != SceneNode::Type::GaussianSplat) continue;
        const auto& node = static_cast<const GaussianSplatNode&>(*n);
        if (node.splatCount() > 0 && drawnOpaque(frame.gpu.device, node)) return true;
    }
    return false;
}

void PassOpaqueSplat::declare(const SceneFrame&, PassIO& io) const {
    io.hdr({.gbuffer = true});
}

bool PassOpaqueSplat::uploadCloud(Splats& s, const GaussianSplatNode& node) {
    if (s.uploaded == node.sourceGeneration()) return true;
    allocator_->destroyBuffer(s.rows);
    allocator_->destroyBuffer(s.chunks);
    s.uploaded = 0;
    const GaussianSplatNode::Solid solid = node.solid();
    s.count = static_cast<uint32_t>(std::min<size_t>(solid.count(), kMaxSplats));
    const auto put = [&](SceneVkBuffer& to, const std::vector<float>& from) {
        const VkDeviceSize bytes = from.size() * sizeof(float);
        return allocator_->createBuffer(bytes, kUploaded, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, to) &&
               allocator_->stageAndUploadBuffer(to.buffer, from.data(), bytes);
    };
    if (s.count > 0 && (!put(s.rows, solid.rows) || !put(s.chunks, solid.chunks))) return false;
    s.uploaded = node.sourceGeneration();
    return true;
}

bool PassOpaqueSplat::reserveWide(Splats& s, uint32_t count) {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * sizeof(uint32_t);
    if (s.wide.size < bytes) {
        allocator_->destroyBuffer(s.wide);
        if (!allocator_->createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                      s.wide))
            return false;
    }
    return s.wideArgs.isValid() ||
           allocator_->createBuffer(sizeof(VkDrawIndirectCommand), kUploaded | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, s.wideArgs);
}

void PassOpaqueSplat::raster(SceneFrame& frame) {
    draws_.clear();
    const SceneView& view = frame.view;
    if (!rasterPipe_ || view.width == 0 || view.height == 0) return;

    uint32_t numbered = 0;   // of the splats of the nodes before
    for (SceneNode* n : frame.lists.nodes) {
        if (n->type() != SceneNode::Type::GaussianSplat) continue;
        const auto& node = static_cast<const GaussianSplatNode&>(*n);
        if (!drawnOpaque(*device_, node) || frame.renderer.cameraCulled(n)) continue;
        Splats& s = splats_[node.id()];
        const auto& bound = node.externalSplatBuffer();
        uint32_t count = 0;
        if (bound) {
            allocator_->destroyBuffer(s.rows);
            allocator_->destroyBuffer(s.chunks);
            s.uploaded = 0;
            count = drawnSplats(node, kMaxSplats);
        } else if (uploadCloud(s, node)) {
            count = s.count;
        }
        if (count == 0 || count > UINT32_MAX - 1 - numbered || !reserveWide(s, count)) continue;

        const bromath::Mat4& world = node.worldMatrix();
        const bromath::Mat4 model = view.relative(world);
        bromath::Mat4 then{};   // identity
        if (motion_.note(frame, node.id(), world, nullptr, 0, then_)) {
            bromath::Mat4 was{};
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c) was.at(r, c) = then_[static_cast<size_t>(r * 4 + c)];
            then = bromath::mmul(was, bromath::minverse(model));
        }
        Drawn d{};
        std::memcpy(d.model, model.data, sizeof(d.model));
        std::memcpy(d.view, view.relView.data, sizeof(d.view));
        std::memcpy(d.proj, view.proj.data, sizeof(d.proj));
        std::memcpy(d.then, then.data, sizeof(d.then));
        d.size[0] = view.width;
        d.size[1] = view.height;
        d.size[2] = count;
        d.size[3] = numbered;
        d.a[0] = bound ? 0 : 1;
        d.a[1] = view.perspective ? 1 : 0;
        d.a[2] = kRowGroups;
        d.a[3] = node.opaque()->oriented ? 1 : 0;
        d.b[0] = node.opaque()->roughness;
        d.b[1] = node.opaque()->metallic;
        for (int c = 0; c < 3; ++c)
            d.b[2] = std::max(d.b[2], std::hypot(world.at(0, c), world.at(1, c), world.at(2, c)));
        d.b[3] = frame.ssr ? 1.0f : 0.0f;
        const VkDescriptorBufferInfo ubo = device_->frameUniform(&d, sizeof(d));
        if (!ubo.buffer) continue;
        draws_.push_back({&s, bound ? bound->buffer() : s.rows.buffer, count, ubo});
        numbered += count;
    }
    if (draws_.empty()) return;

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(view.width) * view.height * sizeof(uint64_t);
    if (seen_.size != bytes) {
        allocator_->destroyBuffer(seen_);
        if (!allocator_->createBuffer(bytes, kUploaded, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, seen_)) {
            draws_.clear();
            return;
        }
    }

    // After the last render's draws, and whatever wrote a bound buffer.
    VkCommandBuffer cmd = frame.cmd;
    render::cmdMemoryBarrier(cmd,
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                 VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdFillBuffer(cmd, seen_.buffer, 0, VK_WHOLE_SIZE, 0);
    const VkDrawIndirectCommand none{4, 0, 0, 0};
    for (const Draw& d : draws_) vkCmdUpdateBuffer(cmd, d.splats->wideArgs.buffer, 0, sizeof(none), &none);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

    // An atomic max comes out the same in any order: no barriers between nodes.
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rasterPipe_);
    for (const Draw& d : draws_) {
        VkDescriptorSet set = device_->frameSet(rasterSetLayout_);
        if (!set) break;
        const SceneVkBuffer& chunks = d.splats->chunks.isValid() ? d.splats->chunks : d.splats->wide;   // (unread)
        SceneVkDescriptorWriter w;
        w.writeBuffer(0, d.ubo.buffer, d.ubo.range, d.ubo.offset);
        w.writeBuffer(1, d.rows, d.count * kSplatRowBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(2, chunks.buffer, chunks.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(3, seen_.buffer, seen_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(4, d.splats->wide.buffer, d.splats->wide.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(5, d.splats->wideArgs.buffer, d.splats->wideArgs.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.updateSet(device_->device(), set);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rasterLayout_, 0, 1, &set, 0, nullptr);
        const uint32_t groups = (d.count + kGroup - 1) / kGroup;
        vkCmdDispatch(cmd, std::min(groups, kRowGroups), (groups + kRowGroups - 1) / kRowGroups, 1);
    }
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                 VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
}

void PassOpaqueSplatRaster::record(SceneFrame& frame) {
    if (!splats_.isSetupDone()) {
        if (splats_.isSetupFailed()) return;
        if (!splats_.setup(frame.gpu)) {
            LOG_ERROR("PassOpaqueSplat: setup failed");
            splats_.markSetupFailed();
            return;
        }
        splats_.markSetupDone(true);
    }
    splats_.raster(frame);
}

void PassOpaqueSplat::record(SceneFrame& frame) {
    for (SceneNode* n : frame.lists.nodes) {
        if (n->type() != SceneNode::Type::GaussianSplat ||
            !drawnOpaque(*device_, static_cast<const GaussianSplatNode&>(*n)))
            continue;
        if (frame.renderer.cameraCulled(n)) frame.stats.splatCulled++;
        else frame.stats.splatDrawn++;
    }
    if (draws_.empty()) return;

    const auto pipeline = [&](int kind, VkShaderModule vs, VkShaderModule fs, const char* vert, const char* frag,
                              VkPrimitiveTopology topology) {
        return pipelines_.get(kind, frame.hdrTarget, [&] {
            SceneVkPipelineBuilder b;
            b.setLabel("opaque splat")
             .setShaderStages(vs, fs, vert, frag)
             .setInputTopology(topology)
             .setPolygonMode(VK_POLYGON_MODE_FILL)
             .setCullMode(VK_CULL_MODE_NONE)
             .setTarget(frame.hdrTarget)
             .disableBlending(frame.hdrTarget.colorCount)
             .enableDepthTest(true, depth::compareCloser());
            return b.build(device_->device(), layout_);
        });
    };
    const VkPipeline seen = pipeline(0, vs_, fs_, "opaque_splat_vert", "opaque_splat_frag",
                                     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    const VkPipeline wide = pipeline(1, wideVs_, wideFs_, "opaque_splat_wide_vert", "opaque_splat_wide_frag",
                                     VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
    if (!seen || !wide) return;

    VkCommandBuffer cmd = frame.cmd;
    const VkDescriptorSet frameSets[2] = {frame.cameraSet, frame.lightingSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, frameSets, 0, nullptr);
    for (const Draw& d : draws_) {
        VkDescriptorSet set = device_->frameSet(setLayout_);
        if (!set) return;
        SceneVkDescriptorWriter w;
        w.writeBuffer(0, d.ubo.buffer, d.ubo.range, d.ubo.offset);
        w.writeBuffer(1, d.rows, d.count * kSplatRowBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(2, seen_.buffer, seen_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(3, d.splats->wide.buffer, d.splats->wide.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.updateSet(device_->device(), set);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &set, 0, nullptr);
        bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, seen);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wide);
        vkCmdDrawIndirect(cmd, d.splats->wideArgs.buffer, 0, 1, 0);
        frame.drewContent = true;
    }
}

}  // namespace bro::scene::vk
