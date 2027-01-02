#pragma once

// Depth-only casters: a MeshDraw drawn into the open rendering's depth
// through a view-projection of its own, with the colour pass's wind sway,
// vegetation sway and custom vertex chunks so the silhouette matches what is
// drawn, and a textured static or instanced mesh with an alpha cutoff cut
// by its base colour's alpha (shadow/shadow.bk's cutout stages) or by its
// hook's `opacity`. The shadow pass
// draws its views' casters with it (pass_shadow.h). One set of pipelines,
// built on first use, shared by every user.
//
// A caster culls the faces turned toward its view, so the depth stored is
// its far side and a closed mesh does not shadow itself; a two-sided one
// draws both. A capture (Mode::Capture) draws both faces of everything and
// none of its sway: what stands still, as it stands.

#include "scene/vulkan/draw/scene_mesh_drawer.h"

#include <bromath/frustum.h>
#include <bromath/mat.h>
#include <vulkan/vulkan.h>

#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::scene::vk {

struct SceneGpu;
struct SceneFrame;
class SceneVkDevice;
enum class ShadowCut : uint8_t;

class SceneCasterDrawer {
public:
    enum class Mode : uint8_t {
        Caster,    // a shadow caster: its far side, swaying as drawn
        Capture,   // both faces, still
    };

    /// What a run of draws into one view has bound, which the next need not again.
    struct Bound {
        VkPipeline pipeline = VK_NULL_HANDLE;
        bool camera = false;
    };

    bool setup(SceneGpu& gpu);
    /// Start compiling the built-in stages setup takes (prewarmKernelShadowStages).
    static void prewarmStages();
    void cleanup(SceneGpu& gpu);

    /// Record `draw` into `cmd`, inside a rendering with a SceneTargets::
    /// kDepthFormat depth attachment, through `viewProj` (camera-relative
    /// positions to Vulkan clip space). `frustum`: a chunked mesh draws the
    /// chunks inside it (null: all of them). `bound`: the run it is one of,
    /// with no other pipeline or set bound in between.
    void draw(SceneFrame& frame, VkCommandBuffer cmd, const bromath::Mat4& viewProj, const MeshDraw& draw,
              const bromath::Frustum* frustum, Mode mode = Mode::Caster, Bound* bound = nullptr);

private:
    /// ShadowPush in shaders/draw/mesh.bk.
    struct alignas(16) Push {
        float lightViewProj[16];
        float modelRows[12];
        float params[4];   // x wind mask; yzw a cutout caster's
    };
    static_assert(sizeof(Push) == 128);

    VkPipeline builtinPipeline(MeshKind kind, bool twoSided);
    VkPipeline cutoutPipeline(MeshKind kind, bool twoSided);
    VkPipeline customPipeline(const CustomShaderState& cs, MeshKind kind, bool twoSided, ShadowCut cut);
    VkPipeline customPipelineByKey(const CustomShaderState& cs, MeshKind kind, bool twoSided, ShadowCut cut);
    /// `fs`: a hook's own cutting stage, entered at `fsEntry` (null: the built-in one for `cutout`).
    VkPipeline buildPipeline(VkShaderModule vs, MeshKind kind, bool custom, bool twoSided, bool cutout, const char* vsEntry,
                             VkShaderModule fs = VK_NULL_HANDLE, const char* fsEntry = nullptr);

    SceneVkDevice* device_ = nullptr;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkShaderModule vs_[kMeshKindCount] = {};
    std::string vsEntry_[kMeshKindCount];
    VkShaderModule fs_ = VK_NULL_HANDLE;
    std::string fsEntry_;
    // The built-in and cutout casters' pipelines, built off the frame thread
    // (a caster is not drawn until its pipeline is in; the shadow pages it
    // was skipped from are drawn again then): by variant, a kind's
    // (kBuiltin | kind << 1 | two-sided), a cutout's (kCutout | instanced << 1
    // | two-sided).
    static constexpr uint32_t kBuiltin = 0x0000, kCutout = 0x0100;
    PipelineVariants pipelines_;
    // Cutout casters (a textured static or instanced mesh with an alpha
    // cutoff): their base colour's alpha cut, shadow/shadow.bk.
    VkShaderModule vsCutout_[2] = {};              // [instanced]
    std::string vsCutoutEntry_[2];
    VkShaderModule fsCutout_ = VK_NULL_HANDLE;
    std::string fsCutoutEntry_;
    // Custom-vertex casters by (chunk key, kind, sidedness); VK_NULL_HANDLE
    // remembers a failed compile, so it is reported once and the caster
    // falls back to its undisplaced silhouette.
    std::unordered_map<std::string, VkPipeline> custom_;
    uint64_t customCache_ = nextProgramCache();   // (CustomShaderState::Made)
};

}  // namespace bro::scene::vk
