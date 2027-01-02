#pragma once

// Draws scene meshes — static, instanced (including static batches, foliage
// scatter and branch tubes) and GPU-skinned, with the built-in PBR shading or
// a node's custom shader chunks — into whatever target the
// calling pass has open: the opaque scope's G-buffer (the `*_gbuf_*` fragment
// stages, which the deferred light lights), the HDR colour (lit stages:
// blended draws), at the scene's sample count, or a reflection-probe face.
//
// prepare() turns a node into a MeshDraw once per frame: geometry and
// textures from SceneGpuResources, this frame's instance data, bone palette,
// material and custom-shader sets. record() binds the pipeline for the
// target it is given and draws. Pipelines are built per (variant, target) on
// first use, so a new target format or sample count never rebuilds anything.

#include "scene/nodes/mesh_node.h"
#include "scene/world/shade_map.h"

#include <bromath/aabb.h>
#include <bromath/frustum.h>
#include "render/vulkan_frames.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/draw/node_motion.h"
#include "scene/vulkan/draw/scene_vk_custom_shader.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"
#include "scene/vulkan/shaders/shadow/shadow_pages_layout.h"

#include "render/vulkan_frames.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::scene {
class InstanceBlocks;
class InstancedMeshNode;
}
namespace bro::render {
class ComputeBuffer;
}

namespace bro::scene::vk {

struct SceneFrame;
struct SceneGpu;
class SceneDefaults;

/// Per-draw push constants of every mesh pipeline (and the terrain's) —
/// shaders/draw/mesh.bk's Push. Exactly the 128 bytes every device offers.
struct alignas(16) MeshPushConstants {
    float model[16];      // the node's world matrix less the frame's eye (scene_view.h)
    float baseColor[4];
    float emissive[4];    // rgb tint, a = intensity
    float pbrParams[4];   // metallic, roughness, alphaCutoff, flags
    float extra[4];       // near clip, subsurface, wind mask, atlas grid (cols + rows * 256)
};
static_assert(sizeof(MeshPushConstants) == 128);

/// MeshPushConstants::pbrParams[3] bits (draw/mesh.bk).
namespace mesh_flags {
constexpr uint32_t kAlbedoMap = 1;
constexpr uint32_t kNormalMap = 2;
constexpr uint32_t kMetallicRoughnessMap = 4;
constexpr uint32_t kEmissiveMap = 8;
constexpr uint32_t kUnlit = 16;
constexpr uint32_t kShadeMap = 32;
constexpr uint32_t kReflectance = 64;   // alpha carries SSR reflectance
constexpr uint32_t kOcclusionMap = 128;
constexpr uint32_t kReceivesShadow = 256;
constexpr uint32_t kTwoSided = 512;
constexpr uint32_t kHasTangents = 4096;
constexpr uint32_t kCoverage = 8192;    // alpha is coverage (alpha to coverage), not cut
constexpr uint32_t kTranslucent = 16384; // blended: colour premultiplied, the reflection whole
constexpr uint32_t kDisplay = 32768;     // into the tonemapped frame: the linear colour encoded to sRGB
constexpr uint32_t kCoverageCut = 65536; // kCoverage at one sample: cut by a moving dither where renders are gathered
constexpr uint32_t kMoved = 131072;      // a static mesh that has moved since last render: set 3 says from where
constexpr uint32_t kRestless = 262144;   // blended, and gathered over a few renders only (MeshNode::restless)
constexpr uint32_t kVertexMoved = 524288; // GPU-streamed VB with previous-frame vertices bound at set 3 binding 5
constexpr uint32_t kShell = 1048576;      // a coat's shells (MeshNode::Coat), extra[0] packing it (mesh.bk coat_of)
constexpr uint32_t kFlesh = 2097152;      // lit as flesh by its subsurface (MeshNode::flesh, gbuffer::FLESH)
constexpr uint32_t kUnbrushed = 4194304;  // a drawn scene's brush leaves it as it is (MeshNode::brushed)
constexpr uint32_t kClears = 8388608;     // stands in the view kept clear, and is seen through there (ClearView)
/// The vertex colour mode (0 none, 1 replaces the albedo, 2 tints it) in bits 10-11.
constexpr uint32_t vertexColor(int mode) { return static_cast<uint32_t>(mode & 3) << 10; }
}

/// Scatter: the leaf mesh, one instance per leaf placed by the vertex shader
/// from segment records. Tube: no vertex streams at all, the walls built from
/// the vertex index and segment records (common/procedural.bk). Vegetation
/// and InstancedVegetation are Static and Instanced carrying wind-sway
/// records (common/vegetation.bk): a per-vertex or per-instance stream at
/// locations 12-15. Scatter and Tube sway from records in their segment set.
enum class MeshKind : uint8_t {
    Static, Instanced, Skinned, Scatter, Tube, Vegetation, InstancedVegetation,
};
constexpr int kMeshKindCount = 7;

/// The kinds the vegetation shading (draw/mesh_main.bk's mesh_veg_* entry points) draws.
constexpr bool vegetationShading(MeshKind k) {
    return k == MeshKind::Vegetation || k == MeshKind::InstancedVegetation || k == MeshKind::Scatter ||
           k == MeshKind::Tube;
}

/// Kinds with no vertex streams: the vertex shader builds everything.
constexpr bool streamless(MeshKind k) {
    return k == MeshKind::Tube;
}

/// An instanced draw whose instances the GPU counts, as it is issued
/// (shaders/draw/draw_counts.bk). A small mesh is repeated in its buffers and
/// a hardware instance draws `copies` of the node's (a GPU draws a million
/// triangles in instances of forty at a fifth of the rate it does in
/// instances of a thousand): `whole` draws the full ones, `rest` the last,
/// cut to the copies it has.
struct InstancedCommands {
    VkDrawIndexedIndirectCommand whole, rest;
    uint32_t instances;   // the node's instances it draws
    uint32_t copies;      // of them a hardware instance
    uint32_t indices;     // of one
};
static_assert(sizeof(InstancedCommands) == 13 * 4);

/// Where a culled instanced draw's views draw from (PassDrawCounts, over
/// InstancedMeshNode::setInstanceCullSpheres): per view (0 the camera, 1 + i
/// the frame's shadow view i) its kept instances in `out`, two words each
/// (the instance's own index and the scale it is drawn at), which the
/// vertex stage reads the draw's own rows by (draw/mesh.bk's
/// instance_here), and its InstancedCommands in `commands`. A view without
/// a region (`has` false) draws every row. An opaque draw's camera region
/// holds the instances seen last frame, and kLate the rest of those in sight.
struct InstanceCullViews {
    /// The camera's second region of an opaque draw: the instances in sight
    /// that view 0, last frame's, left out (pass_draw_counts.h).
    static constexpr int kLate = 1 + SP_MAX_VIEWS + SP_MOVING_MAPS;
    static constexpr int kViews = 2 + SP_MAX_VIEWS + SP_MOVING_MAPS;
    VkBuffer out = VK_NULL_HANDLE;
    VkBuffer commands = VK_NULL_HANDLE;
    bool has[kViews] = {};
    bool empty[kViews] = {};   // nothing of the draw is in the view
    VkDeviceSize ids[kViews] = {};
    VkDeviceSize command[kViews] = {};
};

struct MeshDraw {
    /// Move the draw to positions relative to an eye `offset` from the one it
    /// was prepared for (push.model is camera-relative).
    void rebase(const bromath::Vec3& offset) {
        push.model[12] += offset.x;
        push.model[13] += offset.y;
        push.model[14] += offset.z;
    }

    MeshKind kind = MeshKind::Static;
    uint32_t nodeId = 0;
    const CustomShaderState* custom = nullptr;   // null: built-in shading

    VkBuffer vertices = VK_NULL_HANDLE;
    VkBuffer indices = VK_NULL_HANDLE;
    uint64_t geometry = 0;     // which mesh those two hold (GpuMesh::generation): a freed buffer's handle comes round again
    uint32_t indexCount = 0;   // Tube: the vertex count of the unindexed draw
    uint32_t vertexCount = 0;  // Instanced: the mesh's, and how many of it its buffers hold (InstancedCommands)
    uint32_t copies = 1;
    bool dynamicVertices = false;   // vertices live in a GPU ComputeBuffer updated by bro.kernel
    bool dynamicInstances = false;  // instance rows or count live in a GPU ComputeBuffer updated by bro.kernel
    VkBuffer instances = VK_NULL_HANDLE;         // Instanced, InstancedVegetation
    VkDeviceSize instanceOffset = 0;
    /// Instanced, followed (InstancedMeshNode::setFollowInstances) and changed
    /// since: the rows as of the last render, by each instance's own index.
    VkBuffer instancesThen = VK_NULL_HANDLE;
    VkDeviceSize instancesThenOffset = 0;
    VkBuffer vegetation = VK_NULL_HANDLE;        // Vegetation (per vertex), InstancedVegetation (per instance)
    VkDeviceSize vegetationOffset = 0;
    uint32_t instanceCount = 1;
    /// A GPU-counted instanced draw (InstancedMeshNode::setInstanceCountBuffer):
    /// the count's buffer and u32 word. PassDrawCounts writes the draw's
    /// InstancedCommands at `indirect` + `indirectOffset`, the count clamped
    /// to instanceCount, and the draw is issued from them. Until the pass has
    /// given it a place (`indirect` null) it draws instanceCount.
    const render::ComputeBuffer* countBuffer = nullptr;
    uint32_t countWord = 0;
    VkBuffer indirect = VK_NULL_HANDLE;
    VkDeviceSize indirectOffset = 0;
    /// Instanced: each drawn instance's own index (what a vertex hook's
    /// instance_index reads), a culled view's survivors'; null for the rows
    /// as they are, each its place among them.
    VkBuffer instanceIds = VK_NULL_HANDLE;
    VkDeviceSize instanceIdOffset = 0;
    /// The node's instance spheres (setInstanceCullSpheres), or auto-computed
    /// node-space spheres for multi-LOD instanced nodes, and the views
    /// PassDrawCounts culled them for this frame (null: none yet).
    const render::ComputeBuffer* cullSpheres = nullptr;
    VkBuffer cullSpheresBuffer = VK_NULL_HANDLE;
    VkDeviceSize cullSpheresSize = 0;
    const InstancedMeshNode* rowsOf = nullptr;   // whose CPU rows it draws one by one (InstancedMeshNode::instancesMeet)
    const InstanceBlocks* blocks = nullptr;   // where its rows lie (setInstanceBlocks), null: anywhere
    float cullMaxDistance = 0.0f;   // and their maxDistance (0: none) and fade
    float cullFade = 0.0f;
    float cullMinDistance = 0.0f;   // and minDistance (0: none)
    float thinPixels = 0.0f;        // InstancedMeshNode::setThinPixels (0: none)
    bool hasLodBands = false;       // shadow views ignore camera LOD bands
    float rayMinDistance = 0.0f;    // where rays meet this level of its instances: from here on,
    float rayMaxDistance = 0.0f;    // nearer than this (0: however far); one level at any distance
    float shadowMaxDistance = 0.0f; // shadow-view distance cap when hasLodBands
    const InstanceCullViews* cullViews = nullptr;

    VkBuffer effectiveCullSpheresBuffer() const {
        if (cullSpheres && cullSpheres->buffer()) return cullSpheres->buffer();
        return cullSpheresBuffer;
    }
    VkDeviceSize effectiveCullSpheresSize() const {
        if (cullSpheres && cullSpheres->buffer()) return cullSpheres->size();
        return cullSpheresSize;
    }
    bool hasCullSpheres() const {
        return effectiveCullSpheresBuffer() != VK_NULL_HANDLE && effectiveCullSpheresSize() >= 16;
    }

    /// This draw as view `view` (InstanceCullViews) draws it.
    MeshDraw inView(int view) const {
        MeshDraw d = *this;
        if (cullViews && view >= 0 && view < InstanceCullViews::kViews && cullViews->has[view]) {
            d.instanceIds = cullViews->out;
            d.instanceIdOffset = cullViews->ids[view];
            d.indirect = cullViews->commands;
            d.indirectOffset = cullViews->command[view];
        }
        return d;
    }
    bool culledIn(int view) const {
        return cullViews && view >= 0 && view < InstanceCullViews::kViews && cullViews->has[view];
    }
    /// Whether any of it may be in a shadow view of this frustum.
    bool reaches(const bromath::Frustum& view, uint32_t render) const;
    /// The view reaches none of the draw's blocks: there is nothing to draw.
    bool emptyIn(int view) const {
        return cullViews && view >= 0 && view < InstanceCullViews::kViews && cullViews->empty[view];
    }
    /// A big static mesh's chunks (GpuMesh::chunks) and their index buffer:
    /// a pass given a ChunkCull draws the chunks its frustum reaches, else
    /// `indices` whole. Null: not chunked.
    const std::vector<MeshChunk>* chunks = nullptr;
    VkBuffer chunkIndices = VK_NULL_HANDLE;
    VkBuffer skin = VK_NULL_HANDLE;              // Skinned
    /// Instanced, its rows as they are (no `instanceIds`): its set 3 once a
    /// pass has made it (drawSet), the same one in every view of the frame.
    mutable VkDescriptorSet rowsSet = VK_NULL_HANDLE;
    VkDescriptorSet vertexSet = VK_NULL_HANDLE;  // set 3: Skinned bones, Scatter/Tube segments, where a moved Static was
    VkDescriptorSet materialSet = VK_NULL_HANDLE;// null: the default material
    VkDescriptorSet customSet = VK_NULL_HANDLE;  // set 4 when `custom`

    MeshPushConstants push{};
    bool translucent = false;
    bool castsShadow = false;
    /// Drawn by the shadow passes alone: in no colour list, no probe face.
    bool shadowOnly = false;
    /// Invisible to primary camera color rasterization, but visible in SceneRayWorld
    /// (kMaskVisible + optional kMaskShadowCaster) and raster shadow passes (e.g.
    /// solid proxy meshes for GaussianSplatNode).
    bool raytraceOnly = false;
    /// Left out of SceneRayWorld (MeshNode::Rays::None).
    bool unseenByRays = false;
    /// A coat's shells (MeshNode::Coat): drawn by the camera alone, an instance a shell.
    bool shells = false;
    /// In probe faces at all (MeshNode::probed).
    bool probed = true;
    /// How it casts (SceneRenderer::shadowMotion): in the cached depth, in
    /// the sun's moving cascades drawn each frame, or swaying (in the
    /// swaying map where its sway shows, the cached depth past it).
    ShadowMotion shadowMotion = ShadowMotion::Still;
    ShadowRange shadowRange = ShadowRange::All;   // which part of its sun shadow it casts
    bool twoSided = false;       // no back-face culling (and no front-face culling as a caster)
    bool frontCull = false;      // front-face culling (VK_CULL_MODE_FRONT_BIT) for inverted-hull outlines
    bool coverage = false;       // alpha to coverage (MeshNode::setAlphaToCoverage)
    bool lines = false;         // indices are line pairs; drawn unlit
    float lineWidth = 1.0f;
    bool mirrored = false;       // drawn through a y-flipped projection (probe faces): clockwise is front
    /// A volume (MeshNode::isVolume): only `custom`, `customSet` and
    /// `nodeId` are set, and only recordVolume draws it.
    bool volume = false;
    float depthBiasFactor = 0.0f;   // MeshNode::setDepthBias: negative pulls toward the camera
    float depthBiasUnits = 0.0f;
    bool cameraCulled = false;   // outside the camera frustum this frame
    float viewDepth = 0.0f;      // along the view direction, for sorting
    /// Where the opaque pass draws it (stable, low first): what is near and
    /// solid first, so what is behind it fails the early depth test
    /// (SceneNode::drawOrder, kOrderMid unless set).
    static constexpr uint8_t kOrderMid = 10;
    uint8_t order = kOrderMid;
    /// What the timed passes call it (a static string; null: its kind's name).
    const char* timerLabel = nullptr;
    /// The shadow pass's, for a caster it times on its own (null: untimed,
    /// its time going to the next one timed).
    const char* shadowTimerLabel = nullptr;
    bool hasBounds = false;     // world bounds, for the shadow views' and probe faces' culling
    bromath::AABB3 bounds;
    bromath::Vec3 center{0.0f, 0.0f, 0.0f};   // bounds centre (else the origin): probe selection
    /// The tile shade map the draw samples (kShadeMap set), resolved from
    /// its node's provider this frame.
    ShadeMapBinding shade;
    /// The draw's own lighting set — its shade map and/or reflection probe
    /// (lightingSetFor) — null for the frame's.
    VkDescriptorSet lightingSet = VK_NULL_HANDLE;
};

class SceneMeshDrawer final {
public:
    bool setup(SceneGpu& gpu);
    /// Start compiling the built-in stages setup takes (prewarmKernelMeshStages).
    static void prewarmStages();
    void cleanup(SceneGpu& gpu);
    /// Record end-of-frame GPU buffer snapshots for temporal motion vectors.
    void recordMotionCopies(VkCommandBuffer cmd) { motion_.recordCopies(cmd); }

    /// Before any node is readied this frame: what prepare() then only looks
    /// at, so that it may run on the lanes (scene_aside.h). False: this frame
    /// its records are each node's, in turn (a probe, a profile).
    bool beginPrepare(SceneFrame& frame);

    /// Fill `out` for this frame. False when the node has nothing to draw.
    bool prepare(SceneFrame& frame, MeshNode& node, MeshDraw& out);
    bool prepare(SceneFrame& frame, InstancedMeshNode& node, MeshDraw& out);
    /// Multi-LOD instanced node: appends one MeshDraw per non-empty LOD band,
    /// sharing the uploaded instance buffer and cull spheres.
    void prepareLods(SceneFrame& frame, InstancedMeshNode& node, std::vector<MeshDraw>& out);

    /// A pass's view for a chunked draw (MeshDraw::chunks): its frustum
    /// (absolute world) and the origin its draws' push.model is relative to
    /// (the eye they were made for, or a probe's after MeshDraw::rebase).
    struct ChunkCull {
        const bromath::Frustum* frustum = nullptr;
        bromath::Vec3 origin{0.0f, 0.0f, 0.0f};
        bool nearFirst = false;   // a view's chunks nearest the origin first (a camera's, a probe face's)
    };

    /// Bind and draw into the open target described by `target`, lit by
    /// the draw's probe lighting set when it has one, else `lightingSet`;
    /// a chunked draw cut to `cull` when given.
    void record(VkCommandBuffer cmd, const TargetFormat& target, VkDescriptorSet cameraSet,
                VkDescriptorSet lightingSet, const MeshDraw& draw, const ChunkCull* cull = nullptr);

    VkPipelineLayout layout() const { return layout_; }

    /// Draw a volume (MeshDraw::volume) into the open volume target
    /// (PassVolume: light over transmittance, then the medium's depth): its
    /// triangle over the view, blended as dst * transmittance + its light
    /// (volume_main.bk), reading the opaque depth from `depthSet` (the
    /// material layout, the depth at binding 0, the exposure meter's slots
    /// at 5); `index` its place among the frame's volumes, its meter slot.
    void recordVolume(VkCommandBuffer cmd, const TargetFormat& target, VkDescriptorSet cameraSet,
                      VkDescriptorSet lightingSet, VkDescriptorSet depthSet, const MeshDraw& draw,
                      uint32_t index);

    /// Whether a volume's module gives its near medium point by point
    /// (medium / medium_range, volume_near.bk), so it has a near grid.
    bool volumeHasMedium(const MeshDraw& draw);
    /// Integrate a volume's `medium` over its near grid, in an open pass
    /// with no attachments whose viewport is the grid's cells: `nearSet`
    /// (volumeNearSetLayout) holds the grid's light and depth images, in
    /// GENERAL.
    void recordVolumeNear(VkCommandBuffer cmd, VkDescriptorSet cameraSet, VkDescriptorSet lightingSet,
                          VkDescriptorSet nearSet, const MeshDraw& draw, uint32_t index);
    VkDescriptorSetLayout volumeNearSetLayout() const { return nearSetLayout_; }

    /// Bind a draw's vertex streams (none for a tube) and issue it: shared
    /// with the shadow casters, whose pipelines read the same streams. A
    /// chunked draw given `cull` draws its chunks inside cull's frustum,
    /// neighbouring ones as one range.
    static void bindGeometryAndDraw(VkCommandBuffer cmd, const MeshDraw& draw, const ChunkCull* cull = nullptr);

    /// Set 3 of a draw as it is issued: its own (vertexSet), or an Instanced
    /// one's rows and their indices, which its vertex stage reads by the
    /// hardware instance and the vertex (draw/mesh.bk's instance_here). Null:
    /// it has none, or the frame's memory ran out (`ok` false).
    static VkDescriptorSet drawSet(SceneVkDevice& device, const SceneDefaults& defaults, const MeshDraw& draw,
                                   bool& ok);

    /// The vertex input of a mesh kind (binding 0 = packed vertices, binding 1
    /// = vegetation instances' rows, skin attributes or per-vertex
    /// vegetation, binding 2 = per-instance vegetation).
    static void vertexInput(MeshKind kind, std::vector<VkVertexInputBindingDescription>& bindings,
                            std::vector<VkVertexInputAttributeDescription>& attributes);

    /// Query static SPIR-V instruction counts and driver pipeline executable
    /// stats for a custom shader node.
    bool shaderStats(const CustomShaderState& cs, MeshKind kind, bool isVolume, NodeShaderStats& out);

    /// Enable fragment `probe()` capture for a single frame at target pixel (x, y).
    void beginProbe(int x, int y);
    /// Collect captured probe values after the probe frame completes.
    std::vector<SceneNodeProbeResult> endProbe(const SceneGraph& graph);

    /// Custom mesh fragment stages are built timed by source function
    /// (HookInstrument::Profile) until endProfile; collectProfile adds a
    /// finished frame's buffers to the totals.
    void beginProfile();
    void collectProfile();
    std::vector<SceneNodeProfileResult> endProfile(const SceneGraph& graph);

private:
    HookInstrument instrument() const {
        return probeActive_ ? HookInstrument::Probes : profileActive_ ? HookInstrument::Profile : HookInstrument::None;
    }
    const char* instrumentKey() const {
        return probeActive_ ? "\x1eprobe" : profileActive_ ? "\x1eprofile" : "";
    }
    struct CustomProgram {
        uint64_t serial = nextProgramCache();   // (never another program's, CustomShaderState::placesOf)
        bool failed = false;
        bool variantFailed = false;
        bool hasLight = false;
        bool isVolume = false;
        CustomShaderInterface iface;
        VkShaderModule vs = VK_NULL_HANDLE;
        // The fragment stage's variants: the G-buffer's (fs, what the opaque
        // scope draws with, compiled with the program) and the rest on first
        // use: the G-buffer's that cuts and the layers' two (blended draws,
        // common/layers.bk).
        VkShaderModule fs = VK_NULL_HANDLE;
        VkShaderModule fsCuts = VK_NULL_HANDLE;
        VkShaderModule fsLayer = VK_NULL_HANDLE;
        VkShaderModule fsLayerCuts = VK_NULL_HANDLE;
        PipelineVariants pipelines;
        // A volume whose chunk gives a near medium: its near pass's stage.
        bool medium = false;
        VkShaderModule fsNear = VK_NULL_HANDLE;
        PipelineVariants nearPipelines;
        // A brokernel hook's stages' entry points.
        std::string vsEntry = "main";
        std::string fsEntry = "main";
        std::string fsCutsEntry = "main";
        std::string fsLayerEntry = "main";
        std::string fsLayerCutsEntry = "main";
        std::string fsNearEntry = "main";
        std::vector<uint32_t> vsSpirv;
        std::vector<uint32_t> fsSpirv;
        std::vector<uint32_t> nearSpirv;
        std::vector<StageFunctionCost> vsCosts, fsCosts, nearCosts;
        std::vector<KernelProbeSlot> probes;
        // Profiled (HookInstrument::Profile): each fragment variant's slot
        // names, by (gbuffer ? 2 : 0) | (cuts ? 1 : 0).
        std::vector<std::string> fsProfile[4];
    };

    template <typename Node>
    static void fillMaterial(const SceneFrame& frame, const Node& node, MeshDraw& out);
    /// kShadeMap when the node's shade map resolves this frame (into out.shade).
    template <typename Node>
    static uint32_t resolveShade(const Node& node, MeshDraw& out);
    /// Shared material, flags, and material-set builder for InstancedMeshNode draws.
    void fillInstancedMaterialAndSet(SceneFrame& frame, const InstancedMeshNode& node, bool hasTangents,
                                     bool useVertexColor, bool allowUnlit, MeshDraw& out);
    CustomProgram* program(const CustomShaderState& cs, MeshKind kind);
    /// A volume's: `fs` its volume_main build (draw/volume_main.bk), `vs` unset (vsVolume_).
    CustomProgram* volumeProgram(const CustomShaderState& cs);
    VkDescriptorSet customSet(SceneFrame& frame, uint32_t nodeId, const CustomShaderState& cs,
                              const CustomProgram& prog, std::vector<MeshNode::UserTexture>* textures,
                              const std::vector<CustomShaderBuffer>& buffers);
    /// What an unbound `buffer` declaration reads: zeroes.
    uint64_t zeroBufferAddress(SceneFrame& frame);
    /// Set 3 of a skinned node: its bones, and where they were last render.
    VkDescriptorSet boneSet(SceneFrame& frame, const SkinnedMeshNode& node);
    /// Set 3 of a static mesh that has moved since last render (or whose GPU
    /// external vertex buffer was snapshotted): where it was. Null when still.
    VkDescriptorSet movedSet(SceneFrame& frame, const MeshNode& node, VkBuffer dynamicVb, uint32_t vertexCount,
                             bool& outVertexMoved);
    /// Set 3 holding a procedural draw's header and records, then its
    /// vegetation records (4 vec4s a segment; header[10] says where); null
    /// when the frame's upload memory runs out.
    VkDescriptorSet segmentSet(SceneFrame& frame, float (&header)[16], const std::vector<float>& records,
                               const std::vector<float>* leafSegments, const std::vector<float>* vegetation);
    bool prepareProcedural(SceneFrame& frame, InstancedMeshNode& node, MeshDraw& out);
    /// The pipeline state a draw selects beyond its shaders.
    uint32_t rasterVariant(const MeshDraw& draw) const;
    VkPipeline builtinPipeline(const MeshDraw& draw, const TargetFormat& target);
    VkPipeline customPipeline(CustomProgram& prog, const MeshDraw& draw, const TargetFormat& target);
    /// `streams` false: no vertex input, whatever `kind` (a vertex stage that
    /// reads only gl_VertexIndex). `what` names it in the pipeline statistics.
    VkPipeline buildPipeline(VkShaderModule vs, VkShaderModule fs, MeshKind kind, uint32_t raster, const TargetFormat& target, const char* what, bool streams = true, const char* vsEntry = "main", const char* fsEntry = "main");


    VkDevice device_ = VK_NULL_HANDLE;
    SceneVkDevice* sceneDevice_ = nullptr;
    SceneDefaults* defaults_ = nullptr;
    bool wideLines_ = false;   // the device draws lines wider than 1 px
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    // A volume's near pass: layout_ with the near grid's set in the
    // material set's place.
    VkDescriptorSetLayout nearSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout nearLayout_ = VK_NULL_HANDLE;
    VkShaderModule vs_[kMeshKindCount] = {};
    VkShaderModule vsPassthrough_[3] = {};
    // By kFsEntries' index: the G-buffer's made at setup, the lit ones on
    // first use (builtinFs; pipelines build off the frame thread).
    VkShaderModule fs_[3][2][2] = {};
    std::mutex fsMutex_;
    VkShaderModule builtinFs(int shading, bool gbuffer, bool cuts);
    VkShaderModule vsVolume_ = VK_NULL_HANDLE;
    PipelineVariants builtin_;
    std::unordered_map<std::string, std::unique_ptr<CustomProgram>> custom_;
    uint64_t customCache_ = nextProgramCache();   // (CustomShaderState::Made)
    CustomProgram* programByKey(const CustomShaderState& cs, MeshKind kind);
    std::shared_ptr<render::ComputeBuffer> zeroBuffer_;
    // This frame's custom sets by what they hold (customSet), so meshes alike
    // share one: each set's key bytes in `keys`, found by its hash. A lane
    // that readies nodes has its own.
    struct SharedSet { uint32_t off, len; VkDescriptorSet set; };
    struct SharedSets {
        std::vector<SharedSet> sets;
        std::vector<uint8_t> keys;
        std::unordered_map<uint64_t, uint32_t> byHash;
        uint64_t serial = 0;
    };
    SharedSets shared_[render::VulkanFrames::kLanes];
    NodeMotion motion_;
    std::vector<float>& was() { return then_[render::VulkanFrames::lane()]; }
    std::vector<float> then_[render::VulkanFrames::kLanes];   // what motion_ last gave, a lane

    struct ProbeRecord {
        uint32_t nodeId = 0;
        const float* mapped = nullptr;
        std::vector<KernelProbeSlot> slots;
    };
    bool probeActive_ = false;
    int probeX_ = 0;
    int probeY_ = 0;
    std::vector<ProbeRecord> probeRecords_;

    // A profiled draw's buffer, and the slot names of the fragment variant
    // that drew with it (set as it records).
    struct ProfileRecord {
        uint32_t nodeId = 0;
        const uint32_t* mapped = nullptr;
        const std::vector<std::string>* names = nullptr;
    };
    bool profileActive_ = false;
    std::vector<ProfileRecord> profileRecords_;
    std::unordered_map<VkDescriptorSet, size_t> profileBySet_;   // a draw's set 4: its record
    std::unordered_map<uint32_t, SceneNodeProfileResult> profileTotals_;   // by node id
};

}  // namespace bro::scene::vk
