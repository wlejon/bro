#include "scene/vulkan/draw/scene_mesh_drawer.h"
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

constexpr uint32_t kBonePaletteSize = 256;

constexpr const char* kVsEntries[kMeshKindCount] = {
    "mesh_vert", "mesh_instanced_vert", "mesh_skinned_vert",
    "mesh_scatter_vert", "mesh_tube_vert", "mesh_veg_vert", "mesh_instanced_veg_vert",
};
constexpr const char* kVsPassthroughEntries[3] = {
    "mesh_hook_passthrough_vert", "mesh_skinned_hook_passthrough_vert", "mesh_instanced_hook_passthrough_vert",
};
constexpr const char* kFsEntries[3][2][2] = {
    {{"mesh_frag", "mesh_cuts_frag"}, {"mesh_indirect_frag", "mesh_indirect_cuts_frag"}},
    {{"mesh_veg_frag", "mesh_veg_cuts_frag"}, {"mesh_veg_indirect_frag", "mesh_veg_indirect_cuts_frag"}},
    {{"mesh_bark_frag", "mesh_bark_cuts_frag"}, {"mesh_bark_indirect_frag", "mesh_bark_indirect_cuts_frag"}},
};

SceneRenderer::CustomShaderTarget shaderTarget(MeshKind kind) {
    switch (kind) {
    case MeshKind::Instanced:
    case MeshKind::InstancedVegetation: return SceneRenderer::CustomShaderTarget::Instanced;
    case MeshKind::Skinned: return SceneRenderer::CustomShaderTarget::Skinned;
    case MeshKind::Static:
    case MeshKind::Vegetation:
    case MeshKind::Scatter:
    case MeshKind::Tube: break;
    }
    return SceneRenderer::CustomShaderTarget::Static;
}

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
    if (kind == MeshKind::Instanced || kind == MeshKind::InstancedVegetation) {
        bindings.push_back({1, 64, VK_VERTEX_INPUT_RATE_INSTANCE});
        attributes.push_back({8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0});    // row 0
        attributes.push_back({9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16});   // row 1
        attributes.push_back({10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32});  // row 2
        attributes.push_back({11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48});  // colour
        if (kind == MeshKind::InstancedVegetation) {
            vegetation(2, VK_VERTEX_INPUT_RATE_INSTANCE);
        } else {
            // The instance's own index (a vertex hook's instance_index).
            bindings.push_back({2, 4, VK_VERTEX_INPUT_RATE_INSTANCE});
            attributes.push_back({7, 2, VK_FORMAT_R32_UINT, 0});
        }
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
    for (const auto& f : kFsEntries)
        for (const auto& i : f)
            for (const char* e : i) entries.push_back(e);
    prewarmKernelMeshStages(entries);
}

bool SceneMeshDrawer::setup(SceneGpu& gpu) {
    device_ = gpu.device.device();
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
        for (int i = 0; i < 2; ++i)
            for (int c = 0; c < 2; ++c) ok = (fs_[f][i][c] = compile(kFsEntries[f][i][c])) && ok;
    vsVolume_ = createKernelStageModule(device_, "draw/volume.bk", kBkVolumeSrc, "volume_vert");
    if (!ok || !vsVolume_) {
        LOG_ERROR("SceneMeshDrawer: Failed creating the mesh shader modules");
        return false;
    }
    return true;
}

void SceneMeshDrawer::cleanup(SceneGpu& gpu) {
    builtin_.destroy(gpu.device);
    for (auto& [key, prog] : custom_) {
        prog->pipelines.destroy(gpu.device);
        prog->nearPipelines.destroy(gpu.device);
        for (VkShaderModule m : {prog->vs, prog->fs, prog->fsCuts, prog->fsIndirect, prog->fsIndirectCuts, prog->fsNear})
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

namespace raster {
constexpr uint32_t kTranslucent = 1;
constexpr uint32_t kTwoSided = 2;
constexpr uint32_t kLines = 4;
constexpr uint32_t kMirrored = 8;
constexpr uint32_t kNoDepth = 16;
// It cuts pixels (a near clip or an alpha cutoff): the *_cuts_frag entry
// points (draw/mesh_main.bk), the only ones that discard. A fragment stage
// that can discard is depth-tested after it shades, so every layer behind
// the nearest is shaded too.
constexpr uint32_t kCuts = 32;
// Alpha to coverage (MeshDraw::coverage): the multisample state's.
constexpr uint32_t kCoverage = 64;
constexpr uint32_t kCount = 128;
}

uint32_t SceneMeshDrawer::rasterVariant(const MeshDraw& draw) const {
    return (draw.translucent ? raster::kTranslucent : 0u) |
           (draw.twoSided ? raster::kTwoSided : 0u) |
           (draw.lines ? raster::kLines : 0u) | (draw.mirrored ? raster::kMirrored : 0u) |
           (draw.noDepthTest ? raster::kNoDepth : 0u) | (draw.coverage ? raster::kCoverage : 0u) |
           (draw.push.extra[0] != 0.0f || draw.push.pbrParams[2] > 0.0f ? raster::kCuts : 0u);
}

VkPipeline SceneMeshDrawer::buildPipeline(VkShaderModule vs, VkShaderModule fs, MeshKind kind, uint32_t rasterBits,
                                          const TargetFormat& target, const char* what, bool streams,
                                          const char* vsEntry, const char* fsEntry) {
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    if (streams) vertexInput(kind, bindings, attributes);

    const bool lines = (rasterBits & raster::kLines) != 0;
    const bool cullBack = (rasterBits & (raster::kTwoSided | raster::kLines)) == 0;
    std::vector<VkDynamicState> dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                           VK_DYNAMIC_STATE_DEPTH_BIAS};
    if (lines && wideLines_) dynamic.push_back(VK_DYNAMIC_STATE_LINE_WIDTH);

    SceneVkPipelineBuilder b;
    if (render::pipelineStatsEnabled()) {
        b.setLabel(std::string(what) + " kind " + std::to_string(static_cast<int>(kind)) +
                   (SceneTargets::carriesIndirect(target) ? " indirect" : "") + " raster " +
                   std::to_string(rasterBits));
    }
    b.setShaderStages(vs, fs, vsEntry, fsEntry)
     .setVertexInput(bindings, attributes)
     .setInputTopology(lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
     .setPolygonMode(VK_POLYGON_MODE_FILL)
     .setCullMode(cullBack ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE,
                  (rasterBits & raster::kMirrored) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE)
     .setTarget(target)
     .setDepthBias(true)
     .setDynamicStates(dynamic);
    if (rasterBits & raster::kCoverage) b.setAlphaToCoverage(true);
    if (rasterBits & raster::kTranslucent) {
        b.enableAlphaBlending(1);
        if (rasterBits & raster::kNoDepth) {
            b.disableDepthTest();
        } else {
            b.enableDepthTest(false);
        }
    } else {
        // Every attachment is written: the sub-pixel mark by every build of
        // the fragment stage, the indirect-light one, when the target has
        // it, by the indirect variant.
        b.disableBlending(target.colorCount).enableDepthTest(true);
    }
    return b.build(device_, layout_);
}

VkPipeline SceneMeshDrawer::builtinPipeline(const MeshDraw& draw, const TargetFormat& target) {
    const uint32_t rasterBits = rasterVariant(draw);
    // Built off the frame thread (drawn with its sibling across the cut bit
    // if that is in, as customPipeline does, else skipped until it is).
    const uint32_t variant = static_cast<uint32_t>(draw.kind) * raster::kCount + rasterBits;
    VkPipeline p = builtin_.get(variant, target, [&] {
        const int f = draw.kind == MeshKind::Tube ? 2 : vegetationShading(draw.kind) ? 1 : 0;
        const int i = SceneTargets::carriesIndirect(target) ? 1 : 0;
        const int c = (rasterBits & raster::kCuts) != 0 ? 1 : 0;
        const int v = static_cast<int>(draw.kind);
        return buildPipeline(vs_[v], fs_[f][i][c], draw.kind, rasterBits, target, "mesh", true,
                             kVsEntries[v], kFsEntries[f][i][c]);
    }, true, variant ^ raster::kCuts);
    return p;
}

SceneMeshDrawer::CustomProgram* SceneMeshDrawer::program(const CustomShaderState& cs, MeshKind kind) {
    std::string key = cs.key + '\x1e' + static_cast<char>('0' + static_cast<int>(kind)) + (probeActive_ ? "\x1eprobe" : "");
    if (const uint64_t rg = kernelHookReloadGeneration()) key += '\x1b' + std::to_string(rg);
    auto it = custom_.find(key);
    if (it != custom_.end()) return it->second->failed ? nullptr : it->second.get();

    auto prog = std::make_unique<CustomProgram>();
    std::string err;
    const auto target = shaderTarget(kind);
    KernelMeshHook hook;
    bool ok = compileKernelMeshHook(target, cs.module, cs.moduleFile, cs.modules, hook, err, cs.knobs, probeActive_);
    if (ok) {
        prog->iface = std::move(hook.iface);
        prog->hasLight = hook.hasLight;
        prog->probes = std::move(hook.probes);
        if (hook.hasVertex) {
            prog->vs = SceneVkShaderModule::create(device_, hook.vs.spirv);
            prog->vsEntry = hook.vs.entry;
            prog->vsSpirv = std::move(hook.vs.spirv);
            prog->vsCosts = std::move(hook.vs.costs);
        } else {
            prog->vsEntry = kVsPassthroughEntries[static_cast<int>(target)];
            KernelHookStage bin;
            std::string stageErr;
            if (compileKernelMeshStage(prog->vsEntry.c_str(), bin, stageErr)) {
                prog->vsSpirv = std::move(bin.spirv);
                prog->vsCosts = std::move(bin.costs);
            }
        }
        if (hook.hasFragment) {
            prog->fs = SceneVkShaderModule::create(device_, hook.fs.spirv);
            prog->fsEntry = hook.fs.entry;
            prog->fsSpirv = std::move(hook.fs.spirv);
            prog->fsCosts = std::move(hook.fs.costs);
        } else {
            KernelHookStage bin;
            std::string stageErr;
            if (compileKernelMeshStage("mesh_frag", bin, stageErr)) {
                prog->fsSpirv = std::move(bin.spirv);
                prog->fsCosts = std::move(bin.costs);
            }
        }
        ok = (!hook.hasVertex || prog->vs) && (!hook.hasFragment || prog->fs);
        if (!ok) err = "Failed to create VkShaderModule";
    }
    if (!ok) {
        LOG_ERROR("SceneMeshDrawer: Failed compiling a mesh module: %s", err.c_str());
        prog->failed = true;
        custom_.emplace(std::move(key), std::move(prog));
        return nullptr;
    }
    return custom_.emplace(std::move(key), std::move(prog)).first->second.get();
}

VkPipeline SceneMeshDrawer::customPipeline(CustomProgram& prog, const MeshDraw& draw, const TargetFormat& target) {
    const MeshKind kind = draw.kind;
    const uint32_t rasterBits = rasterVariant(draw);
    VkPipeline p = prog.pipelines.get(rasterBits, target, [&]() -> VkPipeline {
        const bool indirect = SceneTargets::carriesIndirect(target);
        const bool cuts = (rasterBits & raster::kCuts) != 0;
        const auto st = shaderTarget(kind);
        VkShaderModule vs = prog.vs ? prog.vs : vsPassthrough_[static_cast<int>(st)];
        VkShaderModule fs = fs_[0][indirect ? 1 : 0][cuts ? 1 : 0];
        const char* fsEntry = kFsEntries[0][indirect ? 1 : 0][cuts ? 1 : 0];
        if (prog.fs) {
            if (indirect || cuts) {
                if (prog.indirectFailed) return VK_NULL_HANDLE;
                VkShaderModule& dst = indirect ? (cuts ? prog.fsIndirectCuts : prog.fsIndirect) : prog.fsCuts;
                std::string& dstEntry =
                    indirect ? (cuts ? prog.fsIndirectCutsEntry : prog.fsIndirectEntry) : prog.fsCutsEntry;
                if (!dst) {
                    KernelHookStage bin;
                    std::string err;
                    if (!compileKernelMeshHookFragment(draw.custom->module, draw.custom->moduleFile,
                                                       draw.custom->modules, prog.hasLight, indirect, cuts, bin,
                                                       err, draw.custom->knobs, probeActive_)) {
                        LOG_ERROR("SceneMeshDrawer: Failed compiling module variant: %s", err.c_str());
                        prog.indirectFailed = true;
                        return VK_NULL_HANDLE;
                    }
                    dst = SceneVkShaderModule::create(device_, bin.spirv);
                    dstEntry = bin.entry;
                }
                fs = dst;
                fsEntry = dstEntry.c_str();
            } else {
                fs = prog.fs;
                fsEntry = prog.fsEntry.c_str();
            }
        }
        return buildPipeline(vs, fs, kind, rasterBits, target, "custom mesh", true, prog.vsEntry.c_str(), fsEntry);
    }, !probeActive_, rasterBits ^ raster::kCuts);
    // (While it builds, its sibling across the cut bit draws the same
    // surface, all of it or what the cut leaves: a node gaining or losing a
    // cut (a near clip, an alpha cutoff, a fade) keeps drawing, rather than
    // vanishing for the seconds a large hook's pipeline takes.)
    return p;
}

VkDescriptorSet SceneMeshDrawer::boneSet(SceneFrame& frame, const std::vector<float>& palette) {
    std::vector<float> bones(kBonePaletteSize * 16, 0.0f);
    for (uint32_t b = 0; b < kBonePaletteSize; ++b) {
        bones[b * 16 + 0] = bones[b * 16 + 5] = bones[b * 16 + 10] = bones[b * 16 + 15] = 1.0f;
    }
    std::memcpy(bones.data(), palette.data(), std::min(palette.size(), bones.size()) * sizeof(float));
    const VkDescriptorBufferInfo ubo = frame.gpu.device.frameUniform(bones.data(), bones.size() * sizeof(float));
    VkDescriptorSet set = frame.gpu.device.frameSet(defaults_->boneLayout);
    if (ubo.buffer == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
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
    std::vector<uint8_t> ubo(prog.iface.uboSize(), 0);
    for (const CustomShaderInterface::Uniform& slot : prog.iface.uniforms()) {
        for (const auto& u : cs.uniforms) {
            if (u.name != slot.name) continue;
            const int comps = std::clamp(u.comps, 1, 4);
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
    SceneVkDescriptorWriter writer;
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
    fillMaterial(frame, node, out);
    out.push.extra[1] = node.subsurface();
    out.push.extra[2] = node.windMask();
    out.twoSided = node.twoSided();
    if (node.drawMode() == MeshNode::DrawMode::Lines) {
        out.lines = true;
        out.lineWidth = node.lineWidth();
        out.castsShadow = false;
    }
    // A big plain mesh (a ground, a mountain ring) in chunks, each pass
    // drawing those its view reaches. Not a custom shader's: its vertex
    // chunk may move the points out of the chunks' bounds.
    if (out.kind == MeshKind::Static && !out.lines && !node.customShader()) {
        stalls::Part part("mesh chunks");
        const GpuMesh* c = shared ? frame.gpu.resources.sharedMesh(node.geometry(), true)
                                  : frame.gpu.resources.chunked(node.id(), slot, node.geometryGeneration(), data);
        if (c && !c->chunks.empty()) {
            out.chunks = &c->chunks;
            out.chunkIndices = c->chunkIndices.buffer;
        }
    }

    if (skinned) {
        out.skin = frame.gpu.resources.skinAttributes(*skinned, data.vertexCount());
        out.vertexSet = boneSet(frame, skinned->skinPalette());
        if (!out.skin) return false;
    }

    uint32_t flags = mesh_flags::vertexColor(node.vertexColorMode());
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
    const GpuMesh* gm = frame.gpu.resources.mesh(node.id(), 0, generation, geometry);
    if (!gm) return false;

    // The instance rows: held on the GPU while they stay unchanged
    // (SceneGpuResources::instances), else this render's copy in the frame's
    // upload memory.
    static constexpr float kIdentityRow[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1};
    const size_t rowCount = batched ? 1 : count;
    const GpuInstances* held = batched ? nullptr
        : frame.gpu.resources.instances(node.id(), node.instanceGeneration(), node.instanceData().data(), rowCount);
    render::UploadSlice rows{};
    if (held) {
        rows.buffer = held->rows.buffer;
        rows.offset = 0;
    } else {
        const size_t bytes = rowCount * 16 * sizeof(float);
        rows = frame.gpu.device.frameUpload(bytes);
        if (!rows) return false;
        std::memcpy(rows.mapped, batched ? kIdentityRow : node.instanceData().data(), bytes);
    }

    // Per-instance vegetation records sway each instance (a static batch has
    // merged them away; a custom shader keeps the plain path).
    out.kind = MeshKind::Instanced;
    if (!batched && !node.customShader() && node.hasVegetation()) {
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
    out.instances = rows.buffer;
    out.instanceOffset = rows.offset;
    out.instanceCount = static_cast<uint32_t>(rowCount);
    if (out.kind == MeshKind::Instanced && held) {
        out.instanceIds = held->ids.buffer;
        out.instanceIdOffset = 0;
    } else if (out.kind == MeshKind::Instanced) {
        // Each row's own index, 0..n-1 (a culled view draws its survivors').
        thread_local std::vector<uint32_t> iota;
        if (iota.size() < rowCount) {
            const size_t from = iota.size();
            iota.resize(rowCount);
            for (size_t i = from; i < rowCount; ++i) iota[i] = static_cast<uint32_t>(i);
        }
        const render::UploadSlice ids = frame.gpu.device.frameUpload(rowCount * sizeof(uint32_t));
        if (!ids) return false;
        std::memcpy(ids.mapped, iota.data(), rowCount * sizeof(uint32_t));
        out.instanceIds = ids.buffer;
        out.instanceIdOffset = ids.offset;
    }
    if (!batched && node.instanceCountBuffer()) {
        out.countBuffer = node.instanceCountBuffer().get();
        out.countWord = node.instanceCountWord();
    }
    if (!batched && node.instanceCullSpheres()) {
        out.cullSpheres = node.instanceCullSpheres().get();
        out.cullMaxDistance = node.instanceCullMaxDistance();
        out.cullFade = node.instanceCullFade();
        out.cullMinDistance = node.instanceCullMinDistance();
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
    // surface cuts at its alphaCutoff instead.
    if (draw.coverage && (target.samples == VK_SAMPLE_COUNT_1_BIT || draw.translucent)) {
        MeshDraw cut = draw;
        cut.coverage = false;
        cut.push.pbrParams[3] =
            static_cast<float>(static_cast<uint32_t>(draw.push.pbrParams[3]) & ~mesh_flags::kCoverage);
        record(cmd, target, cameraSet, lightingSet, cut, cull);
        return;
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    bool custom = false;
    if (draw.custom && draw.customSet) {
        if (CustomProgram* prog = program(*draw.custom, draw.kind)) {
            pipeline = customPipeline(*prog, draw, target);
            custom = pipeline != VK_NULL_HANDLE;
        }
    }
    if (!pipeline) pipeline = builtinPipeline(draw, target);
    if (!pipeline) return;

    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDescriptorSet sets[3] = {cameraSet, draw.lightingSet ? draw.lightingSet : lightingSet,
                                     draw.materialSet ? draw.materialSet : defaults_->defaultMaterialSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    if (draw.vertexSet)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 3, 1, &draw.vertexSet, 0, nullptr);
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

void SceneMeshDrawer::bindGeometryAndDraw(VkCommandBuffer cmd, const MeshDraw& draw, const ChunkCull* cull) {
    if (draw.kind == MeshKind::Tube) {
        vkCmdDraw(cmd, draw.indexCount, 1, 0, 0);
        return;
    }
    VkBuffer buffers[3] = {draw.vertices, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDeviceSize offsets[3] = {0, 0, 0};
    uint32_t count = 1;
    switch (draw.kind) {
    case MeshKind::Instanced:
    case MeshKind::InstancedVegetation:
        buffers[1] = draw.instances;
        offsets[1] = draw.instanceOffset;
        count = 2;
        if (draw.kind == MeshKind::InstancedVegetation) {
            buffers[2] = draw.vegetation;
            offsets[2] = draw.vegetationOffset;
            count = 3;
        } else if (draw.instanceIds) {
            buffers[2] = draw.instanceIds;
            offsets[2] = draw.instanceIdOffset;
            count = 3;
        }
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
    if (draw.indirect) {
        vkCmdDrawIndexedIndirect(cmd, draw.indirect, draw.indirectOffset, 1, sizeof(VkDrawIndexedIndirectCommand));
        return;
    }
    vkCmdDrawIndexed(cmd, draw.indexCount, draw.instanceCount, 0, 0, 0);
}

}  // namespace bro::scene::vk
