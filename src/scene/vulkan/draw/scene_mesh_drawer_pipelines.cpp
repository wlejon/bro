#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_aside.h"
#include "scene/vulkan/draw/scene_mesh_drawer_internal.h"

#include "render/vulkan_pipeline_cache.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "util/log.h"

#include <string>
#include <vector>

namespace bro::scene::vk {

using namespace mesh_drawer_detail;

uint32_t SceneMeshDrawer::rasterVariant(const MeshDraw& draw) const {
    // (A blended draw differs by its target: SceneLayers::drawTarget.)
    return (draw.frontCull && !draw.twoSided ? raster::kFrontCull : 0u) |
           (draw.twoSided ? raster::kTwoSided : 0u) |
           (draw.lines ? raster::kLines : 0u) | (draw.mirrored ? raster::kMirrored : 0u) |
           (draw.coverage ? raster::kCoverage : 0u) |
           (draw.push.extra[0] != 0.0f || draw.push.pbrParams[2] > 0.0f ||
                    (static_cast<uint32_t>(draw.push.pbrParams[3]) & mesh_flags::kClears) != 0
                ? raster::kCuts : 0u);
}

VkPipeline SceneMeshDrawer::buildPipeline(VkShaderModule vs, VkShaderModule fs, MeshKind kind, uint32_t rasterBits,
                                          const TargetFormat& target, const char* what, bool streams,
                                          const char* vsEntry, const char* fsEntry) {
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    if (streams) vertexInput(kind, bindings, attributes);

    const bool lines = (rasterBits & raster::kLines) != 0;
    const VkCullModeFlags cullMode = (rasterBits & (raster::kTwoSided | raster::kLines)) != 0
        ? VK_CULL_MODE_NONE
        : ((rasterBits & raster::kFrontCull) != 0 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
    std::vector<VkDynamicState> dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                           VK_DYNAMIC_STATE_DEPTH_BIAS};
    if (lines && wideLines_) dynamic.push_back(VK_DYNAMIC_STATE_LINE_WIDTH);

    SceneVkPipelineBuilder b;
    if (render::pipelineStatsEnabled()) {
        b.setLabel(std::string(what) + " kind " + std::to_string(static_cast<int>(kind)) +
                   (SceneTargets::isGBuffer(target) ? " gbuffer" : "") + " raster " +
                   std::to_string(rasterBits));
    }
    b.setShaderStages(vs, fs, vsEntry, fsEntry)
     .setVertexInput(bindings, attributes)
     .setInputTopology(lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
     .setPolygonMode(VK_POLYGON_MODE_FILL)
     .setCullMode(cullMode,
                  (rasterBits & raster::kMirrored) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE)
     .setTarget(target)
     .setDepthBias(true)
     .setDynamicStates(dynamic);
    if (rasterBits & raster::kCoverage) b.setAlphaToCoverage(true);
    if (!SceneTargets::isGBuffer(target)) {
        // A blended draw's layers (common/layers.bk): no attachment, its
        // records appended to its pixels', the opaque depth tested in the
        // stage.
        b.disableDepthTest();
    } else {
        // Every attachment is written: the G-buffer's by the G-buffer
        // variant, which a G-buffer target draws with.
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
        const int i = SceneTargets::isGBuffer(target) ? 1 : 0;
        const int c = (rasterBits & raster::kCuts) != 0 ? 1 : 0;
        const int v = static_cast<int>(draw.kind);
        VkShaderModule fs = builtinFs(f, i != 0, c != 0);
        if (!fs) return static_cast<VkPipeline>(VK_NULL_HANDLE);
        return buildPipeline(vs_[v], fs, draw.kind, rasterBits, target, "mesh", true, kVsEntries[v],
                             kFsEntries[f][i][c]);
    }, true, variant ^ raster::kCuts);
    return p;
}

SceneMeshDrawer::CustomProgram* SceneMeshDrawer::program(const CustomShaderState& cs, MeshKind kind) {
    const uint64_t reload = kernelHookReloadGeneration();
    const uint32_t variant = static_cast<uint32_t>(kind) | static_cast<uint32_t>(instrument()) << 8;
    if (!cs.drawn.is(customCache_, reload, variant)) {
        if (aside::refuse()) return nullptr;
        cs.drawn = {customCache_, reload, variant, programByKey(cs, kind)};
    }
    return static_cast<CustomProgram*>(cs.drawn.what);
}

SceneMeshDrawer::CustomProgram* SceneMeshDrawer::programByKey(const CustomShaderState& cs, MeshKind kind) {
    std::string probe = cs.key;
    probe += '\x1e';
    probe += static_cast<char>('0' + static_cast<int>(kind));
    probe += instrumentKey();
    if (const uint64_t rg = kernelHookReloadGeneration()) {
        probe += '\x1b';
        probe += std::to_string(rg);
    }
    auto it = custom_.find(probe);
    if (it != custom_.end()) return it->second->failed ? nullptr : it->second.get();
    std::string key = std::move(probe);

    auto prog = std::make_unique<CustomProgram>();
    std::string err;
    const auto target = shaderTarget(kind);
    KernelMeshHook hook;
    bool ok = compileKernelMeshHook(target, cs.module, cs.moduleFile, cs.modules, hook, err, cs.knobs, instrument());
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
            prog->fsProfile[2] = std::move(hook.fs.profileFunctions);
        } else {
            KernelHookStage bin;
            std::string stageErr;
            if (compileKernelMeshStage("mesh_gbuf_frag", bin, stageErr)) {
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
        const bool gbuffer = SceneTargets::isGBuffer(target);
        const bool cuts = (rasterBits & raster::kCuts) != 0;
        const auto st = shaderTarget(kind);
        VkShaderModule vs = prog.vs ? prog.vs : vsPassthrough_[static_cast<int>(st)];
        VkShaderModule fs = VK_NULL_HANDLE;
        const char* fsEntry = kFsEntries[0][gbuffer ? 1 : 0][cuts ? 1 : 0];
        if (!prog.fs) {
            fs = builtinFs(0, gbuffer, cuts);
            if (!fs) return VK_NULL_HANDLE;
        } else {
            if (!gbuffer || cuts) {
                if (prog.variantFailed) return VK_NULL_HANDLE;
                VkShaderModule& dst = gbuffer ? prog.fsCuts : (cuts ? prog.fsLayerCuts : prog.fsLayer);
                std::string& dstEntry =
                    gbuffer ? prog.fsCutsEntry : (cuts ? prog.fsLayerCutsEntry : prog.fsLayerEntry);
                if (!dst) {
                    KernelHookStage bin;
                    std::string err;
                    if (!compileKernelMeshHookFragment(draw.custom->module, draw.custom->moduleFile,
                                                       draw.custom->modules, prog.hasLight, gbuffer, cuts, bin,
                                                       err, draw.custom->knobs, instrument())) {
                        LOG_ERROR("SceneMeshDrawer: Failed compiling module variant: %s", err.c_str());
                        prog.variantFailed = true;
                        return VK_NULL_HANDLE;
                    }
                    dst = SceneVkShaderModule::create(device_, bin.spirv);
                    dstEntry = bin.entry;
                    prog.fsProfile[(gbuffer ? 2 : 0) | (cuts ? 1 : 0)] = std::move(bin.profileFunctions);
                }
                fs = dst;
                fsEntry = dstEntry.c_str();
            } else {
                fs = prog.fs;
                fsEntry = prog.fsEntry.c_str();
            }
        }
        return buildPipeline(vs, fs, kind, rasterBits, target, "custom mesh", true, prog.vsEntry.c_str(), fsEntry);
    }, instrument() == HookInstrument::None, rasterBits ^ raster::kCuts);
    // (While it builds, its sibling across the cut bit draws the same
    // surface, all of it or what the cut leaves: a node gaining or losing a
    // cut (a near clip, an alpha cutoff, a fade) keeps drawing, rather than
    // vanishing for the seconds a large hook's pipeline takes.)
    return p;
}

}  // namespace bro::scene::vk
