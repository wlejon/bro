#include "scene/vulkan/draw/scene_vk_kernel_hook_internal.h"
#include "scene/vulkan/frame/scene_cpu_stalls.h"
#include "scene/debug_views.h"
#include "scene/kernel_source_scan.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <chrono>
#include <mutex>
#include <unordered_map>

namespace bro::scene::vk {

using namespace detail;

bool compileKernelMeshStage(const char* entry, KernelHookStage& out, std::string& err) {
    static std::mutex s_mu;
    static std::unordered_map<std::string, KernelHookStage> s_cache;
    const bool setB = shader_sets::compilingSetB();
    const bool fromDisk = !shaderSourceDir().empty();
    const bool useCache = !setB && !fromDisk;
    if (useCache) {
        std::lock_guard<std::mutex> lock(s_mu);
        auto it = s_cache.find(entry);
        if (it != s_cache.end()) {
            out = it->second;
            return true;
        }
    }
    const brokernel::CompileResult res = compileMeshEntry(entry, "module hook;\n", {});
    if (!takeStage(res, entry, out, err)) return false;
    if (useCache) {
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
    const bool fromDisk = !shaderSourceDir().empty();
    const bool useCache = !setB && !fromDisk;
    if (useCache) {
        std::lock_guard<std::mutex> lock(s_mu);
        auto it = s_cache.find(entry);
        if (it != s_cache.end()) {
            out = it->second;
            return true;
        }
    }
    const brokernel::CompileResult res = compileShadowEntry(entry, "module hook;\n", {});
    if (!takeStage(res, entry, out, err)) return false;
    if (useCache) {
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

namespace {

// An engine stage (a file of the engine's own .bk and an entry of it), once:
// whoever asks first compiles it, here or on the compile pool
// (prefetchKernelStage), and whoever asks while it compiles waits for that.
struct EngineStage {
    bool ok = false;
    KernelHookStage stage;
    std::string err;
};
using EngineStageFuture = std::shared_future<std::shared_ptr<const EngineStage>>;

std::mutex s_engineMu;
std::unordered_map<std::string, EngineStageFuture> s_engineStages;

std::shared_ptr<const EngineStage> buildEngineStage(const std::string& file, const std::string& embedded,
                                                    const std::string& entry, bool recipe) {
    auto out = std::make_shared<EngineStage>();
    brokernel::Compiler compiler;
    registerCommonModules(compiler, {});
    registerMeshAuxModules(compiler);
    brokernel::CompileOptions opts;
    opts.entry_name = entry;
    opts.compile_cpu = false;
    opts.unchecked_indices = true;   // the engine's own source, all of it
    const double t0 = stalls::nowMs();
    const brokernel::CompileResult res =
        compiler.compile_source(engineSource(file.c_str(), embedded.c_str()), file, opts);
    const double ms = stalls::nowMs() - t0;
    pipeline_async::noteStageCompiled(ms);
    if (ms >= 500.0) LOG_INFO("scene stage compiled in %.0f ms: %s:%s", ms, file.c_str(), entry.c_str());
    out->ok = takeStage(res, entry.c_str(), out->stage, out->err);
    if (out->ok && recipe) {
        noteStageRecipe(file + ":" + entry, out->stage.spirv, [file, embedded, entry](std::string* errOut) {
            KernelHookStage st;
            std::string localErr;
            if (!compileKernelStage(file.c_str(), embedded.c_str(), entry.c_str(), st, localErr)) {
                if (errOut) *errOut = std::move(localErr);
                return std::vector<uint32_t>{};
            }
            return st.spirv;
        });
    }
    return out;
}

// The stage's future; begun now where nobody has asked for it yet, on the
// compile pool when `onPool` (and stage sources are not read from disk),
// else on this thread before returning.
EngineStageFuture engineStage(const char* file, const char* embedded, const char* entry, bool onPool) {
    std::string key = std::string(file) + ":" + entry;
    const bool fromDisk = !shaderSourceDir().empty();
    if (fromDisk) key += "#" + std::to_string(reloadGeneration());
    auto promise = std::make_shared<std::promise<std::shared_ptr<const EngineStage>>>();
    {
        std::lock_guard<std::mutex> lock(s_engineMu);
        if (auto it = s_engineStages.find(key); it != s_engineStages.end()) return it->second;
        EngineStageFuture f = promise->get_future().share();
        s_engineStages.emplace(key, f);
    }
    std::string f(file), emb(embedded ? embedded : ""), e(entry);
    if (onPool && !fromDisk) {
        pipeline_async::stageQueued();
        enqueueCompileTask([promise, f, emb, e] {
            struct Done {
                ~Done() { pipeline_async::stageDone(); }
            } done;
            promise->set_value(buildEngineStage(f, emb, e, true));
        });
    } else {
        const double t0 = stalls::nowMs();
        promise->set_value(buildEngineStage(f, emb, e, true));
        stalls::noteKernelStage(stalls::nowMs() - t0);
    }
    std::lock_guard<std::mutex> lock(s_engineMu);
    return s_engineStages.at(key);
}

}  // namespace

void prefetchKernelStage(const char* file, const char* embedded, const char* entry) {
    if (shader_sets::compilingSetB()) return;
    engineStage(file, embedded, entry, true);
}

bool kernelStageReady(const char* file, const char* embedded, const char* entry) {
    if (shader_sets::compilingSetB()) return true;
    const EngineStageFuture f = engineStage(file, embedded, entry, true);
    return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

bool compileKernelStage(const char* file, const char* embedded, const char* entry, KernelHookStage& out,
                        std::string& err) {
    if (shader_sets::compilingSetB()) {
        // (Set B's own compile, apart from set A's.)
        const auto r = buildEngineStage(file, embedded ? embedded : "", entry, false);
        out = r->stage;
        err = r->err;
        return r->ok;
    }
    const EngineStageFuture f = engineStage(file, embedded, entry, false);
    std::shared_ptr<const EngineStage> r;
    if (f.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        r = f.get();
    } else {
        // (The OS's messages only: a pass may ask in the middle of recording.)
        const double t0 = stalls::nowMs();
        r = util::waitPumping(f, util::PumpReason::GpuWait);
        stalls::noteKernelStage(stalls::nowMs() - t0);
    }
    out = r->stage;
    err = r->err;
    return r->ok;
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

bool compileKernelRtBakeHook(const std::string& module0, const std::string& file,
                             const KernelHookModules& modules0, const KernelHookKnobs& knobs,
                             KernelRtBakeHook& out, std::string& err) {
    static std::mutex s_mu;
    static std::unordered_map<std::string, KernelRtBakeHook> s_cache;

    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string hook0 = debug_views::expand(in.module, "scene::debug_view()");
    const auto expanded = expandedHook(hook0, file);
    if (!expanded->ok) {
        err = expanded->err;
        return false;
    }
    if (!expanded->hasVertex && !expanded->hasFragment) {
        err = "hook defines neither vertex nor fragment";
        return false;
    }

    std::string key = file + "\x1f" + expanded->hook + "\x1f" + std::to_string(reloadGeneration());
    for (const auto& [mn, ms] : in.modules) key += "\x1e" + mn + "\x1f" + ms;
    for (const auto& [kn, kv] : knobs) key += "\x1d" + kn + "=" + std::to_string(kv);

    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (auto it = s_cache.find(key); it != s_cache.end()) {
            out = it->second;
            return true;
        }
    }

    auto isIdentChar = [](char c) -> bool {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    auto mentionsIdent = [&](const std::string& src, std::string_view ident) -> bool {
        size_t i = 0;
        const size_t n = src.size();
        while (i < n) {
            if (i + 1 < n && src[i] == '/' && src[i + 1] == '/') {
                while (i < n && src[i] != '\n') ++i;
                continue;
            }
            if (i + 1 < n && src[i] == '/' && src[i + 1] == '*') {
                i += 2;
                while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
                i = std::min(n, i + 2);
                continue;
            }
            if (src[i] == '"') {
                ++i;
                while (i < n && src[i] != '"') {
                    if (src[i] == '\\' && i + 1 < n) ++i;
                    ++i;
                }
                if (i < n) ++i;
                continue;
            }
            if (i + ident.size() <= n && src.compare(i, ident.size(), ident) == 0 &&
                (i == 0 || !isIdentChar(src[i - 1])) &&
                (i + ident.size() == n || !isIdentChar(src[i + ident.size()]))) {
                return true;
            }
            ++i;
        }
        return false;
    };
    auto rewriteDiscardForCompute = [&](const std::string& src) -> std::string {
        // Insert shared discard flag helpers right after leading comments / module / import decls.
        size_t pos = 0;
        const size_t n = src.size();
        while (pos < n) {
            while (pos < n && (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r' || src[pos] == '\n')) ++pos;
            if (pos + 1 < n && src[pos] == '/' && src[pos + 1] == '/') {
                while (pos < n && src[pos] != '\n') ++pos;
                continue;
            }
            if (pos + 1 < n && src[pos] == '/' && src[pos + 1] == '*') {
                pos += 2;
                while (pos + 1 < n && !(src[pos] == '*' && src[pos + 1] == '/')) ++pos;
                pos = std::min(n, pos + 2);
                continue;
            }
            auto startsKw = [&](std::string_view kw) {
                return pos + kw.size() <= n && src.compare(pos, kw.size(), kw) == 0 &&
                       (pos + kw.size() == n || !isIdentChar(src[pos + kw.size()]));
            };
            if (startsKw("module") || startsKw("import")) {
                while (pos < n && src[pos] != ';') ++pos;
                if (pos < n) ++pos;
                continue;
            }
            break;
        }
        const std::string helpers =
            "\nshared var __rt_hook_discarded: array<u32, 64>;\n"
            "pub fn __rt_clear_discard() { __rt_hook_discarded[local_index()] = 0u; }\n"
            "pub fn __rt_was_discarded() -> bool { return __rt_hook_discarded[local_index()] != 0u; }\n"
            "fn __rt_do_discard() { __rt_hook_discarded[local_index()] = 1u; }\n";
        std::string withHelpers = src.substr(0, pos) + helpers + src.substr(pos);

        // Replace identifier `discard_fragment` -> `__rt_do_discard` outside comments/strings.
        std::string outStr;
        outStr.reserve(withHelpers.size() + 32);
        constexpr std::string_view kTarget = "discard_fragment";
        size_t i = 0;
        const size_t m = withHelpers.size();
        while (i < m) {
            if (i + 1 < m && withHelpers[i] == '/' && withHelpers[i + 1] == '/') {
                const size_t s = i;
                while (i < m && withHelpers[i] != '\n') ++i;
                outStr.append(withHelpers, s, i - s);
                continue;
            }
            if (i + 1 < m && withHelpers[i] == '/' && withHelpers[i + 1] == '*') {
                const size_t s = i;
                i += 2;
                while (i + 1 < m && !(withHelpers[i] == '*' && withHelpers[i + 1] == '/')) ++i;
                i = std::min(m, i + 2);
                outStr.append(withHelpers, s, i - s);
                continue;
            }
            if (withHelpers[i] == '"') {
                const size_t s = i++;
                while (i < m && withHelpers[i] != '"') {
                    if (withHelpers[i] == '\\' && i + 1 < m) ++i;
                    ++i;
                }
                if (i < m) ++i;
                outStr.append(withHelpers, s, i - s);
                continue;
            }
            if (i + kTarget.size() <= m && withHelpers.compare(i, kTarget.size(), kTarget) == 0 &&
                (i == 0 || !isIdentChar(withHelpers[i - 1])) &&
                (i + kTarget.size() == m || !isIdentChar(withHelpers[i + kTarget.size()]))) {
                outStr += "__rt_do_discard";
                i += kTarget.size();
                continue;
            }
            outStr.push_back(withHelpers[i++]);
        }
        return outStr;
    };

    const bool hasDiscard = mentionsIdent(expanded->hook, "discard_fragment");
    const bool usesVoxelCarve =
        mentionsIdent(expanded->hook, "is_carved_at") || mentionsIdent(expanded->hook, "is_carved_static_at");

    auto buildStage = [&](bool evalFrag, KernelHookStage& st, std::string& localErr) -> bool {
        const bool rewriteDiscard = evalFrag && hasDiscard;
        std::string src = R"(
import scene;
import lighting;
import mesh;
import hook;

@binding(3, 6) var rt_src_verts: read_buffer<vec4<f32>>;
@binding(3, 7) var rt_dst_verts: buffer<vec4<f32>>;
@binding(3, 8) var rt_rest_verts: read_buffer<vec4<f32>>;   // the mesh as made (a skinned one's source is as posed)

@kernel @workgroup_size(64, 1, 1)
fn rt_bake_hook_main(push: mesh::Push) {
    let vid = global_id_x() as u32;
    let max_verts = (rt_dst_verts.len() / 4) as u32;
    if vid >= max_verts { return; }
    let vb = (vid * 4u) as i32;
    let va = rt_src_verts[vb];
    let vbb = rt_src_verts[vb + 1];
    let vc = rt_src_verts[vb + 2];
    let vd = rt_src_verts[vb + 3];

    let in_pos = va.xyz;
    let in_normal = normalize(vec3<f32>(va.w, vbb.x, vbb.y) + vec3<f32>(0.0, 1e-6, 0.0));
    let in_uv = vbb.zw;
    let in_color = vc;
    let in_tangent = vd;

    let m3 = scene::mat3_from4(push.model);
    let inv_m3 = scene::inv3(m3);
    let wp0 = scene::mul4(push.model, vec4<f32>(in_pos, 1.0)).xyz;
    let pos0 = in_pos + scene::mul3(inv_m3, scene::wind_delta(wp0, in_color.x * push.extra.z));
    let wp_in = scene::mul4(push.model, vec4<f32>(pos0, 1.0)).xyz;

    let v_in = mesh::Vertex {
        pos: pos0,
        rest: rt_rest_verts[vb].xyz,
        normal: in_normal,
        uv: in_uv,
        color: in_color,
        tangent: in_tangent,
        bitangent: vec3<f32>(0.0),
        world_pos: wp_in,
        cam_dist: length(wp_in),
        pixel: vec2<f32>(0.0),
        vertex_index: vid as i32,
        instance_index: 0,
        instance_color: vec4<f32>(1.0),
        model: push.model,
        wind_mask: push.extra.z,
        v0: vec4<f32>(0.0),
        v1: vec4<f32>(0.0),
        v2: vec4<f32>(0.0),
        v3: vec4<f32>(0.0),
        v4: vec4<f32>(0.0),
        v5: vec4<f32>(0.0),
        vi: vec4<i32>(0),
        time: scene::camera.wind_params.x,
        before: false,
    };
)";
        if (expanded->hasVertex) {
            src += "    let v = hook::vertex(v_in);\n";
        } else {
            src += "    let v = v_in;\n";
        }
        src += "    let out_pos = v.pos;\n";
        src += "    let out_n = normalize(v.normal + vec3<f32>(0.0, 1e-6, 0.0));\n";
        src += "    var out_col = v.color;\n";
        if (evalFrag) {
            src += R"(
    let wp_out = scene::mul4(push.model, vec4<f32>(out_pos, 1.0)).xyz;
    let wn_out = normalize(scene::mul3(scene::transpose3(inv_m3), out_n) + vec3<f32>(0.0, 1e-6, 0.0));
    let wt_out = normalize(scene::mul3(m3, in_tangent.xyz) + vec3<f32>(1e-6, 0.0, 0.0));
    let wb_out = cross(wn_out, wt_out) * in_tangent.w;
    let v_frag = mesh::Vertex {
        pos: out_pos,
        rest: wp_out,
        normal: wn_out,
        uv: v.uv,
        color: v.color,
        tangent: vec4<f32>(wt_out, in_tangent.w),
        bitangent: wb_out,
        world_pos: wp_out,
        cam_dist: length(wp_out),
        pixel: vec2<f32>(0.0),
        vertex_index: vid as i32,
        instance_index: 0,
        instance_color: vec4<f32>(1.0),
        model: push.model,
        wind_mask: push.extra.z,
        v0: v.v0,
        v1: v.v1,
        v2: v.v2,
        v3: v.v3,
        v4: v.v4,
        v5: v.v5,
        vi: v.vi,
        time: scene::camera.wind_params.x,
        before: false,
    };
    let s0 = mesh::Surface {
        base_color: push.base_color.xyz,
        normal: wn_out,
        metallic: push.pbr_params.x,
        roughness: push.pbr_params.y,
        emissive: push.emissive.xyz * push.emissive.w,
        alpha: push.base_color.w,
        sun_visibility: 1.0,
        sky_visibility: 1.0,
        sky_normal: wn_out,
        occluder_sun: 1.0,
        sun_diffuse: 1.0,
        to_sun: vec3<f32>(0.0, 1.0, 0.0),
        debug: vec4<f32>(0.0),
        leaf: 0.0,
        subsurface: push.extra.y,
        specular: 1.0,
        glint: 0.0,
        snow: 1.0,
    };
)";
            if (rewriteDiscard) {
                src += "    hook::__rt_clear_discard();\n";
                src += "    let s_out = hook::fragment(v_frag, s0);\n";
                src += "    let __rt_alpha = select(hook::__rt_was_discarded(), 0.0, clamp(s_out.alpha, 0.0, 1.0));\n";
                src += "    out_col = vec4<f32>(clamp(s_out.base_color, vec3<f32>(0.0), vec3<f32>(1.0)), __rt_alpha);\n";
            } else {
                src += "    let s_out = hook::fragment(v_frag, s0);\n";
                src += "    out_col = vec4<f32>(clamp(s_out.base_color, vec3<f32>(0.0), vec3<f32>(1.0)), clamp(s_out.alpha, 0.0, 1.0));\n";
            }
            // (The light it sends on, in the tangent's place, which rays do
            // not read: none from a glint.)
            src += "    let sent = select(s_out.glint > 0.5, vec3<f32>(0.0), max(s_out.emissive, vec3<f32>(0.0)));\n";
            src += "    let out_extra = vec4<f32>(sent, 1.0);\n";
        } else {
            src += "    let out_extra = in_tangent;\n";
        }
        src += R"(
    rt_dst_verts[vb] = vec4<f32>(out_pos.x, out_pos.y, out_pos.z, out_n.x);
    rt_dst_verts[vb + 1] = vec4<f32>(out_n.y, out_n.z, v.uv.x, v.uv.y);
    rt_dst_verts[vb + 2] = out_col;
    rt_dst_verts[vb + 3] = out_extra;
}
)";
        brokernel::Compiler compiler;
        // (A fragment run in a compute pass: the hook's and its modules'
        // derivatives and the like stood in for.)
        KernelHookModules modules = in.modules;
        std::string hook = rewriteDiscard ? rewriteDiscardForCompute(expanded->hook) : expanded->hook;
        if (evalFrag) {
            for (auto& [mn, ms] : modules) ms = kernelSourceForCompute(ms);
            hook = kernelSourceForCompute(hook);
        }
        registerCommonModules(compiler, modules);
        registerMeshHookModules(compiler);
        compiler.register_module("hook", hook);

        brokernel::CompileOptions copts;
        copts.entry_name = "rt_bake_hook_main";
        copts.compile_cpu = false;
        copts.compile_all_functions = false;
        copts.default_stage = brokernel::Stage::Compute;
        for (const auto& [kn, kv] : knobs) {
            copts.knob_overrides[kn] = brokernel::ConstValue::from_f32(static_cast<float>(kv));
        }
        brokernel::CompileResult res = compiler.compile_source(src, "rt/rt_bake_hook.bk", copts);
        // A hook that writes a buffer or image of its own (set 4) is not run
        // for rays: the bake would write into it too, from every vertex.
        for (const auto& r : res.resources) {
            const bool writable = (r.type.kind == brokernel::TypeKind::Buffer ||
                                   r.type.kind == brokernel::TypeKind::Image) &&
                                  r.type.access != brokernel::AccessMode::Read;
            if (r.set == 4 && writable) {
                localErr = "it writes its '" + r.name + "', as a bake for rays would too";
                return false;
            }
        }
        return takeStage(res, "rt_bake_hook_main", st, localErr);
    };

    KernelRtBakeHook result{};
    bool ok = false;
    if (expanded->hasFragment) {
        std::string fragErr;
        if (buildStage(true, result.stage, fragErr)) {
            result.bakesFragmentColor = true;
            result.hasFragmentDiscard = hasDiscard;
            result.usesVoxelCarve = hasDiscard && usesVoxelCarve;
            ok = true;
        } else if (expanded->hasVertex) {
            // (Rays then see the mesh's vertex colour as its colour, which a
            // hook's vertices often hold codes in: say why.)
            LOG_WARN("rt hook bake: '%s' fragment not baked, rays see its vertex colour: %s", file.c_str(),
                     fragErr.c_str());
            ok = buildStage(false, result.stage, err);
            result.bakesFragmentColor = false;
            result.usesVoxelCarve = hasDiscard && usesVoxelCarve;
        } else {
            err = fragErr;
        }
    } else {
        ok = buildStage(false, result.stage, err);
        result.bakesFragmentColor = false;
    }
    if (!ok) return false;

    {
        std::lock_guard<std::mutex> lock(s_mu);
        if (s_cache.size() >= 128) s_cache.clear();
        s_cache.emplace(std::move(key), result);
    }
    out = std::move(result);
    return true;
}

} // namespace bro::scene::vk
