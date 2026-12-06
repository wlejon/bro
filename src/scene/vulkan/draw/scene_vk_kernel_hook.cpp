#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/debug_views.h"
#include "scene/kernel_source_scan.h"
#include "tilecache/tiles_module.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <brokernel/brokernel.h>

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
#include "gbuffer.bk.src.h"
#include "layers.bk.src.h"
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
    // Set B's: a file given by name, else its tree, else set A's.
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

namespace {

std::string engineSource(const char* file, const char* embedded) {
    return shaderSource(file, embedded);
}

constexpr const char* kEngineModules[] = {
    "wind", "scene", "atmosphere", "local_lighting", "lighting_helpers", "lighting", "gbuffer", "layers", "custom", "volume", "near",
    "vegetation", "procedural", "bark", "mesh", "hook", "voxeldag", "impostor"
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
    compiler.register_module("gbuffer", engineSource("common/gbuffer.bk", kBkGBufferSrc));
    compiler.register_module("layers", engineSource("common/layers.bk", kBkLayersSrc));
    compiler.register_module("custom", engineSource("common/custom.bk", kBkCustomSrc));
    compiler.register_module("impostor", engineSource("common/impostor.bk", kBkImpostorSrc));
    compiler.set_module_resolver([](std::string_view name) { return brokernel::ModuleRegistry::resolve_default(name); });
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

// A mesh hook's text as its stages compile it (expandMeshHookVaryings) and
// what it defines, remembered per source: the expansion parses the whole hook,
// and every stage a draw first takes (a mesh program, its shadow caster, each
// fragment variant) asked it again on the render thread.
struct ExpandedHook {
    bool ok = false;
    std::string hook;
    std::string err;
    bool hasVertex = false;
    bool hasVertexPos = false;
    bool hasFragment = false;
    bool hasLight = false;
};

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
    }
    std::lock_guard<std::mutex> lock(mu);
    if (seen.size() >= 256) seen.clear();      // edits under hot reload are new sources
    seen.emplace(std::move(key), e);
    return e;
}

// resolveHookModulesNow, remembered per hook and module set: each stage a draw
// first takes asks it again on the render thread, and lexing a large hook and
// its modules each time cost the frame milliseconds. What it took from the
// registry (bro.kernel.registerModule) is looked up again on each use, and the
// imports it could not find, so a module registered or replaced since resolves
// anew.
struct ResolvedHookModules {
    KernelHookModules out;
    size_t given = 0;                       // out's first `given` are the caller's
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
    if (seen.size() >= 256) seen.clear();      // edits under hot reload are new sources
    seen[std::move(key)] = r;
    return r->out;
}

// Every hook stage compiled, by all it is compiled from (the stage's file and
// entry, the hook, the app's modules, a volume's near module): a module set
// on a node compiles each stage once, on a thread of its own, and a draw
// that first takes a stage finds it built when warmMeshHook started it, or
// the module's check when it was set compiled it; the engine's own mesh and
// shadow stages are started at launch (prewarmEngineStages). A compile
// thread touches only its own stage's future; the map is locked. Not cached
// while the engine's shaders are read from the source tree (they change
// under the key) or set B compiles.
using StageResult = std::shared_ptr<const brokernel::CompileResult>;
using StageFuture = std::shared_future<StageResult>;
constexpr size_t kMaxStages = 256;

std::string stageKey(const char* stageFile, const char* entry, const std::string& near, const std::string& hook,
                     const KernelHookModules& modules, const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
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
    // A slow compile names itself: the stage file, its entry, and the first
    // line of its hook (a hook module's opening comment names it).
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
                                          const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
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
                        const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    const KernelHookModules resolved = resolveHookModules(hook, modules);
    return stageFuture(stageKey(stageFile, entry, near, hook, resolved, knobs, instrument),
                       [=] { return buildVolumeStage(stageFile, stageEmbedded, entry, near, hook, resolved, knobs, instrument); });
}

brokernel::CompileResult compileVolumeStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                                            const std::string& near, const std::string& hook,
                                            const KernelHookModules& modules,
                                            const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    const StageFuture f = volumeStage(stageFile, stageEmbedded, entry, near, hook, modules, knobs, instrument);
    return *util::waitPumping(f);
}

brokernel::CompileResult buildMeshOrShadowEntry(const char* stageFile, const char* stageEmbedded, const char* entry,
                                                const std::string& hook, const KernelHookModules& modules,
                                                const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    brokernel::Compiler compiler;
    registerCommonModules(compiler, modules);
    compiler.register_module("vegetation", engineSource("common/vegetation.bk", kBkVegetationSrc));
    compiler.register_module("procedural", engineSource("common/procedural.bk", kBkProceduralSrc));
    compiler.register_module("bark", engineSource("draw/bark.bk", kBkBarkSrc));
    compiler.register_module("mesh", engineSource("draw/mesh.bk", kBkMeshSrc));
    compiler.register_module("hook", hook);
    brokernel::CompileOptions opts;
    opts.entry_name = entry;
    opts.compile_cpu = false;
    applyCompileOptions(opts, knobs, instrument);
    return compiler.compile_source(engineSource(stageFile, stageEmbedded), stageFile, opts);
}

StageFuture meshOrShadowStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                              const std::string& hook, const KernelHookModules& modules,
                              const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    const KernelHookModules resolved = resolveHookModules(hook, modules);
    return stageFuture(stageKey(stageFile, entry, std::string(), hook, resolved, knobs, instrument),
                       [=] { return buildMeshOrShadowEntry(stageFile, stageEmbedded, entry, hook, resolved, knobs, instrument); });
}

StageFuture meshStage(const char* entry, const std::string& hook, const KernelHookModules& modules,
                      const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    return meshOrShadowStage("draw/mesh_main.bk", kBkMeshMainSrc, entry, hook, modules, knobs, instrument);
}

StageFuture shadowStage(const char* entry, const std::string& hook, const KernelHookModules& modules,
                        const KernelHookKnobs& knobs = {}) {
    return meshOrShadowStage("shadow/shadow.bk", kBkShadowSrc, entry, hook, modules, knobs, HookInstrument::None);
}

brokernel::CompileResult compileMeshEntry(const char* entry, const std::string& hook,
                                          const KernelHookModules& modules,
                                          const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None) {
    const StageFuture f = meshStage(entry, hook, modules, knobs, instrument);
    return *util::waitPumping(f);
}

brokernel::CompileResult compileShadowEntry(const char* entry, const std::string& hook,
                                            const KernelHookModules& modules,
                                            const KernelHookKnobs& knobs = {}) {
    const StageFuture f = shadowStage(entry, hook, modules, knobs);
    return *util::waitPumping(f);
}

// BRO_KERNEL_SPIRV_DUMP=<dir> writes each stage's SPIR-V there as
// <entry>.<hash of the words>.spv, for spirv-dis.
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

const char* shadowEntry(ShadowCaster caster, bool cutout) {
    if (caster == ShadowCaster::Skinned) return "shadow_hook_skinned_vert";
    if (caster == ShadowCaster::Instanced) return cutout ? "shadow_hook_instanced_cutout_vert" : "shadow_hook_instanced_vert";
    return cutout ? "shadow_hook_cutout_vert" : "shadow_hook_vert";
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

// A hook's text and modules as set B's compiles take them: its own file, or
// a module given to it, replaced where set B gives a source of that name.
struct HookInputs {
    std::string module;
    KernelHookModules modules;
};
HookInputs hookInputs(const std::string& file, const std::string& module, const KernelHookModules& modules) {
    HookInputs in{module, modules};
    const auto& given = shader_sets::setBSources();
    if (!given.empty()) {
        if (auto it = given.find(file); it != given.end()) in.module = it->second;
        for (auto& [name, text] : in.modules) {
            if (auto it = given.find(name); it != given.end()) text = it->second;
        }
    }
    // SCENE_DEBUG(name) works in the modules given to a hook as in its own
    // file (the hook's own file is expanded by each compile); a module using
    // it imports scene, as the hook does.
    for (auto& [name, text] : in.modules) text = debug_views::expand(text, "scene::debug_view()");
    return in;
}

// A hook stage's recipe: the hook compiled again (as set B's compiles take
// it), that stage's SPIR-V.
using HookStageCompile = std::function<bool(std::vector<uint32_t>& words, std::string& err)>;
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

} // namespace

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
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) return;
    for (const char* e : entries) meshStage(e, "module hook;\n", {});
}

void prewarmKernelShadowStages(std::span<const char* const> entries) {
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) return;
    for (const char* e : entries) shadowStage(e, "module hook;\n", {});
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
    compiler.register_module("vegetation", engineSource("common/vegetation.bk", kBkVegetationSrc));
    compiler.register_module("procedural", engineSource("common/procedural.bk", kBkProceduralSrc));
    brokernel::CompileOptions opts;
    opts.entry_name = entry;
    opts.compile_cpu = false;
    const brokernel::CompileResult res = compiler.compile_source(engineSource(file, embedded), file, opts);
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
    return engineSource("common/voxeldag.bk", kBkVoxelDagSrc);
}

bool compileKernelVoxelDagStage(const char* entry, KernelHookStage& out, std::string& err) {
    return compileKernelStage("draw/voxeldag_pass.bk", kBkVoxelDagPassSrc, entry, out, err);
}

uint64_t kernelHookReloadGeneration() {
    return s_reloadGeneration.load(std::memory_order_relaxed);
}

void bumpKernelHookReloadGeneration() {
    s_reloadGeneration.fetch_add(1, std::memory_order_relaxed);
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
                               if (!compileKernelVolumeHook(module0, file, modules0, h, e, knobs, HookInstrument::None)) return false;
                               w = nearPass ? h.nearPass.spirv : h.main.spirv;
                               return true;
                           });
        }
    };
    const std::string hook = debug_views::expand(module, "scene::debug_view()");
    out.medium = kernelSourceDefinesFn(hook, "medium");
    const std::string near = out.medium ? engineSource("draw/near_grid.bk", kBkNearGridSrc)
                                        : engineSource("draw/near_none.bk", kBkNearNoneSrc);
    const auto fail = [&] {
        err = file + ": " + err;
        return false;
    };
    const brokernel::CompileResult main =
        compileVolumeStage("draw/volume_main.bk", kBkVolumeMainSrc, "volume_main", near, hook, modules, knobs, instrument);
    if (!takeStage(main, "volume_main", out.main, err)) return fail();
    out.probes.clear();
    for (const auto& p : main.probes) {
        out.probes.push_back({p.name, p.index, p.type.is_vector() ? p.type.dimension : 1u});
    }
    if (out.medium) {
        const brokernel::CompileResult nearPass =
            compileVolumeStage("draw/volume_near.bk", kBkVolumeNearSrc, "volume_near", near, hook, modules, knobs, HookInstrument::None);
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
    brokernel::CompileResult vsRes;
    brokernel::CompileResult fsRes;
    if (out.hasVertex) {
        const char* vsEntry = vertexEntryForTarget(target);
        vsRes = compileMeshEntry(vsEntry, hook, modules, knobs, HookInstrument::None);
        if (!takeStage(vsRes, vsEntry, out.vs, err)) return fail();
    }
    out.probes.clear();
    if (out.hasFragment) {
        // (The G-buffer's: what the opaque scope draws with.)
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
                               if (!compileKernelMeshHook(target, module0, file, modules0, h, e, knobs, HookInstrument::None))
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

bool compileKernelShadowHook(ShadowCaster caster, bool cutout, const std::string& module0,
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
    const char* vsEntry = shadowEntry(caster, cutout);
    const brokernel::CompileResult vsRes = compileShadowEntry(vsEntry, hook, modules, knobs);
    if (!takeStage(vsRes, vsEntry, out, err)) {
        err = file + ": " + err;
        return false;
    }
    if (!shader_sets::compilingSetB()) {
        noteHookRecipe(file, vsEntry, out.spirv,
                       [caster, cutout, module0, file, modules0, knobs](std::vector<uint32_t>& w, std::string& e) {
                           KernelHookStage st;
                           if (!compileKernelShadowHook(caster, cutout, module0, file, modules0, st, e, knobs))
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

}  // namespace

KernelHookReady prepareKernelMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module0,
                                      const std::string& file, const KernelHookModules& modules0,
                                      const KernelHookKnobs& knobs) {
    // Set B and the source tree compile each stage where it is taken.
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) return [] { return true; };
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string hook0 = debug_views::expand(in.module, "scene::debug_view()");
    const auto expanded = expandedHook(hook0, file);
    // A hook that does not expand fails when it is set; nothing to wait for.
    if (!expanded->ok) return [] { return true; };
    const std::string& hook = expanded->hook;
    const KernelHookModules& modules = in.modules;
    const bool hasVertex = expanded->hasVertex;
    const bool hasVertexPos = expanded->hasVertexPos;
    const bool hasLight = expanded->hasLight;
    std::vector<StageFuture> stages;
    if (hasVertex) {
        stages.push_back(meshStage(vertexEntryForTarget(target), hook, modules, knobs, HookInstrument::None));
        const ShadowCaster caster = target == SceneRenderer::CustomShaderTarget::Skinned     ? ShadowCaster::Skinned
                                  : target == SceneRenderer::CustomShaderTarget::Instanced ? ShadowCaster::Instanced
                                                                                           : ShadowCaster::Static;
        if (hasVertexPos) stages.push_back(shadowStage(shadowEntry(caster, false), hook, modules, knobs));
        stages.push_back(shadowStage(shadowEntry(caster, true), hook, modules, knobs));
    }
    if (expanded->hasFragment) {
        // The G-buffer's two the opaque scope draws with; a lit stage
        // (blended or probe draws only) compiles where it is first drawn.
        for (const bool cuts : {false, true})
            stages.push_back(meshStage(fragmentEntry(hasLight, true, cuts), hook, modules, knobs, HookInstrument::None));
    }
    return readyWhenAll(std::move(stages));
}

KernelHookReady prepareKernelVolumeHook(const std::string& module0, const std::string& file,
                                        const KernelHookModules& modules0, const KernelHookKnobs& knobs) {
    if (!shaderSourceDir().empty() || shader_sets::compilingSetB()) return [] { return true; };
    const HookInputs in = hookInputs(file, module0, modules0);
    const std::string hook = debug_views::expand(in.module, "scene::debug_view()");
    const bool medium = kernelSourceDefinesFn(hook, "medium");
    const std::string near = medium ? engineSource("draw/near_grid.bk", kBkNearGridSrc)
                                    : engineSource("draw/near_none.bk", kBkNearNoneSrc);
    std::vector<StageFuture> stages;
    stages.push_back(volumeStage("draw/volume_main.bk", kBkVolumeMainSrc, "volume_main", near, hook, in.modules, knobs, HookInstrument::None));
    if (medium) {
        stages.push_back(volumeStage("draw/volume_near.bk", kBkVolumeNearSrc, "volume_near", near, hook, in.modules, knobs, HookInstrument::None));
    }
    return readyWhenAll(std::move(stages));
}

void warmMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module, const std::string& file,
                  const KernelHookModules& modules, const KernelHookKnobs& knobs) {
    prepareKernelMeshHook(target, module, file, modules, knobs);
}

void waitForKernelStageCompiles() {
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

} // namespace bro::scene::vk
