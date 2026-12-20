#include "scene/vulkan/draw/scene_vk_kernel_hook_internal.h"
#include "scene/debug_views.h"
#include "scene/kernel_source_scan.h"
#include "tilecache/tiles_module.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>

#include "wind.bk.src.h"
#include "scene.bk.src.h"
#include "atmosphere.bk.src.h"
#include "local_lighting.bk.src.h"
#include "lighting_helpers.bk.src.h"
#include "lighting.bk.src.h"
#include "ambient.bk.src.h"
#include "sun_shaft.bk.src.h"
#include "gbuffer.bk.src.h"
#include "layers.bk.src.h"
#include "splats.bk.src.h"
#include "pyramid.bk.src.h"
#include "custom.bk.src.h"
#include "impostor.bk.src.h"
#include "vegetation.bk.src.h"
#include "procedural.bk.src.h"
#include "bark.bk.src.h"
#include "mesh.bk.src.h"
#include "mesh_main.bk.src.h"
#include "shadow.bk.src.h"
#include "volume.bk.src.h"
#include "volume_main.bk.src.h"
#include "volume_near.bk.src.h"
#include "near_grid.bk.src.h"
#include "near_none.bk.src.h"
#include "voxeldag.bk.src.h"
#include "voxeldag_pass.bk.src.h"
#include "rt_common.bk.src.h"

namespace bro::scene::vk {

const char* buildShaderSourceDir() {
    return BRO_SCENE_SHADER_SOURCE_DIR "/";
}

const std::string& shaderSourceDir() {
    static const std::string s_dir = []() -> std::string {
        const char* env = std::getenv("BRO_SCENE_SHADER_SOURCE");
        if (!env || !*env || std::strcmp(env, "0") == 0) return {};
        std::string dir = std::strcmp(env, "1") == 0 ? std::string(BRO_SCENE_SHADER_SOURCE_DIR) : std::string(env);
        for (char& c : dir)
            if (c == '\\') c = '/';
        if (!dir.empty() && dir.back() != '/') dir += '/';
        if (!std::ifstream(dir + "common/scene.bk")) {
            LOG_WARN("BRO_SCENE_SHADER_SOURCE=%s holds no common/scene.bk; using embedded shaders", env);
            return {};
        }
        LOG_INFO("Scene shaders: compiling from %s", dir.c_str());
        return dir;
    }();
    return s_dir;
}

std::string shaderSource(const char* fileName, const char* embedded) {
    const bool setB = shader_sets::compilingSetB();
    if (setB) {
        const auto& given = shader_sets::setBSources();
        if (auto it = given.find(fileName); it != given.end()) return it->second;
    }
    const std::string& dir = setB && !shader_sets::setBSourceDir().empty() ? shader_sets::setBSourceDir()
                                                                         : shaderSourceDir();
    if (!dir.empty()) {
        std::ifstream f(dir + fileName);
        if (f) {
            std::ostringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }
        LOG_WARN("BRO_SCENE_SHADER_SOURCE: cannot open %s%s; using embedded copy", dir.c_str(), fileName);
    }
    return embedded ? std::string(embedded) : std::string();
}

namespace detail {

std::string engineSource(const char* file, const char* embedded) {
    return shaderSource(file, embedded);
}

constexpr const char* kEngineModules[] = {
    "wind", "scene", "atmosphere", "local_lighting", "lighting_helpers", "lighting", "ambient", "sun_shaft", "gbuffer",
    "layers", "custom",
    "volume", "near", "vegetation", "procedural", "bark", "mesh", "hook", "voxeldag", "impostor", "rt_common"
};

bool checkModuleNames(const std::string& file, const KernelHookModules& modules, std::string& err) {
    for (const auto& m : modules) {
        for (const char* name : kEngineModules) {
            if (m.first != name) continue;
            err = file + ": module '" + m.first + "' is the engine's";
            return false;
        }
    }
    return true;
}

std::atomic<uint64_t> s_reloadGeneration{0};

uint64_t reloadGeneration() { return s_reloadGeneration.load(std::memory_order_relaxed); }
void bumpReloadGeneration() { s_reloadGeneration.fetch_add(1, std::memory_order_relaxed); }

void applyCompileOptions(brokernel::CompileOptions& opts, const KernelHookKnobs& knobs, HookInstrument instrument) {
    for (const auto& [name, val] : knobs) {
        opts.knob_overrides[name] = brokernel::ConstValue::from_f64(val);
    }
    if (instrument == HookInstrument::Probes) {
        opts.enable_probes = true;
        opts.enable_fragment_probes = true;
    } else if (instrument == HookInstrument::Profile) {
        opts.profile = true;
    }
}

void registerCommonModules(brokernel::Compiler& compiler, const KernelHookModules& modules) {
    compiler.register_module("tiles", bro::tilecache::tilesModuleSource());
    compiler.register_module("voxeldag", engineSource("common/voxeldag.bk", kBkVoxelDagSrc));
    for (const auto& [name, source] : modules) compiler.register_module(name, source);
    compiler.register_module("wind", engineSource("common/wind.bk", kBkWindSrc));
    compiler.register_module("scene", engineSource("common/scene.bk", kBkSceneSrc));
    compiler.register_module("atmosphere", engineSource("common/atmosphere.bk", kBkAtmosphereSrc));
    compiler.register_module("local_lighting", engineSource("common/local_lighting.bk", kBkLocalLightingSrc));
    compiler.register_module("lighting_helpers", engineSource("common/lighting_helpers.bk", kBkLightingHelpersSrc));
    compiler.register_module("lighting", engineSource("common/lighting.bk", kBkLightingSrc));
    compiler.register_module("ambient", engineSource("common/ambient.bk", kBkAmbientSrc));
    compiler.register_module("sun_shaft", engineSource("common/sun_shaft.bk", kBkSunShaftSrc));
    compiler.register_module("gbuffer", engineSource("common/gbuffer.bk", kBkGBufferSrc));
    compiler.register_module("layers", engineSource("common/layers.bk", kBkLayersSrc));
    compiler.register_module("splats", engineSource("common/splats.bk", kBkSplatsSrc));
    compiler.register_module("pyramid", engineSource("common/pyramid.bk", kBkPyramidSrc));
    compiler.register_module("custom", engineSource("common/custom.bk", kBkCustomSrc));
    compiler.register_module("impostor", engineSource("common/impostor.bk", kBkImpostorSrc));
    compiler.register_module("rt_common", engineSource("rt/rt_common.bk", kBkRtCommonSrc));
    compiler.set_module_resolver([](std::string_view name) { return brokernel::ModuleRegistry::resolve_default(name); });
}

void registerMeshAuxModules(brokernel::Compiler& compiler) {
    compiler.register_module("vegetation", engineSource("common/vegetation.bk", kBkVegetationSrc));
    compiler.register_module("procedural", engineSource("common/procedural.bk", kBkProceduralSrc));
}

void registerMeshHookModules(brokernel::Compiler& compiler) {
    registerMeshAuxModules(compiler);
    compiler.register_module("bark", engineSource("draw/bark.bk", kBkBarkSrc));
    compiler.register_module("mesh", engineSource("draw/mesh.bk", kBkMeshSrc));
}

KernelHookModules resolveHookModulesNow(const std::string& hook, const KernelHookModules& modules,
                                        std::vector<std::string>* unresolved = nullptr) {
    KernelHookModules out = modules;
    auto hasMod = [&](const std::string& name) {
        if (name == "tiles") return true;
        for (const char* eng : kEngineModules) {
            if (name == eng) return true;
        }
        for (const auto& [k, _] : out) {
            if (k == name) return true;
        }
        return false;
    };
    std::vector<std::string> queue;
    queue.push_back(hook);
    for (const auto& [_, src] : modules) queue.push_back(src);
    while (!queue.empty()) {
        std::string cur = std::move(queue.back());
        queue.pop_back();
        for (std::string& imp : kernelSourceImports(cur)) {
            if (hasMod(imp)) continue;
            if (auto resolved = brokernel::ModuleRegistry::resolve_default(imp)) {
                out.emplace_back(std::move(imp), *resolved);
                queue.push_back(*resolved);
            } else if (unresolved) {
                unresolved->push_back(std::move(imp));
            }
        }
    }
    return out;
}

std::shared_ptr<const ExpandedHook> expandedHook(const std::string& hook0, const std::string& file) {
    std::string key = file;
    key += '\x1f';
    key += hook0;
    static std::mutex mu;
    static std::unordered_map<std::string, std::shared_ptr<const ExpandedHook>> seen;
    {
        std::lock_guard<std::mutex> lock(mu);
        if (auto it = seen.find(key); it != seen.end()) return it->second;
    }
    auto e = std::make_shared<ExpandedHook>();
    e->ok = expandMeshHookVaryings(hook0, file, e->hook, e->err);
    if (e->ok) {
        e->hasVertex = kernelSourceDefinesFn(e->hook, "vertex");
        e->hasVertexPos = e->hasVertex && kernelSourceModifiesVertexPos(hook0);
        e->hasFragment = kernelSourceDefinesFn(e->hook, "fragment");
        e->hasLight = kernelSourceDefinesFn(e->hook, "light");
        e->hasOpacity = kernelSourceDefinesFn(e->hook, "opacity");
    }
    std::lock_guard<std::mutex> lock(mu);
    if (seen.size() >= 256) seen.clear();
    seen.emplace(std::move(key), e);
    return e;
}

struct ResolvedHookModules {
    KernelHookModules out;
    size_t given = 0;
    std::vector<std::string> unresolved;
};

KernelHookModules resolveHookModules(const std::string& hook, const KernelHookModules& modules) {
    std::string key = hook;
    for (const auto& [name, source] : modules) {
        key += '\x1e';
        key += name;
        key += '\x1f';
        key += source;
    }
    static std::mutex mu;
    static std::unordered_map<std::string, std::shared_ptr<const ResolvedHookModules>> seen;
    std::shared_ptr<const ResolvedHookModules> hit;
    {
        std::lock_guard<std::mutex> lock(mu);
        if (auto it = seen.find(key); it != seen.end()) hit = it->second;
    }
    if (hit) {
        bool current = true;
        for (size_t i = hit->given; current && i < hit->out.size(); i++) {
            const auto resolved = brokernel::ModuleRegistry::resolve_default(hit->out[i].first);
            current = resolved && *resolved == hit->out[i].second;
        }
        for (size_t i = 0; current && i < hit->unresolved.size(); i++) {
            current = !brokernel::ModuleRegistry::resolve_default(hit->unresolved[i]);
        }
        if (current) return hit->out;
    }
    auto r = std::make_shared<ResolvedHookModules>();
    r->given = modules.size();
    r->out = resolveHookModulesNow(hook, modules, &r->unresolved);
    std::lock_guard<std::mutex> lock(mu);
    if (seen.size() >= 256) seen.clear();
    seen[std::move(key)] = r;
    return r->out;
}

constexpr size_t kMaxStages = 256;

std::string stageKey(const char* stageFile, const char* entry, const std::string& near, const std::string& hook,
                     const KernelHookModules& modules, const KernelHookKnobs& knobs = {},
                     HookInstrument instrument = HookInstrument::None) {
    std::string key = stageFile;
    for (const char* s : {entry, near.c_str(), hook.c_str()}) {
        key += '\x1f';
        key += s;
    }
    for (const auto& [name, source] : modules) {
        key += '\x1e';
        key += name;
        key += '\x1f';
        key += source;
    }
    for (const auto& [kname, kval] : knobs) {
        key += '\x1d';
        key += kname;
        key += '=';
        key += std::to_string(kval);
    }
    if (instrument == HookInstrument::Probes) key += "\x1cprobe";
    if (instrument == HookInstrument::Profile) key += "\x1cprofile";
    const uint64_t rgen = s_reloadGeneration.load(std::memory_order_relaxed);
    if (rgen != 0) {
        key += "\x1b" + std::to_string(rgen);
    }
    return key;
}

std::mutex s_stageMu;
std::unordered_map<std::string, StageFuture> s_stages;

StageFuture stageFuture(std::string key, std::function<brokernel::CompileResult()> compile) {
    std::string tag = key.substr(0, key.find('\x1e'));
    for (char& ch : tag)
        if (ch == '\x1f') ch = ' ';
    if (const size_t nl = tag.find('\n'); nl != std::string::npos) tag.resize(nl);
    if (tag.size() > 120) tag.resize(120);
    const auto run = [compile, tag] {
        const auto t0 = std::chrono::steady_clock::now();
        auto r = std::make_shared<const brokernel::CompileResult>(compile());
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        pipeline_async::noteStageCompiled(ms);
        if (ms >= 500.0) LOG_INFO("scene stage compiled in %.0f ms: %s", ms, tag.c_str());
        return r;
    };
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) {
        std::promise<StageResult> p;
        p.set_value(run());
        return p.get_future().share();
    }
    std::lock_guard<std::mutex> lock(s_stageMu);
    if (auto it = s_stages.find(key); it != s_stages.end()) return it->second;
    if (s_stages.size() >= kMaxStages) {
        for (auto it = s_stages.begin(); it != s_stages.end();) {
            const bool done = it->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            it = done ? s_stages.erase(it) : std::next(it);
        }
    }
    auto promise = std::make_shared<std::promise<StageResult>>();
    StageFuture f = promise->get_future().share();
    pipeline_async::stageQueued();
    enqueueCompileTask([run, promise] {
        struct Done {
            ~Done() { pipeline_async::stageDone(); }
        } done;
        promise->set_value(run());
    });
    s_stages.emplace(std::move(key), f);
    return f;
}

brokernel::CompileResult buildVolumeStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                                          const std::string& near, const std::string& hook,
                                          const KernelHookModules& modules,
                                          const KernelHookKnobs& knobs = {},
                                          HookInstrument instrument = HookInstrument::None) {
    brokernel::Compiler compiler;
    registerCommonModules(compiler, modules);
    compiler.register_module("volume", engineSource("draw/volume.bk", kBkVolumeSrc));
    compiler.register_module("near", near);
    compiler.register_module("hook", hook);
    brokernel::CompileOptions opts;
    opts.entry_name = entry;
    opts.compile_cpu = false;
    applyCompileOptions(opts, knobs, instrument);
    return compiler.compile_source(engineSource(stageFile, stageEmbedded), stageFile, opts);
}

StageFuture volumeStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                        const std::string& near, const std::string& hook, const KernelHookModules& modules,
                        const KernelHookKnobs& knobs, HookInstrument instrument) {
    const KernelHookModules resolved = resolveHookModules(hook, modules);
    return stageFuture(stageKey(stageFile, entry, near, hook, resolved, knobs, instrument),
                       [=] { return buildVolumeStage(stageFile, stageEmbedded, entry, near, hook, resolved, knobs, instrument); });
}

brokernel::CompileResult compileVolumeStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                                            const std::string& near, const std::string& hook,
                                            const KernelHookModules& modules,
                                            const KernelHookKnobs& knobs, HookInstrument instrument) {
    const StageFuture f = volumeStage(stageFile, stageEmbedded, entry, near, hook, modules, knobs, instrument);
    return *util::waitPumping(f);
}

brokernel::CompileResult buildMeshOrShadowEntries(const char* stageFile, const char* stageEmbedded,
                                                  const std::vector<std::string>& entries,
                                                  const std::string& hook, const KernelHookModules& modules,
                                                  const KernelHookKnobs& knobs = {},
                                                  HookInstrument instrument = HookInstrument::None) {
    brokernel::Compiler compiler;
    registerCommonModules(compiler, modules);
    compiler.register_module("vegetation", engineSource("common/vegetation.bk", kBkVegetationSrc));
    compiler.register_module("procedural", engineSource("common/procedural.bk", kBkProceduralSrc));
    compiler.register_module("bark", engineSource("draw/bark.bk", kBkBarkSrc));
    compiler.register_module("mesh", engineSource("draw/mesh.bk", kBkMeshSrc));
    compiler.register_module("hook", hook);
    brokernel::CompileOptions opts;
    if (entries.size() == 1) opts.entry_name = entries[0];
    else opts.entry_names = entries;
    opts.compile_cpu = false;
    // With a hook of the app's, every index is checked, the engine's modules'
    // too: the hook may call them with any.
    opts.unchecked_indices = modules.empty() && hook == "module hook;\n";
    applyCompileOptions(opts, knobs, instrument);
    return compiler.compile_source(engineSource(stageFile, stageEmbedded), stageFile, opts);
}

StageFuture meshOrShadowStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                              const std::string& hook, const KernelHookModules& modules,
                              const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    const KernelHookModules resolved = resolveHookModules(hook, modules);
    std::vector<std::string> one{entry};
    return stageFuture(stageKey(stageFile, entry, std::string(), hook, resolved, knobs, instrument),
                       [=] { return buildMeshOrShadowEntries(stageFile, stageEmbedded, one, hook, resolved, knobs, instrument); });
}

std::vector<StageFuture> meshOrShadowStagesBatch(const char* stageFile, const char* stageEmbedded,
                                                 std::span<const char* const> entries,
                                                 const std::string& hook, const KernelHookModules& modules,
                                                 const KernelHookKnobs& knobs = {},
                                                 HookInstrument instrument = HookInstrument::None) {
    std::vector<StageFuture> out;
    if (entries.empty()) return out;
    if (entries.size() == 1 || !shaderSourceDir().empty() || shader_sets::compilingSetB()) {
        out.reserve(entries.size());
        for (const char* e : entries) {
            out.push_back(meshOrShadowStage(stageFile, stageEmbedded, e, hook, modules, knobs, instrument));
        }
        return out;
    }
    const KernelHookModules resolved = resolveHookModules(hook, modules);
    std::vector<std::string> missingEntries;
    std::vector<std::shared_ptr<std::promise<StageResult>>> missingPromises;
    out.reserve(entries.size());
    {
        std::lock_guard<std::mutex> lock(s_stageMu);
        if (s_stages.size() >= kMaxStages) {
            for (auto it = s_stages.begin(); it != s_stages.end();) {
                const bool done = it->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                it = done ? s_stages.erase(it) : std::next(it);
            }
        }
        for (const char* entry : entries) {
            std::string key = stageKey(stageFile, entry, std::string(), hook, resolved, knobs, instrument);
            if (auto it = s_stages.find(key); it != s_stages.end()) {
                out.push_back(it->second);
                continue;
            }
            auto promise = std::make_shared<std::promise<StageResult>>();
            StageFuture f = promise->get_future().share();
            s_stages.emplace(std::move(key), f);
            out.push_back(std::move(f));
            missingEntries.emplace_back(entry);
            missingPromises.push_back(std::move(promise));
        }
    }
    if (!missingEntries.empty()) {
        std::string tag = std::string(stageFile) + " [" + std::to_string(missingEntries.size()) + " entries]";
        pipeline_async::stageQueued();
        enqueueCompileTask([stageFile, stageEmbedded, missingEntries = std::move(missingEntries),
                            missingPromises = std::move(missingPromises), hook, resolved, knobs, instrument, tag] {
            struct Done {
                ~Done() { pipeline_async::stageDone(); }
            } done;
            const auto t0 = std::chrono::steady_clock::now();
            auto r = std::make_shared<const brokernel::CompileResult>(
                buildMeshOrShadowEntries(stageFile, stageEmbedded, missingEntries, hook, resolved, knobs, instrument));
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            pipeline_async::noteStageCompiled(ms);
            if (ms >= 500.0) LOG_INFO("scene batch compiled in %.0f ms: %s", ms, tag.c_str());
            for (auto& p : missingPromises) p->set_value(r);
        });
    }
    return out;
}

StageFuture meshStage(const char* entry, const std::string& hook, const KernelHookModules& modules,
                      const KernelHookKnobs& knobs, HookInstrument instrument) {
    return meshOrShadowStage("draw/mesh_main.bk", kBkMeshMainSrc, entry, hook, modules, knobs, instrument);
}

StageFuture shadowStage(const char* entry, const std::string& hook, const KernelHookModules& modules,
                        const KernelHookKnobs& knobs) {
    return meshOrShadowStage("shadow/shadow.bk", kBkShadowSrc, entry, hook, modules, knobs, HookInstrument::None);
}

std::vector<StageFuture> meshStagesBatch(std::span<const char* const> entries, const std::string& hook,
                                         const KernelHookModules& modules, const KernelHookKnobs& knobs,
                                         HookInstrument instrument) {
    return meshOrShadowStagesBatch("draw/mesh_main.bk", kBkMeshMainSrc, entries, hook, modules, knobs, instrument);
}

std::vector<StageFuture> shadowStagesBatch(std::span<const char* const> entries, const std::string& hook,
                                           const KernelHookModules& modules, const KernelHookKnobs& knobs) {
    return meshOrShadowStagesBatch("shadow/shadow.bk", kBkShadowSrc, entries, hook, modules, knobs,
                                   HookInstrument::None);
}

brokernel::CompileResult compileMeshEntry(const char* entry, const std::string& hook,
                                          const KernelHookModules& modules,
                                          const KernelHookKnobs& knobs, HookInstrument instrument) {
    const StageFuture f = meshStage(entry, hook, modules, knobs, instrument);
    return *util::waitPumping(f);
}

brokernel::CompileResult compileShadowEntry(const char* entry, const std::string& hook,
                                            const KernelHookModules& modules,
                                            const KernelHookKnobs& knobs) {
    const StageFuture f = shadowStage(entry, hook, modules, knobs);
    return *util::waitPumping(f);
}

void dumpStage(const KernelHookStage& stage) {
    static const std::string s_dir = [] {
        const char* v = std::getenv("BRO_KERNEL_SPIRV_DUMP");
        return std::string(v ? v : "");
    }();
    if (s_dir.empty()) return;
    uint64_t h = 1469598103934665603ull;
    for (uint32_t w : stage.spirv) h = (h ^ w) * 1099511628211ull;
    char name[32];
    std::snprintf(name, sizeof name, ".%016llx.spv", (unsigned long long)h);
    std::error_code ec;
    std::filesystem::create_directories(s_dir, ec);
    std::ofstream f(s_dir + "/" + stage.entry + name, std::ios::binary);
    f.write(reinterpret_cast<const char*>(stage.spirv.data()), std::streamsize(stage.spirv.size() * 4));
}

bool takeStage(const brokernel::CompileResult& result, const char* entry, KernelHookStage& out, std::string& err) {
    if (!result.ok) {
        err = result.error_message();
        return false;
    }
    const brokernel::CompiledKernel* k = result.find_kernel(entry);
    if (!k || k->spirv.words.empty()) {
        err = std::string("no SPIR-V for ") + entry;
        return false;
    }
    out.spirv = k->spirv.words;
    out.entry = k->spirv.entry;
    out.costs.clear();
    for (const auto& c : k->function_costs) out.costs.push_back({c.name, c.self, c.total});
    out.profileFunctions = k->profile_functions;
    dumpStage(out);
    return true;
}

const char* vertexEntryForTarget(SceneRenderer::CustomShaderTarget target) {
    switch (target) {
    case SceneRenderer::CustomShaderTarget::Instanced: return "mesh_hook_instanced_vert";
    case SceneRenderer::CustomShaderTarget::Skinned: return "mesh_hook_skinned_vert";
    default: return "mesh_hook_vert";
    }
}

const char* fragmentEntry(bool hasLight, bool gbuffer, bool cuts) {
    if (hasLight) {
        if (gbuffer) return cuts ? "mesh_hook_light_gbuf_cuts_frag" : "mesh_hook_light_gbuf_frag";
        return cuts ? "mesh_hook_light_layer_cuts_frag" : "mesh_hook_light_layer_frag";
    }
    if (gbuffer) return cuts ? "mesh_hook_gbuf_cuts_frag" : "mesh_hook_gbuf_frag";
    return cuts ? "mesh_hook_layer_cuts_frag" : "mesh_hook_layer_frag";
}

const char* shadowEntry(ShadowCaster caster, ShadowCut cut) {
    if (caster == ShadowCaster::Skinned) return "shadow_hook_skinned_vert";
    const bool instanced = caster == ShadowCaster::Instanced;
    switch (cut) {
    case ShadowCut::Map: return instanced ? "shadow_hook_instanced_cutout_vert" : "shadow_hook_cutout_vert";
    case ShadowCut::Hook: return instanced ? "shadow_hook_instanced_opacity_vert" : "shadow_hook_opacity_vert";
    default: return instanced ? "shadow_hook_instanced_vert" : "shadow_hook_vert";
    }
}

void noteStageRecipe(std::string name, const std::vector<uint32_t>& words,
                     std::function<std::vector<uint32_t>(std::string* err)> compile) {
    if (shader_sets::compilingSetB() || words.empty()) return;
    auto r = std::make_shared<ShaderRecipe>();
    r->name = std::move(name);
    r->compile = std::move(compile);
    r->words = words;
    shader_sets::noteSpirv(std::move(r));
}

HookInputs hookInputs(const std::string& file, const std::string& module, const KernelHookModules& modules) {
    HookInputs in{module, modules};
    const auto& given = shader_sets::setBSources();
    if (!given.empty()) {
        if (auto it = given.find(file); it != given.end()) in.module = it->second;
        for (auto& [name, text] : in.modules) {
            if (auto it = given.find(name); it != given.end()) text = it->second;
        }
    }
    for (auto& [name, text] : in.modules) text = debug_views::expand(text, "scene::debug_view()");
    return in;
}

void noteHookRecipe(const std::string& file, const char* stage, const std::vector<uint32_t>& words,
                    HookStageCompile compile) {
    noteStageRecipe(file + ":" + stage, words, [compile](std::string* errOut) {
        std::vector<uint32_t> w;
        std::string err;
        if (!compile(w, err)) {
            if (errOut) *errOut = std::move(err);
            return std::vector<uint32_t>{};
        }
        return w;
    });
}

void waitAllStages() {
    std::vector<StageFuture> pending;
    {
        std::lock_guard<std::mutex> lock(s_stageMu);
        pending.reserve(s_stages.size());
        for (const auto& [_, f] : s_stages) {
            if (f.valid()) pending.push_back(f);
        }
    }
    for (const StageFuture& f : pending) f.wait();
}

const char* embeddedVoxelDagSrc() { return kBkVoxelDagSrc; }
const char* embeddedVoxelDagPassSrc() { return kBkVoxelDagPassSrc; }
const char* embeddedNearGridSrc() { return kBkNearGridSrc; }
const char* embeddedNearNoneSrc() { return kBkNearNoneSrc; }
const char* embeddedVolumeMainSrc() { return kBkVolumeMainSrc; }
const char* embeddedVolumeNearSrc() { return kBkVolumeNearSrc; }

} // namespace detail

} // namespace bro::scene::vk
