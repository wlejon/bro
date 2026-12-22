#pragma once

// Deterministic formal barrier, layout-transition, and hazard verifier for
// bro's Vulkan 3D SceneFrameGraph (scene_frame_graph.h).
//
// Operates directly on PassIO + HdrScope + SceneVkImage descriptors without
// requiring a physical Vulkan GPU, so coding agents and CI can prove every
// frame-graph schedule free of:
//   - Intra-pass conflicting image accesses
//   - HdrScope writable attachment / shader-read feedback loops
//   - Uninitialized image reads (Sampled / TransferSrc from UNDEFINED)
//   - Missing RAW/WAR/WAW pipeline barriers on same-layout reuse
//   - Async-compute timeline join hazards

#include "scene/vulkan/frame/scene_pass.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::scene::vk {

enum class FrameGraphHazardKind : uint8_t {
    IntraPassConflict,
    HdrScopeFeedback,
    LayoutMismatch,
    UninitializedRead,
    MissingSameLayoutBarrier,
    BarrierInsideRenderPass,
    AsyncComputeHazard,
};

struct FrameGraphHazard {
    FrameGraphHazardKind kind = FrameGraphHazardKind::IntraPassConflict;
    size_t passIndex = 0;
    std::string passName;
    const SceneVkImage* image = nullptr;
    std::string detail;
};

struct FrameGraphPassPlan {
    std::string name;
    PassIO io;
    /// True if this pass consumes async-compute output in its shaders/draws.
    /// Must match `io.readsComputeResults()` (or run after an earlier join)
    /// whenever `asyncComputeActive` is true.
    bool consumesComputeOutput = false;
};

struct FrameGraphVerifyConfig {
    bool msaa = false;
    bool asyncComputeActive = false;
    /// Mirrors SceneFrameGraph::run()'s same-layout write-barrier emission.
    /// Set to false only in fault-injection tests to prove the verifier catches
    /// missing same-layout RAW/WAW barriers (e.g. PassPostFx -> PassOverlay).
    bool emitSameLayoutBarriers = true;

    // Shared SceneTargets pointers participating in HdrScope open/close.
    const SceneVkImage* hdr = nullptr;
    const SceneVkImage* hdrMsaa = nullptr;
    const SceneVkImage* depth = nullptr;
    const SceneVkImage* depthMsaa = nullptr;
    std::vector<const SceneVkImage*> gbuffer;
    std::vector<const SceneVkImage*> gbufferMsaa;

    // Images externally initialized before the frame graph runs (e.g. persistent
    // history textures or shadow pools written prior to the frame).
    std::unordered_set<const SceneVkImage*> externallyInitialized;
};

struct FrameGraphVerifyResult {
    bool ok = true;
    size_t passesVerified = 0;
    size_t layoutTransitions = 0;
    size_t sameLayoutBarriers = 0;
    size_t scopeOpens = 0;
    size_t scopeCloses = 0;
    std::unordered_map<const SceneVkImage*, VkImageLayout> finalLayouts;
    std::vector<FrameGraphHazard> hazards;
};

FrameGraphVerifyResult verifySceneFrameGraphPlan(
    const std::vector<FrameGraphPassPlan>& passes,
    const FrameGraphVerifyConfig& cfg);

}  // namespace bro::scene::vk
