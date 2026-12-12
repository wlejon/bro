#pragma once
// Internal helpers shared between scene_vk_kernel_hook.cpp and scene_vk_kernel_hook_stages.cpp.

#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"

#include <brokernel/brokernel.h>

#include <functional>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::scene::vk::detail {

using StageResult = std::shared_ptr<const brokernel::CompileResult>;
using StageFuture = std::shared_future<StageResult>;

struct ExpandedHook {
    bool ok = false;
    std::string hook;
    std::string err;
    bool hasVertex = false;
    bool hasVertexPos = false;
    bool hasFragment = false;
    bool hasLight = false;
    bool hasOpacity = false;
};

struct HookInputs {
    std::string module;
    KernelHookModules modules;
};

std::string engineSource(const char* file, const char* embedded);
bool checkModuleNames(const std::string& file, const KernelHookModules& modules, std::string& err);
void registerCommonModules(brokernel::Compiler& compiler, const KernelHookModules& modules);
void registerMeshAuxModules(brokernel::Compiler& compiler);
void registerMeshHookModules(brokernel::Compiler& compiler);
std::shared_ptr<const ExpandedHook> expandedHook(const std::string& hook0, const std::string& file);
HookInputs hookInputs(const std::string& file, const std::string& module, const KernelHookModules& modules);

StageFuture volumeStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                        const std::string& near, const std::string& hook, const KernelHookModules& modules,
                        const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None);
brokernel::CompileResult compileVolumeStage(const char* stageFile, const char* stageEmbedded, const char* entry,
                                            const std::string& near, const std::string& hook,
                                            const KernelHookModules& modules,
                                            const KernelHookKnobs& knobs = {},
                                            HookInstrument instrument = HookInstrument::None);

StageFuture meshStage(const char* entry, const std::string& hook, const KernelHookModules& modules,
                      const KernelHookKnobs& knobs = {}, HookInstrument instrument = HookInstrument::None);
StageFuture shadowStage(const char* entry, const std::string& hook, const KernelHookModules& modules,
                        const KernelHookKnobs& knobs = {});
std::vector<StageFuture> meshStagesBatch(std::span<const char* const> entries, const std::string& hook,
                                         const KernelHookModules& modules, const KernelHookKnobs& knobs = {},
                                         HookInstrument instrument = HookInstrument::None);
std::vector<StageFuture> shadowStagesBatch(std::span<const char* const> entries, const std::string& hook,
                                           const KernelHookModules& modules, const KernelHookKnobs& knobs = {});

brokernel::CompileResult compileMeshEntry(const char* entry, const std::string& hook,
                                          const KernelHookModules& modules,
                                          const KernelHookKnobs& knobs = {},
                                          HookInstrument instrument = HookInstrument::None);
brokernel::CompileResult compileShadowEntry(const char* entry, const std::string& hook,
                                            const KernelHookModules& modules,
                                            const KernelHookKnobs& knobs = {});

bool takeStage(const brokernel::CompileResult& result, const char* entry, KernelHookStage& out, std::string& err);
const char* vertexEntryForTarget(SceneRenderer::CustomShaderTarget target);
const char* fragmentEntry(bool hasLight, bool gbuffer, bool cuts);
const char* shadowEntry(ShadowCaster caster, ShadowCut cut);
inline constexpr const char* kShadowOpacityEntry = "shadow_hook_opacity_frag";

void noteStageRecipe(std::string name, const std::vector<uint32_t>& words,
                     std::function<std::vector<uint32_t>(std::string* err)> compile);
using HookStageCompile = std::function<bool(std::vector<uint32_t>& words, std::string& err)>;
void noteHookRecipe(const std::string& file, const char* stage, const std::vector<uint32_t>& words,
                    HookStageCompile compile);

void waitAllStages();
uint64_t reloadGeneration();
void bumpReloadGeneration();

const char* embeddedVoxelDagSrc();
const char* embeddedVoxelDagPassSrc();
const char* embeddedNearGridSrc();
const char* embeddedNearNoneSrc();
const char* embeddedVolumeMainSrc();
const char* embeddedVolumeNearSrc();

} // namespace bro::scene::vk::detail
