#include "scene/vulkan/draw/scene_vk_kernel_hook_internal.h"
#include "scene/vulkan/frame/scene_cpu_stalls.h"
#include "scene/debug_views.h"
#include "scene/kernel_source_scan.h"
#include "util/log.h"

#include <chrono>
#include <mutex>
#include <unordered_map>

namespace bro::scene::vk {

using namespace detail;

bool compileKernelMeshStage(const char* entry, KernelHookStage& out, std::string& err) {
    static std::mutex s_mu;
    static std::unordered_map<std::string, KernelHookStage> s_cache;
    const bool setB = shader_sets::compilingSetB();
    if (!setB) {
        std::lock_guard<std::mutex> lock(s_mu);
        auto it = s_cache.find(entry);
        if (it != s_cache.end()) {
            out = it->second;
            return true;
        }
    }
    const brokernel::CompileResult res = compileMeshEntry(entry, "module hook;\n", {});
    if (!takeStage(res, entry, out, err)) return false;
    if (!setB) {
        {
            std::lock_guard<std::mutex> lock(s_mu);
            s_cache.emplace(entry, out);
        }
        std::string e(entry);
        noteStageRecipe("draw/mesh_main.bk:" + e, out.spirv, [e](std::string* errOut) {
            KernelHookStage st;
            std::string localErr;
            if (!compileKernelMeshStage(e.c_str(), st, localErr)) {
                if (errOut) *errOut = std::move(localErr);
                return std::vector<uint32_t>{};
            }
            return st.spirv;
        });
    }
    return true;
}

bool compileKernelShadowStage(const char* entry, KernelHookStage& out, std::string& err) {
    static std::mutex s_mu;
    static std::unordered_map<std::string, KernelHookStage> s_cache;
    const bool setB = shader_sets::compilingSetB();
    if (!setB) {
        std::lock_guard<std::mutex> lock(s_mu);
        auto it = s_cache.find(entry);
        if (it != s_cache.end()) {
            out = it->second;
            return true;
        }
    }
    const brokernel::CompileResult res = compileShadowEntry(entry, "module hook;\n", {});
    if (!takeStage(res, entry, out, err)) return false;
    if (!setB) {
        {
            std::lock_guard<std::mutex> lock(s_mu);
            s_cache.emplace(entry, out);
        }
        std::string e(entry);
        noteStageRecipe("shadow/shadow.bk:" + e, out.spirv, [e](std::string* errOut) {
            KernelHookStage st;
            std::string localErr;
            if (!compileKernelShadowStage(e.c_str(), st, localErr)) {
                if (errOut) *errOut = std::move(localErr);
                return std::vector<uint32_t>{};
            }
            return st.spirv;
        });
    }
    return true;
}

void prewarmKernelMeshStages(std::span<const char* const> entries) {
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB() || entries.empty()) return;
    meshStagesBatch(entries, "module hook;\n", {});
}

void prewarmKernelShadowStages(std::span<const char* const> entries) {
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB() || entries.empty()) return;
    shadowStagesBatch(entries, "module hook;\n", {});
}

bool compileKernelStage(const char* file, const char* embedded, const char* entry, KernelHookStage& out,
                        std::string& err) {
    static std::mutex s_mu;
    static std::unordered_map<std::string, KernelHookStage> s_cache;
    const std::string key = std::string(file) + ":" + entry;
    const bool setB = shader_sets::compilingSetB();
    if (!setB) {
        std::lock_guard<std::mutex> lock(s_mu);
        auto it = s_cache.find(key);
        if (it != s_cache.end()) {
            out = it->second;
            return true;
        }
    }
    brokernel::Compiler compiler;
    registerCommonModules(compiler, {});
    registerMeshAuxModules(compiler);
    brokernel::CompileOptions opts;
    opts.entry_name = entry;
    opts.compile_cpu = false;
    opts.unchecked_indices = true;   // the engine's own source, all of it
    const double t0 = stalls::nowMs();
    const brokernel::CompileResult res = compiler.compile_source(engineSource(file, embedded), file, opts);
    stalls::noteKernelStage(stalls::nowMs() - t0);
    if (!takeStage(res, entry, out, err)) return false;
    if (!setB) {
        {
            std::lock_guard<std::mutex> lock(s_mu);
            s_cache.emplace(key, out);
        }
        std::string f(file);
        std::string emb(embedded ? embedded : "");
        std::string e(entry);
        noteStageRecipe(key, out.spirv, [f, emb, e](std::string* errOut) {
            KernelHookStage st;
            std::string localErr;
            if (!compileKernelStage(f.c_str(), emb.c_str(), e.c_str(), st, localErr)) {
                if (errOut) *errOut = std::move(localErr);
                return std::vector<uint32_t>{};
            }
            return st.spirv;
        });
    }
    return true;
}

VkShaderModule createKernelStageModule(VkDevice dev, const char* file, const char* embedded, const char* entry) {
    KernelHookStage stage;
    std::string err;
    if (!compileKernelStage(file, embedded, entry, stage, err)) {
        LOG_ERROR("createKernelStageModule(%s:%s): %s", file, entry, err.c_str());
        return VK_NULL_HANDLE;
    }
    return SceneVkShaderModule::create(dev, stage.spirv);
}

std::string voxelDagModuleSource() {
    return engineSource("common/voxeldag.bk", embeddedVoxelDagSrc());
}

bool compileKernelVoxelDagStage(const char* entry, KernelHookStage& out, std::string& err) {
    return compileKernelStage("draw/voxeldag_pass.bk", embeddedVoxelDagPassSrc(), entry, out, err);
}

uint64_t kernelHookReloadGeneration() {
    return reloadGeneration();
}

void bumpKernelHookReloadGeneration() {
    bumpReloadGeneration();
}

bool compileKernelVolumeHook(const std::string& module0, const std::string& file, const KernelHookModules& modules0,
                             KernelVolumeHook& out, std::string& err,
                             const KernelHookKnobs& knobs, HookInstrument instrument) {
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string& module = in.module;
    const KernelHookModules& modules = in.modules;
    if (!checkModuleNames(file, modules, err)) return false;
    const auto noteRecipes = [&] {
        if (shader_sets::compilingSetB() || instrument != HookInstrument::None) return;
        for (const bool nearPass : {false, true}) {
            if (nearPass && !out.medium) continue;
            const std::vector<uint32_t>& words = nearPass ? out.nearPass.spirv : out.main.spirv;
            if (words.empty()) continue;
            noteHookRecipe(file, nearPass ? "volume_near" : "volume_main", words,
                           [module0, file, modules0, knobs, nearPass](std::vector<uint32_t>& w, std::string& e) {
                               KernelVolumeHook h;
                               if (!compileKernelVolumeHook(module0, file, modules0, h, e, knobs, HookInstrument::None))
                                   return false;
                               w = nearPass ? h.nearPass.spirv : h.main.spirv;
                               return true;
                           });
        }
    };
    const std::string hook = debug_views::expand(module, "scene::debug_view()");
    out.medium = kernelSourceDefinesFn(hook, "medium");
    const std::string near = out.medium ? engineSource("draw/near_grid.bk", embeddedNearGridSrc())
                                        : engineSource("draw/near_none.bk", embeddedNearNoneSrc());
    const auto fail = [&] {
        err = file + ": " + err;
        return false;
    };
    const brokernel::CompileResult main =
        compileVolumeStage("draw/volume_main.bk", embeddedVolumeMainSrc(), "volume_main", near, hook, modules, knobs,
                           instrument);
    if (!takeStage(main, "volume_main", out.main, err)) return fail();
    out.probes.clear();
    for (const auto& p : main.probes) {
        out.probes.push_back({p.name, p.index, p.type.is_vector() ? p.type.dimension : 1u});
    }
    if (out.medium) {
        const brokernel::CompileResult nearPass =
            compileVolumeStage("draw/volume_near.bk", embeddedVolumeNearSrc(), "volume_near", near, hook, modules,
                               knobs, HookInstrument::None);
        if (!takeStage(nearPass, "volume_near", out.nearPass, err)) return fail();
        if (!out.iface.fromKernel({&main, &nearPass}, err)) return fail();
        noteRecipes();
        return true;
    }
    if (!out.iface.fromKernel({&main}, err)) return fail();
    noteRecipes();
    return true;
}

bool compileKernelMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module0,
                           const std::string& file, const KernelHookModules& modules0,
                           KernelMeshHook& out, std::string& err,
                           const KernelHookKnobs& knobs, HookInstrument instrument) {
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string& module = in.module;
    const KernelHookModules& modules = in.modules;
    if (!checkModuleNames(file, modules, err)) return false;
    const std::string hook0 = debug_views::expand(module, "scene::debug_view()");
    const auto fail = [&] {
        err = file + ": " + err;
        return false;
    };
    const auto expanded = expandedHook(hook0, file);
    if (!expanded->ok) {
        err = expanded->err;
        return fail();
    }
    const std::string& hook = expanded->hook;
    out.hasVertex = expanded->hasVertex;
    out.hasVertexPos = expanded->hasVertexPos;
    out.hasFragment = expanded->hasFragment;
    out.hasLight = expanded->hasLight;
    if (!out.hasVertex && !out.hasFragment) {
        err = "mesh module must define fn vertex and/or fn fragment";
        return fail();
    }
    if (out.hasLight && !out.hasFragment) {
        err = "mesh module's fn light requires fn fragment";
        return fail();
    }
    if (expanded->hasOpacity && !out.hasVertex) {
        err = "mesh module's fn opacity requires fn vertex";
        return fail();
    }
    brokernel::CompileResult vsRes;
    brokernel::CompileResult fsRes;
    if (out.hasVertex) {
        const char* vsEntry = vertexEntryForTarget(target);
        vsRes = compileMeshEntry(vsEntry, hook, modules, knobs, HookInstrument::None);
        if (!takeStage(vsRes, vsEntry, out.vs, err)) return fail();
    }
    out.probes.clear();
    if (out.hasFragment) {
        const char* fsEntry = fragmentEntry(out.hasLight, true, false);
        fsRes = compileMeshEntry(fsEntry, hook, modules, knobs, instrument);
        if (!takeStage(fsRes, fsEntry, out.fs, err)) return fail();
        for (const auto& p : fsRes.probes) {
            out.probes.push_back({p.name, p.index, p.type.is_vector() ? p.type.dimension : 1u});
        }
    }
    if (out.hasVertex && out.hasFragment) {
        if (!out.iface.fromKernel({&vsRes, &fsRes}, err)) return fail();
    } else if (out.hasVertex) {
        if (!out.iface.fromKernel({&vsRes}, err)) return fail();
    } else {
        if (!out.iface.fromKernel({&fsRes}, err)) return fail();
    }
    if (!shader_sets::compilingSetB() && instrument == HookInstrument::None) {
        for (const bool vertex : {true, false}) {
            if (vertex ? !out.hasVertex : !out.hasFragment) continue;
            noteHookRecipe(file, vertex ? "vertex" : "fragment", vertex ? out.vs.spirv : out.fs.spirv,
                           [target, module0, file, modules0, knobs, vertex](std::vector<uint32_t>& w, std::string& e) {
                               KernelMeshHook h;
                               if (!compileKernelMeshHook(target, module0, file, modules0, h, e, knobs,
                                                          HookInstrument::None))
                                   return false;
                               w = vertex ? h.vs.spirv : h.fs.spirv;
                               return true;
                           });
        }
    }
    return true;
}

bool compileKernelMeshHookFragment(const std::string& module0, const std::string& file,
                                   const KernelHookModules& modules0, bool hasLight, bool gbuffer, bool cuts,
                                   KernelHookStage& out, std::string& err,
                                   const KernelHookKnobs& knobs, HookInstrument instrument) {
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string& module = in.module;
    const KernelHookModules& modules = in.modules;
    const std::string hook0 = debug_views::expand(module, "scene::debug_view()");
    const auto expanded = expandedHook(hook0, file);
    if (!expanded->ok) {
        err = file + ": " + expanded->err;
        return false;
    }
    const std::string& hook = expanded->hook;
    const char* fsEntry = fragmentEntry(hasLight, gbuffer, cuts);
    const brokernel::CompileResult fsRes = compileMeshEntry(fsEntry, hook, modules, knobs, instrument);
    if (!takeStage(fsRes, fsEntry, out, err)) {
        err = file + ": " + err;
        return false;
    }
    if (!shader_sets::compilingSetB() && instrument == HookInstrument::None) {
        noteHookRecipe(file, fsEntry, out.spirv,
                       [module0, file, modules0, hasLight, gbuffer, cuts, knobs](std::vector<uint32_t>& w,
                                                                                 std::string& e) {
                           KernelHookStage st;
                           if (!compileKernelMeshHookFragment(module0, file, modules0, hasLight, gbuffer, cuts, st, e,
                                                              knobs, HookInstrument::None))
                               return false;
                           w = st.spirv;
                           return true;
                       });
    }
    return true;
}

bool compileKernelShadowHook(ShadowCaster caster, ShadowCut cut, bool fragment, const std::string& module0,
                             const std::string& file, const KernelHookModules& modules0,
                             KernelHookStage& out, std::string& err,
                             const KernelHookKnobs& knobs) {
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string& module = in.module;
    const KernelHookModules& modules = in.modules;
    const std::string hook0 = debug_views::expand(module, "scene::debug_view()");
    const auto expanded = expandedHook(hook0, file);
    if (!expanded->ok) {
        err = file + ": " + expanded->err;
        return false;
    }
    const std::string& hook = expanded->hook;
    const char* entry = fragment ? kShadowOpacityEntry : shadowEntry(caster, cut);
    const brokernel::CompileResult res = compileShadowEntry(entry, hook, modules, knobs);
    if (!takeStage(res, entry, out, err)) {
        err = file + ": " + err;
        return false;
    }
    if (!shader_sets::compilingSetB()) {
        noteHookRecipe(file, entry, out.spirv,
                       [caster, cut, fragment, module0, file, modules0, knobs](std::vector<uint32_t>& w, std::string& e) {
                           KernelHookStage st;
                           if (!compileKernelShadowHook(caster, cut, fragment, module0, file, modules0, st, e, knobs))
                               return false;
                           w = st.spirv;
                           return true;
                       });
    }
    return true;
}

namespace {

KernelHookReady readyWhenAll(std::vector<StageFuture> stages) {
    return [stages = std::move(stages)] {
        for (const StageFuture& f : stages) {
            if (f.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        }
        return true;
    };
}

} // namespace

KernelHookReady prepareKernelMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module0,
                                      const std::string& file, const KernelHookModules& modules0,
                                      const KernelHookKnobs& knobs) {
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) return [] { return true; };
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string hook0 = debug_views::expand(in.module, "scene::debug_view()");
    const auto expanded = expandedHook(hook0, file);
    if (!expanded->ok) return [] { return true; };
    const std::string& hook = expanded->hook;
    const KernelHookModules& modules = in.modules;
    const bool hasVertex = expanded->hasVertex;
    const bool hasVertexPos = expanded->hasVertexPos;
    const bool hasLight = expanded->hasLight;

    std::vector<StageFuture> stages;
    std::vector<const char*> meshEntries;
    std::vector<const char*> shadowEntries;
    if (hasVertex) {
        meshEntries.push_back(vertexEntryForTarget(target));
        const ShadowCaster caster = target == SceneRenderer::CustomShaderTarget::Skinned     ? ShadowCaster::Skinned
                                  : target == SceneRenderer::CustomShaderTarget::Instanced ? ShadowCaster::Instanced
                                                                                           : ShadowCaster::Static;
        if (hasVertexPos) shadowEntries.push_back(shadowEntry(caster, ShadowCut::None));
        if (expanded->hasOpacity) {
            shadowEntries.push_back(shadowEntry(caster, ShadowCut::Hook));
            shadowEntries.push_back(kShadowOpacityEntry);
        } else {
            shadowEntries.push_back(shadowEntry(caster, ShadowCut::Map));
        }
    }
    if (expanded->hasFragment) {
        meshEntries.push_back(fragmentEntry(hasLight, true, false));
        meshEntries.push_back(fragmentEntry(hasLight, true, true));
    }
    if (!meshEntries.empty()) {
        auto mf = meshStagesBatch(meshEntries, hook, modules, knobs, HookInstrument::None);
        stages.insert(stages.end(), mf.begin(), mf.end());
    }
    if (!shadowEntries.empty()) {
        auto sf = shadowStagesBatch(shadowEntries, hook, modules, knobs);
        stages.insert(stages.end(), sf.begin(), sf.end());
    }
    return readyWhenAll(std::move(stages));
}

KernelHookReady prepareKernelVolumeHook(const std::string& module0, const std::string& file,
                                        const KernelHookModules& modules0, const KernelHookKnobs& knobs) {
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) return [] { return true; };
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string hook = debug_views::expand(in.module, "scene::debug_view()");
    const bool medium = kernelSourceDefinesFn(hook, "medium");
    const std::string near = medium ? engineSource("draw/near_grid.bk", embeddedNearGridSrc())
                                    : engineSource("draw/near_none.bk", embeddedNearNoneSrc());
    std::vector<StageFuture> stages;
    stages.push_back(volumeStage("draw/volume_main.bk", embeddedVolumeMainSrc(), "volume_main", near, hook, in.modules,
                                 knobs, HookInstrument::None));
    if (medium) {
        stages.push_back(volumeStage("draw/volume_near.bk", embeddedVolumeNearSrc(), "volume_near", near, hook,
                                     in.modules, knobs, HookInstrument::None));
    }
    return readyWhenAll(std::move(stages));
}

void warmMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module, const std::string& file,
                  const KernelHookModules& modules, const KernelHookKnobs& knobs) {
    prepareKernelMeshHook(target, module, file, modules, knobs);
}

void waitForKernelStageCompiles() {
    waitAllStages();
}

} // namespace bro::scene::vk
