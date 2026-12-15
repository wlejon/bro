#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/draw/scene_mesh_drawer_internal.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/depth_policy.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/scene_graph.h"
#include "scene/nodes/skinned_mesh_node.h"
#include "scene/vulkan/frame/scene_cpu_stalls.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/draw/scene_vk_custom_shader.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "volume.bk.src.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_pipeline_cache.h"
#include "util/log.h"

#include <brokernel/lowering.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

constexpr uint32_t kBonePaletteSize = 256;

using namespace mesh_drawer_detail;

}  // namespace

void SceneMeshDrawer::vertexInput(MeshKind kind, std::vector<VkVertexInputBindingDescription>& bindings,
                                  std::vector<VkVertexInputAttributeDescription>& attributes) {
    if (streamless(kind)) {
        bindings.clear();
        attributes.clear();
        return;
    }
    bindings = {{0, SceneGpuResources::kVertexStride, VK_VERTEX_INPUT_RATE_VERTEX}};
    attributes = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},       // position
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},      // normal
        {2, 0, VK_FORMAT_R32G32_SFLOAT, 24},         // uv
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},   // colour
        {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 48},   // tangent
    };
    // The vegetation record: four vec4s at locations 12-15 (common/vegetation.bk).
    const auto vegetation = [&](uint32_t binding, VkVertexInputRate rate) {
        bindings.push_back({binding, 64, rate});
        for (uint32_t i = 0; i < 4; ++i)
            attributes.push_back({12 + i, binding, VK_FORMAT_R32G32B32A32_SFLOAT, 16 * i});
    };
    if (kind == MeshKind::InstancedVegetation) {
        bindings.push_back({1, 64, VK_VERTEX_INPUT_RATE_INSTANCE});
        attributes.push_back({8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0});    // row 0
        attributes.push_back({9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16});   // row 1
        attributes.push_back({10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32});  // row 2
        attributes.push_back({11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48});  // colour
        vegetation(2, VK_VERTEX_INPUT_RATE_INSTANCE);
    } else if (kind == MeshKind::Vegetation) {
        vegetation(1, VK_VERTEX_INPUT_RATE_VERTEX);
    } else if (kind == MeshKind::Skinned) {
        bindings.push_back({1, SceneGpuResources::kSkinStride, VK_VERTEX_INPUT_RATE_VERTEX});
        attributes.push_back({5, 1, VK_FORMAT_R16G16B16A16_UINT, 0});      // joints
        attributes.push_back({6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 8});    // weights
    }
}

void SceneMeshDrawer::prewarmStages() {
    std::vector<const char*> entries(std::begin(kVsEntries), std::end(kVsEntries));
    entries.insert(entries.end(), std::begin(kVsPassthroughEntries), std::end(kVsPassthroughEntries));
    // (The G-buffer's; a lit stage compiles where it is first drawn.)
    for (const auto& f : kFsEntries)
        for (const char* e : f[1]) entries.push_back(e);
    prewarmKernelMeshStages(entries);
}

VkShaderModule SceneMeshDrawer::builtinFs(int shading, bool gbuffer, bool cuts) {
    std::lock_guard<std::mutex> lock(fsMutex_);
    VkShaderModule& m = fs_[shading][gbuffer ? 1 : 0][cuts ? 1 : 0];
    if (m) return m;
    KernelHookStage bin;
    std::string err;
    if (!compileKernelMeshStage(kFsEntries[shading][gbuffer ? 1 : 0][cuts ? 1 : 0], bin, err)) {
        LOG_ERROR("SceneMeshDrawer: %s", err.c_str());
        return VK_NULL_HANDLE;
    }
    m = SceneVkShaderModule::create(device_, bin.spirv);
    return m;
}

bool SceneMeshDrawer::setup(SceneGpu& gpu) {
    device_ = gpu.device.device();
    sceneDevice_ = &gpu.device;
    defaults_ = &gpu.defaults;
    wideLines_ = gpu.device.context().wideLines();

    const std::array<VkDescriptorSetLayout, 5> sets = {gpu.defaults.cameraLayout, gpu.defaults.lightingLayout,
                                                       gpu.defaults.materialLayout, gpu.defaults.boneLayout,
                                                       gpu.defaults.customLayout};
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(MeshPushConstants)};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = static_cast<uint32_t>(sets.size());
    info.pSetLayouts = sets.data();
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device_, &info, nullptr, &layout_) != VK_SUCCESS) {
        LOG_ERROR("SceneMeshDrawer: Failed creating the pipeline layout");
        return false;
    }
    // A volume's near pass: its grid's light and depth images in the
    // material set's place, written (draw/volume_near.bk).
    SceneVkDescriptorLayoutBuilder near;
    near.addBinding(6, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    near.addBinding(7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    nearSetLayout_ = near.build(device_);
    std::array<VkDescriptorSetLayout, 5> nearSets = sets;
    nearSets[2] = nearSetLayout_;
    info.pSetLayouts = nearSets.data();
    if (!nearSetLayout_ || vkCreatePipelineLayout(device_, &info, nullptr, &nearLayout_) != VK_SUCCESS) {
        LOG_ERROR("SceneMeshDrawer: Failed creating the volume near pass layout");
        return false;
    }

    auto compile = [&](const char* entry) {
        KernelHookStage bin;
        std::string err;
        if (!compileKernelMeshStage(entry, bin, err)) {
            LOG_ERROR("SceneMeshDrawer: %s", err.c_str());
            return static_cast<VkShaderModule>(VK_NULL_HANDLE);
        }
        return SceneVkShaderModule::create(device_, bin.spirv);
    };
    bool ok = true;
    for (int k = 0; k < kMeshKindCount; ++k) ok = (vs_[k] = compile(kVsEntries[k])) && ok;
    for (int t = 0; t < 3; ++t) ok = (vsPassthrough_[t] = compile(kVsPassthroughEntries[t])) && ok;
    for (int f = 0; f < 3; ++f)
        for (int c = 0; c < 2; ++c) ok = builtinFs(f, true, c != 0) && ok;
    vsVolume_ = createKernelStageModule(device_, "draw/volume.bk", kBkVolumeSrc, "volume_vert");
    if (!ok || !vsVolume_) {
        LOG_ERROR("SceneMeshDrawer: Failed creating the mesh shader modules");
        return false;
    }
    return true;
}

void SceneMeshDrawer::cleanup(SceneGpu& gpu) {
    motion_.cleanup(gpu);
    builtin_.destroy(gpu.device);
    for (auto& [key, prog] : custom_) {
        prog->pipelines.destroy(gpu.device);
        prog->nearPipelines.destroy(gpu.device);
        for (VkShaderModule m : {prog->vs, prog->fs, prog->fsCuts, prog->fsLayer, prog->fsLayerCuts, prog->fsNear})
            SceneVkShaderModule::destroy(device_, m);
    }
    custom_.clear();
    zeroBuffer_.reset();
    for (VkShaderModule& m : vs_) SceneVkShaderModule::destroy(device_, std::exchange(m, VK_NULL_HANDLE));
    for (VkShaderModule& m : vsPassthrough_) SceneVkShaderModule::destroy(device_, std::exchange(m, VK_NULL_HANDLE));
    for (auto& f : fs_)
        for (auto& i : f)
            for (VkShaderModule& m : i) SceneVkShaderModule::destroy(device_, std::exchange(m, VK_NULL_HANDLE));
    SceneVkShaderModule::destroy(device_, std::exchange(vsVolume_, VK_NULL_HANDLE));
    if (layout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, std::exchange(layout_, VK_NULL_HANDLE), nullptr);
    if (nearLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, std::exchange(nearLayout_, VK_NULL_HANDLE), nullptr);
    if (nearSetLayout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device_, std::exchange(nearSetLayout_, VK_NULL_HANDLE), nullptr);
}

VkDescriptorSet SceneMeshDrawer::boneSet(SceneFrame& frame, const SkinnedMeshNode& node) {
    const std::vector<float>& palette = node.skinPalette();
    motion_.note(frame, node.id(), node.worldMatrix(), palette.data(), palette.size() / 16, then_);
    const VkDescriptorBufferInfo then = frame.gpu.device.frameStorage(then_.data(), then_.size() * sizeof(float));
    std::vector<float> bones(kBonePaletteSize * 16, 0.0f);
    for (uint32_t b = 0; b < kBonePaletteSize; ++b) {
        bones[b * 16 + 0] = bones[b * 16 + 5] = bones[b * 16 + 10] = bones[b * 16 + 15] = 1.0f;
    }
    std::memcpy(bones.data(), palette.data(), std::min(palette.size(), bones.size()) * sizeof(float));
    const VkDescriptorBufferInfo ubo = frame.gpu.device.frameUniform(bones.data(), bones.size() * sizeof(float));
    VkDescriptorSet set = frame.gpu.device.frameSet(defaults_->boneLayout);
    if (!then.buffer || !ubo.buffer || !set) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    writer.writeBuffer(1, then.buffer, then.range, then.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    writer.updateSet(device_, set);
    return set;
}

VkDescriptorSet SceneMeshDrawer::movedSet(SceneFrame& frame, const MeshNode& node, VkBuffer dynamicVb,
                                          uint32_t vertexCount, bool& outVertexMoved) {
    outVertexMoved = false;
    VkBuffer prevVb = VK_NULL_HANDLE;
    VkDeviceSize vbBytes = 0;
    if (dynamicVb != VK_NULL_HANDLE && vertexCount > 0) {
        vbBytes = static_cast<VkDeviceSize>(vertexCount) * SceneGpuResources::kVertexStride;
        prevVb = motion_.noteGpuVertices(frame, node.id(), dynamicVb, vbBytes, node.worldMatrix(), then_);
        if (prevVb == VK_NULL_HANDLE) return VK_NULL_HANDLE;
        outVertexMoved = true;
    } else if (!motion_.note(frame, node.id(), node.worldMatrix(), nullptr, 0, then_)) {
        return VK_NULL_HANDLE;
    }
    const VkDescriptorBufferInfo then = frame.gpu.device.frameStorage(then_.data(), then_.size() * sizeof(float));
    VkDescriptorSet set = frame.gpu.device.frameSet(defaults_->boneLayout);
    if (!then.buffer || !set) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(1, then.buffer, then.range, then.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    if (prevVb != VK_NULL_HANDLE) {
        writer.writeBuffer(5, prevVb, vbBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    } else {
        writer.writeBuffer(5, defaults_->dummyStorage.buffer, 1024, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }
    writer.updateSet(device_, set);
    return set;
}

VkDescriptorSet SceneMeshDrawer::segmentSet(SceneFrame& frame, float (&header)[16],
                                            const std::vector<float>& records,
                                            const std::vector<float>* leafSegments,
                                            const std::vector<float>* vegetation) {
    constexpr size_t kHeader = 16;   // common/procedural.bk's header(0..3)
    const size_t leafFloats = leafSegments ? (leafSegments->size() + 3) / 4 * 4 : 0;
    // Records are whole vec4s, so the vegetation starts on one.
    const size_t recordFloats = (records.size() + 3) / 4 * 4;
    const size_t vegStart = recordFloats + leafFloats;
    const size_t vegFloats = vegetation ? vegetation->size() : 0;
    header[10] = vegetation ? static_cast<float>(vegStart / 4) : 0.0f;
    const size_t bytes = (kHeader + vegStart + vegFloats) * sizeof(float);
    const render::UploadSlice slice = frame.gpu.device.frameUpload(bytes);
    if (!slice) return VK_NULL_HANDLE;
    auto* dst = static_cast<float*>(slice.mapped);
    std::memcpy(dst, header, sizeof(header));
    std::memcpy(dst + kHeader, records.data(), records.size() * sizeof(float));
    std::fill(dst + kHeader + records.size(), dst + kHeader + recordFloats, 0.0f);
    if (leafSegments) {
        float* leaves = dst + kHeader + recordFloats;
        std::memcpy(leaves, leafSegments->data(), leafSegments->size() * sizeof(float));
        std::fill(leaves + leafSegments->size(), leaves + leafFloats, 0.0f);
    }
    if (vegetation) std::memcpy(dst + kHeader + vegStart, vegetation->data(), vegFloats * sizeof(float));
    VkDescriptorSet set = frame.gpu.device.frameSet(defaults_->boneLayout);
    if (set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(1, slice.buffer, bytes, slice.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    writer.updateSet(device_, set);
    return set;
}

uint64_t SceneMeshDrawer::zeroBufferAddress(SceneFrame& frame) {
    if (!zeroBuffer_) {
        render::VulkanCompute& compute = frame.gpu.device.context().compute();
        if (compute.available()) zeroBuffer_ = compute.createBuffer(256);
    }
    return zeroBuffer_ ? zeroBuffer_->address() : 0;
}

VkDescriptorSet SceneMeshDrawer::customSet(SceneFrame& frame, uint32_t nodeId, const CustomShaderState& cs,
                                           const CustomProgram& prog,
                                           std::vector<MeshNode::UserTexture>* textures,
                                           const std::vector<CustomShaderBuffer>& buffers) {
    // (The block and the writer are this thread's, kept: a set a mesh a
    // frame allocates nothing once they have grown.)
    thread_local std::vector<uint8_t> ubo;
    ubo.assign(prog.iface.uboSize(), 0);
    for (const CustomShaderInterface::Uniform& slot : prog.iface.uniforms()) {
        for (const auto& u : cs.uniforms) {
            if (u.name != slot.name) continue;
            u.matched = true;
            // The field's own components: a value's past them are not its.
            const int comps = std::clamp(std::min(u.comps, static_cast<int>(slot.lanes)), 1, 4);
            if (slot.offset + comps * 4 > ubo.size()) break;
            for (int c = 0; c < comps; ++c) {
                if (slot.integer) {
                    const int32_t v = static_cast<int32_t>(std::lround(u.v[c]));
                    std::memcpy(ubo.data() + slot.offset + c * 4, &v, 4);
                } else {
                    std::memcpy(ubo.data() + slot.offset + c * 4, &u.v[c], 4);
                }
            }
            break;
        }
    }
    // A uniform no program has a field for, whose name the hook's sources do
    // not mention at all, is most likely a misspelling: said once.
    for (const auto& u : cs.uniforms) {
        if (u.matched || u.warned || cs.mentions(u.name)) continue;
        u.warned = true;
        std::string fields;
        for (const CustomShaderInterface::Uniform& slot : prog.iface.uniforms()) {
            fields += (fields.empty() ? "" : ", ") + slot.name;
        }
        LOG_WARN("setShaderUniform('%s'): the hook %s has no uniform field of that name (fields: %s)",
                 u.name.c_str(), cs.moduleFile.c_str(), fields.empty() ? "none" : fields.c_str());
    }
    SceneGpuResources& res = frame.gpu.resources;
    VkImageView views[CustomShaderInterface::kMaxSamplers];
    const auto& samplers = prog.iface.samplers();
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxSamplers; ++i) {
        const bool array = i < samplers.size() && samplers[i].array;
        const bool volume = i < samplers.size() && samplers[i].volume;
        views[i] = volume ? defaults_->zeroVolume.view : array ? defaults_->zeroArray.view : defaults_->white.view;
        if (!textures || i >= samplers.size()) continue;
        for (auto& t : *textures) {
            if (t.name != samplers[i].name || (t.layers > 0 && !t.volume) != array || t.volume != volume) continue;
            if (const SceneVkImage* img = res.userTexture(nodeId, t)) views[i] = img->view;
            break;
        }
    }
    const VkDescriptorBufferInfo uboInfo = frame.gpu.device.frameUniform(ubo.data(), ubo.size());

    VkDescriptorSet set = frame.gpu.device.frameSet(defaults_->customLayout);
    if (uboInfo.buffer == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    thread_local SceneVkDescriptorWriter writer;
    writer.clear();
    writer.writeBuffer(0, uboInfo.buffer, uboInfo.range, uboInfo.offset);
    constexpr VkDescriptorType kImage = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxSamplers; ++i)
        writer.writeImage(i + 1, views[i], VK_NULL_HANDLE, kRead, kImage);
    static_assert(CustomShaderInterface::kMaxSamplers == SceneDefaults::kCustomImages);
    // A brokernel hook's storage buffers, by name; an unbound one is a byte
    // of the zero buffer, so its len() is 0.
    zeroBufferAddress(frame);
    const VkBuffer zero = zeroBuffer_ ? zeroBuffer_->buffer() : VK_NULL_HANDLE;
    constexpr VkDescriptorType kStorage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    for (uint32_t i = 0; i < CustomShaderInterface::kMaxBuffers; ++i) {
        VkBuffer buffer = zero;
        VkDeviceSize size = 1;
        for (const CustomShaderInterface::KernelBuffer& slot : prog.iface.kernelBuffers()) {
            if (slot.binding != CustomShaderInterface::kBuffersBinding + i) continue;
            for (const CustomShaderBuffer& b : buffers) {
                if (b.name != slot.name || !b.buffer || !b.buffer->buffer()) continue;
                buffer = b.buffer->buffer();
                size = b.buffer->size();
                break;
            }
        }
        if (buffer) writer.writeBuffer(CustomShaderInterface::kBuffersBinding + i, buffer, size, 0, kStorage);
    }
    if (probeActive_ && !prog.probes.empty()) {
        const VkDeviceSize probeBytes = ((4 + prog.probes.size() * 5) * sizeof(float) + 15) & ~VkDeviceSize(15);
        const VkDeviceSize align =
            frame.gpu.device.context().deviceProperties().limits.minStorageBufferOffsetAlignment;
        render::UploadSlice slice = frame.gpu.device.frameUpload(probeBytes, std::max<VkDeviceSize>(align, 16));
        if (slice) {
            std::memset(slice.mapped, 0, probeBytes);
            const int32_t tx = prog.isVolume ? (probeX_ / 2) : probeX_;
            const int32_t ty = prog.isVolume ? (probeY_ / 2) : probeY_;
            std::memcpy(static_cast<uint8_t*>(slice.mapped) + 0, &tx, 4);
            std::memcpy(static_cast<uint8_t*>(slice.mapped) + 4, &ty, 4);
            writer.writeBuffer(23, slice.buffer, probeBytes, slice.offset, kStorage);
            probeRecords_.push_back({nodeId, static_cast<const float*>(slice.mapped), prog.probes});
        }
    }
    if (profileActive_ && !prog.isVolume && !prog.fsProfile[2].empty()) {
        // The stage's slots (kMaxProfileSlots of kProfileSlotWords u32 words),
        // zeroed; its subgroups add to them.
        const VkDeviceSize bytes = brokernel::kMaxProfileSlots * brokernel::kProfileSlotWords * sizeof(uint32_t);
        const VkDeviceSize align =
            frame.gpu.device.context().deviceProperties().limits.minStorageBufferOffsetAlignment;
        render::UploadSlice slice = frame.gpu.device.frameUpload(bytes, std::max<VkDeviceSize>(align, 16));
        if (slice) {
            std::memset(slice.mapped, 0, bytes);
            writer.writeBuffer(23, slice.buffer, bytes, slice.offset, kStorage);
            profileBySet_[set] = profileRecords_.size();
            profileRecords_.push_back({nodeId, static_cast<const uint32_t*>(slice.mapped), nullptr});
        }
    }
    writer.updateSet(device_, set);
    if (textures) res.pruneUserTextures(nodeId, *textures);
    return set;
}

template <typename Node>
void SceneMeshDrawer::fillMaterial(const SceneFrame& frame, const Node& node, MeshDraw& out) {
    const float* color = node.color();
    const float* emissiveColor = node.emissiveColor();
    std::memcpy(out.push.model, frame.view.relative(node.worldMatrix()).data, sizeof(out.push.model));
    std::memcpy(out.push.baseColor, color, sizeof(out.push.baseColor));
    out.push.emissive[0] = emissiveColor[0];
    out.push.emissive[1] = emissiveColor[1];
    out.push.emissive[2] = emissiveColor[2];
    out.push.emissive[3] = node.emissive();
    out.push.pbrParams[0] = node.metallic();
    out.push.pbrParams[1] = node.roughness();
    out.push.pbrParams[2] = node.alphaCutoff();
    if constexpr (requires { node.alphaToCoverage(); }) out.coverage = node.alphaToCoverage();
    // Positive: the near clip; negative: minus the fades, the fade-in's
    // whole metres times 4096 plus where it fades out from (draw/mesh.bk).
    if (node.nearClipDist() > 0.0f) {
        out.push.extra[0] = node.nearClipDist();
    } else if (node.fadeInDist() > 0.0f) {
        const float fin = std::clamp(std::round(node.fadeInDist()), 1.0f, 4095.0f);
        const float fout = node.fadeOutDist() > 0.0f ? std::clamp(std::round(node.fadeOutDist()), 1.0f, 4095.0f) : 0.0f;
        out.push.extra[0] = -(fin * 4096.0f + fout);
    } else {
        out.push.extra[0] = -node.fadeOutDist();
    }
    out.translucent = color[3] < 1.0f;
    // Unlit meshes never cast: they draw outside the lighting a shadow
    // belongs to (a custom shader suppresses unlit, so it casts).
    out.castsShadow = node.castsShadow() && !node.effectiveUnlit();
    out.shadowOnly = node.shadowOnly();
    out.probed = node.probed();
    out.shadowRange = node.shadowRange();
    out.shadowMotion = frame.renderer.shadowMotion(node.id());
    out.depthBiasFactor = node.depthBiasFactor();
    out.depthBiasUnits = node.depthBiasUnits();
}

template <typename Node>
uint32_t SceneMeshDrawer::resolveShade(const Node& node, MeshDraw& out) {
    const ShadeMapProvider* provider = node.shadeMap();
    ShadeMapBinding binding{};
    if (!provider || !*provider || !(*provider)(binding) || !binding.pixels || binding.width <= 0 ||
        binding.height <= 0) {
        return 0;
    }
    out.shade = binding;
    return mesh_flags::kShadeMap;
}

namespace {

struct MaterialImages {
    const SceneVkImage* albedo = nullptr;
    VkImageView albedoView = VK_NULL_HANDLE;   // a linked scene's output
    VkSampler albedoSampler = VK_NULL_HANDLE;
    const SceneVkImage* normal = nullptr;
    const SceneVkImage* metallicRoughness = nullptr;
    const SceneVkImage* emissive = nullptr;
    const SceneVkImage* occlusion = nullptr;
};

template <typename Node>
MaterialImages materialImages(SceneGpuResources& res, const Node& node) {
    MaterialImages m;
    m.albedo = res.texture(node.id(), TextureSlot::BaseColor, node.baseColorTexture());
    m.normal = res.texture(node.id(), TextureSlot::Normal, node.normalTexture());
    m.metallicRoughness = res.texture(node.id(), TextureSlot::MetallicRoughness, node.metallicRoughnessTexture());
    m.emissive = res.texture(node.id(), TextureSlot::Emissive, node.emissiveTexture());
    m.occlusion = res.texture(node.id(), TextureSlot::Occlusion, node.occlusionTexture());
    return m;
}

/// The material set for `m` (null when the node has no texture at all), and
/// the flags saying which maps it carries.
VkDescriptorSet materialSet(SceneFrame& frame, const SceneDefaults& d, const MaterialImages& m, uint32_t& flags) {
    VkImageView albedoView = m.albedo ? m.albedo->view : m.albedoView;
    VkSampler albedoSampler = m.albedo ? m.albedo->sampler : m.albedoSampler;
    if (albedoView) flags |= mesh_flags::kAlbedoMap;
    if (m.normal) flags |= mesh_flags::kNormalMap;
    if (m.metallicRoughness) flags |= mesh_flags::kMetallicRoughnessMap;
    if (m.emissive) flags |= mesh_flags::kEmissiveMap;
    if (m.occlusion) flags |= mesh_flags::kOcclusionMap;
    if (!albedoView && !m.normal && !m.metallicRoughness && !m.emissive && !m.occlusion) return VK_NULL_HANDLE;

    VkDescriptorSet set = frame.gpu.device.frameSet(d.materialLayout);
    if (set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, albedoView ? albedoView : d.white.view, albedoView ? albedoSampler : d.sampler);
    writer.writeImage(1, m.normal ? m.normal->view : d.flatNormal.view, m.normal ? m.normal->sampler : d.sampler);
    writer.writeImage(2, m.metallicRoughness ? m.metallicRoughness->view : d.white.view,
                      m.metallicRoughness ? m.metallicRoughness->sampler : d.sampler);
    writer.writeImage(3, m.emissive ? m.emissive->view : d.black.view, m.emissive ? m.emissive->sampler : d.sampler);
    writer.writeImage(4, m.occlusion ? m.occlusion->view : d.white.view,
                      m.occlusion ? m.occlusion->sampler : d.sampler);
    writer.updateSet(frame.gpu.device.device(), set);
    return set;
}

}  // namespace

bool SceneMeshDrawer::prepare(SceneFrame& frame, MeshNode& node, MeshDraw& out) {
    if (node.isVolume()) {
        const CustomShaderState* cs = node.customShader();
        CustomProgram* prog = cs ? volumeProgram(*cs) : nullptr;
        if (!prog) return false;
        out.volume = true;
        out.nodeId = node.id();
        out.custom = cs;
        out.castsShadow = false;
        out.customSet = customSet(frame, node.id(), *cs, *prog, &node.customShaderTextures(),
                                  node.customShaderBuffers());
        return out.customSet != VK_NULL_HANDLE;
    }
    const bromesh::MeshData& data = node.currentMesh();
    if (data.empty()) return false;
    const uint32_t slot = &data == &node.mesh() ? 0u : static_cast<uint32_t>(node.selectedLod()) + 1u;
    // Shared geometry has one copy for every node drawing it.
    const bool shared = slot == 0 && node.geometry();
    const GpuMesh* gm;
    {
        stalls::Part part("mesh upload");
        gm = shared ? frame.gpu.resources.sharedMesh(node.geometry())
                    : frame.gpu.resources.mesh(node.id(), slot, node.geometryGeneration(), data);
    }
    if (!gm) return false;

    // A skinned node whose skin is not set up yet (no bones, or weights that
    // do not cover the mesh) draws its bind pose through the static path.
    SkinnedMeshNode* skinned = node.asSkinnedMesh();
    if (skinned && !skinned->skinReady()) skinned = nullptr;
    // Vegetation sways in the wind field; a custom shader or line drawing
    // keeps the plain path (the custom splice owns locations 7 and up).
    const bool vegetation = !skinned && !node.customShader() && node.drawMode() != MeshNode::DrawMode::Lines &&
                            gm->vegetation.buffer != VK_NULL_HANDLE;
    out.kind = skinned ? MeshKind::Skinned : vegetation ? MeshKind::Vegetation : MeshKind::Static;
    if (vegetation) out.vegetation = gm->vegetation.buffer;
    out.nodeId = node.id();
    out.vertices = gm->vertices.buffer;
    out.indices = gm->indices.buffer;
    out.indexCount = gm->indexCount;
    out.vertexCount = gm->vertexCount;
    // Allow GPU-streamed pre-skinning vertex buffers (e.g. GPU morph targets
    // computed by bro.kernel) on both static and skinned meshes.
    {
        const auto& extVb = node.externalVertexBuffer();
        const VkDeviceSize needBytes = static_cast<VkDeviceSize>(gm->vertexCount) * SceneGpuResources::kVertexStride;
        if (extVb && extVb->buffer() != VK_NULL_HANDLE && extVb->size() >= needBytes) {
            out.vertices = extVb->buffer();
            out.dynamicVertices = true;
        }
    }
    fillMaterial(frame, node, out);
    out.push.extra[1] = node.subsurface();
    out.push.extra[2] = node.windMask();
    out.twoSided = node.twoSided();
    out.frontCull = node.frontCull();
    if (node.drawMode() == MeshNode::DrawMode::Lines) {
        out.lines = true;
        out.lineWidth = node.lineWidth();
        out.castsShadow = false;
    }
    // A big plain mesh (a ground, a mountain ring) in chunks, each pass
    // drawing those its view reaches. Not a custom shader's or GPU-streamed
    // dynamic vertex buffer's: vertices may move out of static chunk bounds.
    if (out.kind == MeshKind::Static && !out.dynamicVertices && !out.lines && !node.customShader()) {
        stalls::Part part("mesh chunks");
        const GpuMesh* c = shared ? frame.gpu.resources.sharedMesh(node.geometry(), true)
                                  : frame.gpu.resources.chunked(node.id(), slot, node.geometryGeneration(), data);
        if (c && !c->chunks.empty()) {
            out.chunks = &c->chunks;
            out.chunkIndices = c->chunkIndices.buffer;
        }
    }

    bool vertexMoved = false;
    if (skinned) {
        out.skin = frame.gpu.resources.skinAttributes(*skinned, data.vertexCount());
        out.vertexSet = boneSet(frame, *skinned);
        if (!out.skin || !out.vertexSet) return false;
    } else if (frame.temporal && out.kind == MeshKind::Static) {
        out.vertexSet = movedSet(frame, node, out.dynamicVertices ? out.vertices : VK_NULL_HANDLE,
                                 out.dynamicVertices ? out.vertexCount : 0u, vertexMoved);
    }

    uint32_t flags = mesh_flags::vertexColor(node.vertexColorMode());
    if (!skinned && out.vertexSet) {
        flags |= mesh_flags::kMoved;
        if (vertexMoved) flags |= mesh_flags::kVertexMoved;
    }
    // Only opaque draws write the SSR mask: translucents blend over it after SSR.
    if (frame.ssr && !out.translucent) flags |= mesh_flags::kReflectance;
    if (out.translucent) flags |= mesh_flags::kTranslucent;
    flags |= resolveShade(node, out);
    if (node.receivesShadow()) flags |= mesh_flags::kReceivesShadow;
    if (out.twoSided) flags |= mesh_flags::kTwoSided;
    if (out.coverage) flags |= mesh_flags::kCoverage;
    if (data.hasTangents()) flags |= mesh_flags::kHasTangents;
    if (const CustomShaderState* cs = node.customShader()) {
        out.custom = cs;
        if (CustomProgram* prog = program(*cs, out.kind))
            out.customSet = customSet(frame, node.id(), *cs, *prog, &node.customShaderTextures(),
                                      node.customShaderBuffers());
    } else if (node.effectiveUnlit()) {
        flags |= mesh_flags::kUnlit;
    }

    MaterialImages images = materialImages(frame.gpu.resources, node);
    if (!images.albedo && node.hasExternalBaseColorTexture()) {
        // Another scene's output as the base colour, sampled in place: that
        // scene rendered earlier this frame, in queue order.
        SceneGraph* other = node.externalSceneGraph();
        if (other && other != &frame.graph) {
            const render::LayerImage img = other->renderer().outputImage();
            if (img) {
                images.albedoView = img.view;
                images.albedoSampler = img.sampler;
            }
        }
    }
    out.materialSet = materialSet(frame, *defaults_, images, flags);
    out.push.pbrParams[3] = static_cast<float>(flags);
    return true;
}

bool SceneMeshDrawer::prepareProcedural(SceneFrame& frame, InstancedMeshNode& node, MeshDraw& out) {
    float header[16] = {};
    if (node.isScatter()) {
        const size_t leaves = node.scatterInstanceCount();
        if (node.mesh().empty() || node.scatterSegCount() == 0 || leaves == 0) return false;
        // Several leaves an instance (scatterBatchMesh), in a slot of its own.
        constexpr uint32_t kScatterBatchSlot = 0x7fff;
        const GpuMesh* gm = frame.gpu.resources.mesh(node.id(), kScatterBatchSlot, node.geometryGeneration(),
                                                     node.scatterBatchMesh());
        if (!gm) return false;
        const int copies = node.scatterCopies();
        header[12] = static_cast<float>(copies);
        header[13] = static_cast<float>(node.mesh().vertexCount());
        header[14] = static_cast<float>(leaves);
        const InstancedMeshNode::ScatterParams& p = node.scatterParams();
        std::memcpy(&header[0], &p.seed, sizeof(float));
        header[1] = p.upBias;
        header[2] = p.tiltJitter;
        header[3] = p.rollJitter;
        header[4] = p.baseScale;
        header[5] = p.scaleJitter;
        header[6] = p.scaleByRadius;
        header[7] = p.refRadius;
        header[8] = p.densityFalloff;
        header[9] = static_cast<float>(node.scatterSegments().size() / 4);   // first leaf-index record
        if (p.clumps) {
            // Clump mode: the roll slot carries the shell depth.
            header[3] = p.shell;
            header[11] = 1.0f;
        }
        out.vertexSet = segmentSet(frame, header, node.scatterSegments(), &node.scatterInstanceSegments(),
                                   node.hasVegetation() ? &node.vegetation() : nullptr);
        out.kind = MeshKind::Scatter;
        out.vertices = gm->vertices.buffer;
        out.indices = gm->indices.buffer;
        out.indexCount = gm->indexCount;
        out.instanceCount = static_cast<uint32_t>((leaves + copies - 1) / copies);
    } else {
        if (node.tubeSegCount() == 0) return false;
        header[0] = static_cast<float>(node.tubeSides());
        header[1] = node.tubeRadiusScale();
        header[2] = static_cast<float>(node.tubeRecordStride());
        out.vertexSet = segmentSet(frame, header, node.tubeSegments(), nullptr,
                                   node.hasVegetation() ? &node.vegetation() : nullptr);
        out.kind = MeshKind::Tube;
        out.indexCount = static_cast<uint32_t>(node.tubeVertexCount());
    }
    if (!out.vertexSet) return false;
    out.nodeId = node.id();
    fillMaterial(frame, node, out);
    // Plain scatter leaves never cast, as on GL; swaying ones do when asked,
    // so the dappled light moves with the crown.
    if (out.kind == MeshKind::Scatter && !node.hasVegetation()) out.castsShadow = false;
    out.twoSided = node.doubleSided();
    out.push.extra[3] = static_cast<float>(std::clamp(node.atlasCols(), 1, 255)) +
                        256.0f * static_cast<float>(std::clamp(node.atlasRows(), 1, 255));

    uint32_t flags = mesh_flags::vertexColor(out.kind == MeshKind::Scatter && node.vertexColorTintEnabled() ? 1 : 0);
    // Only opaque draws write the SSR mask: translucents blend over it after SSR.
    if (frame.ssr && !out.translucent) flags |= mesh_flags::kReflectance;
    if (out.translucent) flags |= mesh_flags::kTranslucent;
    flags |= resolveShade(node, out);
    if (node.receivesShadow()) flags |= mesh_flags::kReceivesShadow;
    if (out.twoSided) flags |= mesh_flags::kTwoSided;
    if (out.coverage) flags |= mesh_flags::kCoverage;
    if (out.kind == MeshKind::Scatter && node.mesh().hasTangents()) flags |= mesh_flags::kHasTangents;
    if (node.effectiveUnlit()) flags |= mesh_flags::kUnlit;
    out.materialSet = materialSet(frame, *defaults_, materialImages(frame.gpu.resources, node), flags);
    out.push.pbrParams[3] = static_cast<float>(flags);
    return true;
}

void SceneMeshDrawer::fillInstancedMaterialAndSet(SceneFrame& frame, const InstancedMeshNode& node, bool hasTangents,
                                                  bool useVertexColor, bool allowUnlit, MeshDraw& out) {
    fillMaterial(frame, node, out);
    out.twoSided = node.doubleSided();
    out.push.extra[3] = static_cast<float>(std::clamp(node.effectiveAtlasCols(), 1, 255)) +
                        256.0f * static_cast<float>(std::clamp(node.effectiveAtlasRows(), 1, 255));

    uint32_t flags = mesh_flags::vertexColor(useVertexColor ? 1 : 0);
    if (frame.ssr && !out.translucent) flags |= mesh_flags::kReflectance;
    if (out.translucent) flags |= mesh_flags::kTranslucent;
    flags |= resolveShade(node, out);
    if (node.receivesShadow()) flags |= mesh_flags::kReceivesShadow;
    if (out.twoSided) flags |= mesh_flags::kTwoSided;
    if (out.coverage) flags |= mesh_flags::kCoverage;
    if (hasTangents) flags |= mesh_flags::kHasTangents;
    if (allowUnlit && node.unlit()) flags |= mesh_flags::kUnlit;
    out.materialSet = materialSet(frame, *defaults_, materialImages(frame.gpu.resources, node), flags);
    out.push.pbrParams[3] = static_cast<float>(flags);
}

bool SceneMeshDrawer::prepare(SceneFrame& frame, InstancedMeshNode& node, MeshDraw& out) {
    // Scatter and tube draws build their own geometry (and ignore a custom
    // shader, as the GL renderer did).
    if (node.isScatter() || node.isTube()) return prepareProcedural(frame, node, out);

    const size_t count = node.instanceCount();
    if (node.mesh().empty() || count == 0) return false;
    // A static batch draws its merged mesh as one identity instance, white:
    // each instance's tint and atlas cell are baked into it.
    const bool batched = node.renderingBatched();
    const bromesh::MeshData& geometry = batched ? node.staticBatchMesh() : node.mesh();
    const uint64_t generation = batched ? node.staticBatchGeneration() : node.geometryGeneration();
    // Per-instance vegetation records sway each instance (a static batch has
    // merged them away; a custom shader keeps the plain path).
    const bool vegetation = !batched && !node.customShader() && node.hasVegetation();
    const GpuMesh* gm = batched || vegetation ? frame.gpu.resources.mesh(node.id(), 0, generation, geometry)
                                              : frame.gpu.resources.repeated(node.id(), 0, generation, geometry);
    if (!gm) return false;

    // The instance rows: held on the GPU while they stay unchanged
    // (SceneGpuResources::instances), else this render's copy in the frame's
    // upload memory.
    static constexpr float kIdentityRow[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1};
    const size_t rowCount = batched ? 1 : count;
    const render::ComputeBuffer* written = node.instanceRowsBuffer().get();
    const GpuInstances* held = batched || written ? nullptr
        : frame.gpu.resources.instances(node.id(), node.instanceGeneration(), node.instanceData().data(), rowCount,
                                           node.instanceData().size() / 16);
    render::UploadSlice rows{};
    if (written) {
        rows.buffer = written->buffer();
        rows.offset = 0;
        if (!rows.buffer) return false;
    } else if (held) {
        rows.buffer = held->rows.buffer;
        rows.offset = 0;
    } else {
        const size_t bytes = rowCount * 16 * sizeof(float);
        rows = frame.gpu.device.frameUpload(bytes);
        if (!rows) return false;
        std::memcpy(rows.mapped, batched ? kIdentityRow : node.instanceData().data(), bytes);
    }

    out.kind = MeshKind::Instanced;
    if (vegetation) {
        const size_t vegBytes = count * 16 * sizeof(float);
        const render::UploadSlice veg = frame.gpu.device.frameUpload(vegBytes);
        if (veg) {
            std::memcpy(veg.mapped, node.vegetation().data(), vegBytes);
            out.kind = MeshKind::InstancedVegetation;
            out.vegetation = veg.buffer;
            out.vegetationOffset = veg.offset;
        }
    }
    out.nodeId = node.id();
    out.vertices = gm->vertices.buffer;
    out.indices = gm->indices.buffer;
    out.indexCount = gm->indexCount;
    out.vertexCount = gm->vertexCount;
    out.instances = rows.buffer;
    out.instanceOffset = rows.offset;
    out.instanceCount = static_cast<uint32_t>(rowCount);
    out.dynamicInstances = (written != nullptr || (!batched && node.instanceCountBuffer() != nullptr));
    if (frame.temporal && (node.followInstances() || !node.hookStill()) && !batched && written) {
        out.instancesThen = motion_.noteInstanceBuffer(frame, node.id(), node.instanceRowsBuffer(), rowCount);
    } else if (frame.temporal && node.followInstances() && !batched && !vegetation) {
        const size_t bytes = rowCount * 16 * sizeof(float);
        if (motion_.note(frame, node.id(), node.instanceData().data(), rowCount, then_)) {
            if (const render::UploadSlice then = frame.gpu.device.frameUpload(bytes)) {
                std::memcpy(then.mapped, then_.data(), bytes);
                out.instancesThen = then.buffer;
                out.instancesThenOffset = then.offset;
            }
        }
    }
    out.vertexCount = gm->vertexCount;
    out.copies = gm->copies;
    if (!batched && node.instanceCountBuffer()) {
        out.countBuffer = node.instanceCountBuffer().get();
        out.countWord = node.instanceCountWord();
    }
    if (!batched && node.instanceCullSpheres()) {
        out.cullSpheres = node.instanceCullSpheres().get();
        out.blocks = node.instanceBlocks();
        out.cullMaxDistance = node.instanceCullMaxDistance();
        out.cullFade = node.instanceCullFade();
        out.cullMinDistance = node.instanceCullMinDistance();
        out.thinPixels = node.thinPixels();
    }
    fillMaterial(frame, node, out);
    out.twoSided = node.doubleSided();
    out.push.extra[3] = static_cast<float>(std::clamp(node.effectiveAtlasCols(), 1, 255)) +
                        256.0f * static_cast<float>(std::clamp(node.effectiveAtlasRows(), 1, 255));

    uint32_t flags = mesh_flags::vertexColor(node.useVertexColorForDraw() ? 1 : 0);
    // Only opaque draws write the SSR mask: translucents blend over it after SSR.
    if (frame.ssr && !out.translucent) flags |= mesh_flags::kReflectance;
    if (out.translucent) flags |= mesh_flags::kTranslucent;
    flags |= resolveShade(node, out);
    if (node.receivesShadow()) flags |= mesh_flags::kReceivesShadow;
    if (out.twoSided) flags |= mesh_flags::kTwoSided;
    if (out.coverage) flags |= mesh_flags::kCoverage;
    if (geometry.hasTangents()) flags |= mesh_flags::kHasTangents;
    if (const CustomShaderState* cs = node.customShader()) {
        out.custom = cs;
        if (CustomProgram* prog = program(*cs, out.kind))
            out.customSet = customSet(frame, node.id(), *cs, *prog, &node.customShaderTextures(),
                                      node.customShaderBuffers());
    } else if (node.effectiveUnlit()) {
        flags |= mesh_flags::kUnlit;
    }
    out.materialSet = materialSet(frame, *defaults_, materialImages(frame.gpu.resources, node), flags);
    out.push.pbrParams[3] = static_cast<float>(flags);
    return true;
}

void SceneMeshDrawer::record(VkCommandBuffer cmd, const TargetFormat& target, VkDescriptorSet cameraSet,
                             VkDescriptorSet lightingSet, const MeshDraw& draw, const ChunkCull* cull) {
    // Alpha to coverage needs samples to cover and an opaque write: into a
    // single-sampled target (a probe face) or blended (an overlay) the
    // surface cuts at its alphaCutoff instead (or, gathered over renders, by
    // a dither that averages to its alpha: draw/mesh.bk COVERAGE_CUT).
    if (draw.coverage && (target.samples == VK_SAMPLE_COUNT_1_BIT || draw.translucent)) {
        MeshDraw cut = draw;
        cut.coverage = false;
        const uint32_t flags = static_cast<uint32_t>(draw.push.pbrParams[3]) & ~mesh_flags::kCoverage;
        cut.push.pbrParams[3] = static_cast<float>(draw.translucent ? flags : flags | mesh_flags::kCoverageCut);
        record(cmd, target, cameraSet, lightingSet, cut, cull);
        return;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    bool custom = false;
    if (draw.custom && draw.customSet) {
        if (CustomProgram* prog = program(*draw.custom, draw.kind)) {
            pipeline = customPipeline(*prog, draw, target);
            custom = pipeline != VK_NULL_HANDLE;
            if (custom && profileActive_) {
                // The fragment variant it draws with names its buffer's slots.
                auto it = profileBySet_.find(draw.customSet);
                if (it != profileBySet_.end()) {
                    const bool gbuffer = SceneTargets::isGBuffer(target);
                    const bool cuts = (rasterVariant(draw) & raster::kCuts) != 0;
                    const auto& names = prog->fsProfile[(gbuffer ? 2 : 0) | (cuts ? 1 : 0)];
                    if (!names.empty()) profileRecords_[it->second].names = &names;
                }
            }
        }
    }
    if (!pipeline) pipeline = builtinPipeline(draw, target);
    if (!pipeline) return;

    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDescriptorSet sets[3] = {cameraSet, draw.lightingSet ? draw.lightingSet : lightingSet,
                                     draw.materialSet ? draw.materialSet : defaults_->defaultMaterialSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    bool ok = true;
    VkDescriptorSet vertexSet = drawSet(*sceneDevice_, *defaults_, draw, ok);
    if (!ok) return;
    if (!vertexSet && draw.kind == MeshKind::Static) vertexSet = defaults_->stillSet;
    if (vertexSet)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 3, 1, &vertexSet, 0, nullptr);
    if (custom)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 4, 1, &draw.customSet, 0, nullptr);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(MeshPushConstants), &draw.push);
    // Polygon offset, negated so a negative bias pulls toward the camera
    // (reversed-Z: nearer is greater).
    vkCmdSetDepthBias(cmd, -draw.depthBiasUnits, 0.0f, -draw.depthBiasFactor);
    if (draw.lines && wideLines_) vkCmdSetLineWidth(cmd, draw.lineWidth);

    bindGeometryAndDraw(cmd, draw, cull);
}

VkDescriptorSet SceneMeshDrawer::drawSet(SceneVkDevice& device, const SceneDefaults& defaults, const MeshDraw& draw,
                                         bool& ok) {
    if (draw.kind != MeshKind::Instanced) return draw.vertexSet;
    // draw/mesh.bk's InstancesUBO.
    constexpr uint32_t kOwnPlace = 0xffffffffu, kUnmoved = 0xffffffffu;
    const uint32_t u[8] = {draw.copies, draw.vertexCount, static_cast<uint32_t>(draw.instanceOffset / 16),
                           draw.instanceIds ? static_cast<uint32_t>(draw.instanceIdOffset / 4) : kOwnPlace,
                           draw.instancesThen ? static_cast<uint32_t>(draw.instancesThenOffset / 16) : kUnmoved};
    const VkDescriptorBufferInfo ubo = device.frameUniform(u, sizeof(u));
    const VkDescriptorSet set = ubo.buffer ? device.frameSet(defaults.boneLayout) : VK_NULL_HANDLE;
    ok = set != VK_NULL_HANDLE;
    if (!ok) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter w;
    w.writeBuffer(2, ubo.buffer, ubo.range, ubo.offset);
    w.writeBuffer(3, draw.instances, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(4, draw.instanceIds ? draw.instanceIds : defaults.dummyStorage.buffer, VK_WHOLE_SIZE, 0,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(5, draw.instancesThen ? draw.instancesThen : defaults.dummyStorage.buffer, VK_WHOLE_SIZE, 0,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(device.device(), set);
    return set;
}

void SceneMeshDrawer::bindGeometryAndDraw(VkCommandBuffer cmd, const MeshDraw& draw, const ChunkCull* cull) {
    if (draw.kind == MeshKind::Tube) {
        vkCmdDraw(cmd, draw.indexCount, 1, 0, 0);
        return;
    }
    VkBuffer buffers[3] = {draw.vertices, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDeviceSize offsets[3] = {0, 0, 0};
    uint32_t count = 1;
    switch (draw.kind) {
    case MeshKind::InstancedVegetation:
        buffers[1] = draw.instances;
        offsets[1] = draw.instanceOffset;
        buffers[2] = draw.vegetation;
        offsets[2] = draw.vegetationOffset;
        count = 3;
        break;
    case MeshKind::Skinned:
        buffers[1] = draw.skin;
        count = 2;
        break;
    case MeshKind::Vegetation:
        buffers[1] = draw.vegetation;
        offsets[1] = draw.vegetationOffset;
        count = 2;
        break;
    case MeshKind::Static:
    case MeshKind::Instanced:
    case MeshKind::Scatter:
    case MeshKind::Tube: break;
    }
    vkCmdBindVertexBuffers(cmd, 0, count, buffers, offsets);
    if (draw.chunks && draw.chunkIndices != VK_NULL_HANDLE && cull && cull->frustum) {
        // The chunks the frustum reaches (nearest the origin first when
        // cull.nearFirst: what is near hides what is behind it before it
        // shades), a run of neighbours as one range.
        vkCmdBindIndexBuffer(cmd, draw.chunkIndices, 0, VK_INDEX_TYPE_UINT32);
        bromath::Mat4 model;
        std::memcpy(model.data, draw.push.model, sizeof(model.data));
        thread_local std::vector<std::pair<float, uint32_t>> seen;
        seen.clear();
        for (uint32_t i = 0; i < draw.chunks->size(); ++i) {
            // (Relative to the origin: the draw's own space.)
            const bromath::AABB3 rel = bromath::atransform((*draw.chunks)[i].bounds, model);
            const bromath::AABB3 b{rel.min + cull->origin, rel.max + cull->origin};
            if (!bromath::fintersects(*cull->frustum, b)) continue;
            const bromath::Vec3 d = bromath::vmax(bromath::vmax(rel.min, -rel.max), bromath::Vec3{0.0f, 0.0f, 0.0f});
            seen.emplace_back(cull->nearFirst ? bromath::vdot(d, d) : 0.0f, i);
        }
        if (cull->nearFirst) std::stable_sort(seen.begin(), seen.end());
        uint32_t first = 0, n = 0;
        for (const auto& [dist, i] : seen) {
            const MeshChunk& c = (*draw.chunks)[i];
            if (n && first + n == c.firstIndex) {
                n += c.indexCount;
                continue;
            }
            if (n) vkCmdDrawIndexed(cmd, n, draw.instanceCount, first, 0, 0);
            first = c.firstIndex;
            n = c.indexCount;
        }
        if (n) vkCmdDrawIndexed(cmd, n, draw.instanceCount, first, 0, 0);
        return;
    }
    vkCmdBindIndexBuffer(cmd, draw.indices, 0, VK_INDEX_TYPE_UINT32);
    // (InstancedCommands, the GPU's or here.)
    const uint32_t copies = draw.copies;
    if (draw.indirect) {
        vkCmdDrawIndexedIndirect(cmd, draw.indirect, draw.indirectOffset, 1, sizeof(VkDrawIndexedIndirectCommand));
        if (copies > 1)
            vkCmdDrawIndexedIndirect(cmd, draw.indirect, draw.indirectOffset + offsetof(InstancedCommands, rest), 1,
                                     sizeof(VkDrawIndexedIndirectCommand));
        return;
    }
    const uint32_t whole = draw.instanceCount / copies, rest = draw.instanceCount % copies;
    if (whole) vkCmdDrawIndexed(cmd, draw.indexCount * copies, whole, 0, 0, 0);
    if (rest) vkCmdDrawIndexed(cmd, draw.indexCount * rest, 1, 0, 0, whole);
}

}  // namespace bro::scene::vk
