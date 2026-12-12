#pragma once

// A brokernel module as a scene shader hook (setShaderModule, createVolume,
// createMesh, createInstancedMesh, createSkinnedMesh) and the engine's own
// built-in scene stages: compiled in-process by brass to SPIR-V.
//
// Engine modules read the frame's camera, lighting and atmosphere at the
// engine's sets/bindings (common/scene.bk, atmosphere.bk, lighting.bk,
// custom.bk, vegetation.bk, procedural.bk) and a node's hook declares its
// own resources in set 4 (custom.bk), which CustomShaderInterface::fromKernel
// reflects.

#include "scene/vulkan/draw/scene_vk_custom_shader.h"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bro::scene::vk {

enum class ShadowCaster { Static, Skinned, Instanced };
/// What a static or instanced hooked caster is cut by: nothing, its base
/// colour texture's alpha, or the hook's own `opacity`.
enum class ShadowCut : uint8_t { None, Map, Hook };

// A source function's share of a stage (brokernel's function_costs: its own
// instructions, and with those of the functions it called).
struct StageFunctionCost {
    std::string name;
    uint32_t self = 0;
    uint32_t total = 0;
};

struct KernelHookStage {
    std::vector<uint32_t> spirv;
    std::string entry;   // its OpEntryPoint
    std::vector<StageFunctionCost> costs;   // largest total first
    // Compiled with HookInstrument::Profile: the function timed in each slot
    // of its profile buffer (brokernel CompiledKernel::profile_functions).
    std::vector<std::string> profileFunctions;
};

/// What a hook's stages are compiled with beside their code: probe("name",
/// expr) writes (scene.probe), or source functions timed by the subgroup
/// clock (scene.profileShaders). Both use set 4 binding 23, so one at a time.
enum class HookInstrument : uint8_t { None, Probes, Profile };

struct KernelProbeSlot {
    std::string name;
    uint32_t index = 0;
    uint32_t components = 1;
};

struct KernelVolumeHook {
    KernelHookStage main;       // volume_main.bk
    bool medium = false;        // the hook gives medium (and medium_range)
    KernelHookStage nearPass;   // volume_near.bk, when it does
    CustomShaderInterface iface;
    std::vector<KernelProbeSlot> probes;
};

struct KernelMeshHook {
    bool hasVertex = false;
    bool hasVertexPos = false;
    bool hasFragment = false;
    bool hasLight = false;
    KernelHookStage vs;         // empty when !hasVertex (uses built-in passthrough vs)
    KernelHookStage fs;         // the G-buffer's stage; empty when !hasFragment (built-in mesh_gbuf_frag)
    CustomShaderInterface iface;
    std::vector<KernelProbeSlot> probes;
};

/// Modules the hook imports beside the engine's (the app's own, shared with
/// its kernels): name and source.
using KernelHookModules = std::vector<std::pair<std::string, std::string>>;
using KernelHookKnobs = std::vector<std::pair<std::string, double>>;

uint64_t kernelHookReloadGeneration();
void bumpKernelHookReloadGeneration();

bool expandMeshHookVaryings(const std::string& hook, const std::string& file,
                            std::string& outHook, std::string& err);

/// When BRO_SCENE_SHADER_SOURCE is set, the directory (with trailing '/')
/// shaders are read from instead of their embedded strings; "" otherwise.
const std::string& shaderSourceDir();

/// The shader directory in the source tree this binary was built from.
const char* buildShaderSourceDir();

/// `fileName`'s text from shaderSourceDir() (or setBSourceDir() while
/// compiling shader set B) when set, `embedded` otherwise.
std::string shaderSource(const char* fileName, const char* embedded);

/// Compile a built-in mesh stage entry point from draw/mesh_main.bk.
bool compileKernelMeshStage(const char* entry, KernelHookStage& out, std::string& err);

/// Compile a built-in shadow caster stage entry point from shadow/shadow.bk.
bool compileKernelShadowStage(const char* entry, KernelHookStage& out, std::string& err);

/// Start compiling these built-in mesh / shadow stages, each on a thread of
/// its own; the compileKernel*Stage of one takes its result (waiting for it
/// if it is still compiling). Nothing while the shaders are read from the
/// source tree or set B compiles.
void prewarmKernelMeshStages(std::span<const char* const> entries);
void prewarmKernelShadowStages(std::span<const char* const> entries);
/// Wait for every in-flight stage compile started by prewarm or prepare.
void waitForKernelStageCompiles();

/// Compile a built-in stage entry point from `file` (with common engine modules registered),
/// once a process: a second ask takes the first's result, waiting (pumping the page) while
/// it compiles, here or on the compile pool.
bool compileKernelStage(const char* file, const char* embedded, const char* entry, KernelHookStage& out,
                        std::string& err);
/// Start compiling a built-in stage on the scene's compile pool, so the compileKernelStage or
/// createKernelStageModule that needs it later finds it compiled (or compiling) rather than
/// compiling it then, one after another on the frame thread. Counted in pendingWork while it
/// compiles. (Inline while the shaders are read from the source tree; nothing for set B.)
void prefetchKernelStage(const char* file, const char* embedded, const char* entry);
/// Whether that stage is compiled, starting it on the pool where nothing has (a pass that
/// draws without it until it is, never waiting).
bool kernelStageReady(const char* file, const char* embedded, const char* entry);

/// Compile a built-in stage entry point from `file` and create its VkShaderModule.
VkShaderModule createKernelStageModule(VkDevice dev, const char* file, const char* embedded, const char* entry);

/// Source text of the shared `voxeldag` brokernel module (for host JS/kernel callers).
std::string voxelDagModuleSource();

/// Compile a built-in SVDAG pass stage entry point from draw/voxeldag_pass.bk.
bool compileKernelVoxelDagStage(const char* entry, KernelHookStage& out, std::string& err);

/// Compile a volume's hook module (`file` names it in diagnostics).
bool compileKernelVolumeHook(const std::string& module, const std::string& file, const KernelHookModules& modules,
                             KernelVolumeHook& out, std::string& err,
                             const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None);

/// Compile a mesh's hook module for `target` (`file` names it in diagnostics).
bool compileKernelMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module,
                           const std::string& file, const KernelHookModules& modules,
                           KernelMeshHook& out, std::string& err,
                           const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None);

/// Compile a mesh hook's fragment variant (cuts / the G-buffer's outputs).
bool compileKernelMeshHookFragment(const std::string& module, const std::string& file,
                                   const KernelHookModules& modules, bool hasLight, bool gbuffer, bool cuts,
                                   KernelHookStage& out, std::string& err,
                                   const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None);

/// True once every stage a prepare started is built (or failed: the compile
/// that takes it reports why). Callable from the page thread at any time.
using KernelHookReady = std::function<bool()>;

/// Start compiling, each on a thread of its own, the stages a mesh hook set
/// for `target` may draw with: its vertex stage, the G-buffer's two fragment
/// stages (whole, cuts) and its shadow casters. A stage is compiled once
/// for all its callers, keyed as compileKernelMeshHook keys it, so the
/// compile or draw that first takes one finds it built rather than compiling
/// it then.
KernelHookReady prepareKernelMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module,
                                      const std::string& file, const KernelHookModules& modules,
                                      const KernelHookKnobs& knobs = {});
/// The same for a volume's hook: volume_main, and volume_near when it gives
/// a medium.
KernelHookReady prepareKernelVolumeHook(const std::string& module, const std::string& file,
                                        const KernelHookModules& modules, const KernelHookKnobs& knobs = {});
/// prepareKernelMeshHook, not waiting on what it started.
void warmMeshHook(SceneRenderer::CustomShaderTarget target, const std::string& module, const std::string& file,
                  const KernelHookModules& modules, const KernelHookKnobs& knobs = {});

/// Compile a mesh hook's shadow-caster vertex stage, or with `fragment` the
/// stage that cuts by its `opacity` (ShadowCut::Hook; the others' is built in).
bool compileKernelShadowHook(ShadowCaster caster, ShadowCut cut, bool fragment, const std::string& module,
                             const std::string& file, const KernelHookModules& modules,
                             KernelHookStage& out, std::string& err,
                             const KernelHookKnobs& knobs = {});

struct KernelRtBakeHook {
    KernelHookStage stage;
    bool bakesFragmentColor = false;
    bool hasFragmentDiscard = false;
    bool usesVoxelCarve = false;
};

/// Compile a compute-stage RT BLAS baker for a custom `.bk` mesh hook module.
/// Evaluates `hook::vertex` (and procedural `hook::fragment` albedo when
/// compute-safe, falling back automatically to vertex-only when `fragment`
/// uses fragment-only intrinsics).
bool compileKernelRtBakeHook(const std::string& module, const std::string& file,
                             const KernelHookModules& modules, const KernelHookKnobs& knobs,
                             KernelRtBakeHook& out, std::string& err);

} // namespace bro::scene::vk
