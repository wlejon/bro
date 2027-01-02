#pragma once

// Hardware Ray-Tracing Acceleration Structure & Proxy Scene (SceneRayWorld).
//
// Owns:
//   - Cached static triangle BLASes (keyed by vertex buffer handle, always
//     slicing 1 copy of GpuMesh::repeated buffers) + unified 48 B/tri RtTri SSBO
//   - Dynamic vertex-baked BLASes for SkinnedMeshNode (via rt_bake_skinned)
//   - Procedural AABB BLASes for VoxelWorldNode regions (reusing PassVoxelDag's
//     synced GPU pools so secondary rays intersect full SVDAG geometry)
//   - 2048x2048 RGBA8 Material Proxy Atlas (16x16 grid of 128x128 tiles) for
//     textured albedo & alpha-cutout evaluation inside ray queries
//   - Per-frame camera-relative TLAS + RtGeom SSBO + shared 40 MB world-space
//     spatial-hash radiance cache (`rt_cache`) + Set 3 descriptor set
//
// All Vulkan resources retire via SceneVkDevice::defer() (never vkDeviceWaitIdle).

#include "scene/rt_query_types.h"
#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

namespace bro::render {
class ComputeBuffer;
}

namespace bro::scene {
class InstancedMeshNode;
class MeshNode;
struct NodeTexture;
class VoxelWorldNode;
}

namespace bro::scene::vk {

class PassVoxelDag;
struct MeshDraw;
struct SceneFrame;
struct SceneGpu;

/// Matches rt_common::RtGeom (64 bytes, std430).
struct alignas(16) RtGeomGpu {
    float baseColorRough[4] = {1.0f, 1.0f, 1.0f, 0.8f};
    float emissiveMetal[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float atlasUv[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t meta[4] = {0, 0, 0, 0};  // triOffset/regionIdx, flags|(kind<<16), cutoffBits, vcolMode
};
static_assert(sizeof(RtGeomGpu) == 64);

class SceneRayWorld {
public:
    static constexpr uint32_t kMaskVisible = 1u;
    static constexpr uint32_t kMaskShadowCaster = 2u;
    static constexpr uint32_t kMaskAll = 3u;

    static constexpr uint32_t kGeomTriangle = 0u;
    static constexpr uint32_t kGeomVoxelAabb = 1u;

    static constexpr uint32_t kFlagCutout = 1u;
    static constexpr uint32_t kFlagTwoSided = 2u;
    static constexpr uint32_t kFlagUnlit = 4u;
    static constexpr uint32_t kFlagLeaf = 8u;
    static constexpr uint32_t kFlagHasAtlas = 16u;
    static constexpr uint32_t kFlagHookCutout = 32u;
    static constexpr uint32_t kFlagVoxelCarve = 64u;

    // 1M cells * 12 u32 words * 4 bytes = 48 MB world-space spatial-hash radiance cache
    // (rt_common.bk's layout).
    static constexpr uint32_t kCacheCells = 1048576u;
    static constexpr uint32_t kCacheWords = 12u;
    static constexpr VkDeviceSize kCacheBytes =
        static_cast<VkDeviceSize>(kCacheCells) * kCacheWords * sizeof(uint32_t);

    // 2048x2048 RGBA8 Material Proxy Atlas: 16x16 grid of 128x128 tiles (256 slots).
    static constexpr uint32_t kAtlasSize = 2048u;
    static constexpr uint32_t kAtlasTile = 128u;
    static constexpr uint32_t kAtlasGrid = kAtlasSize / kAtlasTile;
    static constexpr uint32_t kAtlasSlots = kAtlasGrid * kAtlasGrid;

    // Unified RtTri SSBO arena capacity (grown lazily; rt_common.bk's RtTri).
    static constexpr uint32_t kRtTriBytes = 48u;
    static constexpr uint32_t kInitialTriCapacity = 1048576u;
    static constexpr uint32_t kSureTriCapacity = 8388608u;
    static constexpr uint32_t kMaxTriCapacity = 41943040u;   // (and no more than one storage buffer, or a share of the memory, holds: maxTriCapacity)
    uint32_t maxTriCapacity(SceneGpu& gpu);

    // Per-frame TLAS instance cap (keeps build < 0.25 ms on huge instanced foliage worlds).
    static constexpr uint32_t kMaxTlasInstances = 16384u;

    static void prefetch(bool rayQuery);

    bool setup(SceneGpu& gpu);
    void cleanup(SceneGpu& gpu);
    void releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids);

    bool available() const { return available_; }
    VkDescriptorSetLayout rtSetLayout() const { return rtSetLayout_; }
    VkAccelerationStructureKHR tlas() const { return tlas_; }
    const SceneVkBuffer& cacheBuffer() const { return cacheBuf_; }
    bool hasTlas() const { return tlas_ != VK_NULL_HANDLE && tlasInstanceCount_ > 0; }

    /// Build/update BLASes, bake dynamic skinned geometry, build camera-relative TLAS,
    /// and write `frame.rtSet`.
    void buildFrame(SceneFrame& frame, VkCommandBuffer cmd, PassVoxelDag& voxelDag);

    /// Whether a live hardware TLAS and persistent descriptor set exist for ray queries.
    bool hasQueryWorld() const { return available_ && persistentRtReady_ && tlas_ != VK_NULL_HANDLE && tlasInstanceCount_ > 0; }

    /// Immediate ticket-waited GPU batch raycast against the latest built SceneRayWorld TLAS.
    /// Writes 9 floats per ray (`[dist, px, py, pz, nx, ny, nz, nodeId, transmission]`) to
    /// `outHits9` (if non-null) and/or copies raw `2 x vec4` hits into `outGpuBuf` (if non-null).
    bool raycastBatch(SceneGpu& gpu, const double* origins, const float* dirs,
                      const float* maxDists, size_t maxDistStride, size_t count,
                      uint32_t mask, float* outHits9, render::ComputeBuffer* outGpuBuf = nullptr);

    /// Pure GPU-to-GPU tensor raycast directly reading FP32 `(N, 3)`/`(N, 4)` origin &
    /// direction ComputeBuffers and writing `(N, 4)` `[hit01, normDist01, trans01, normalY]`.
    bool raycastTensorGpu(SceneGpu& gpu, const render::ComputeBuffer& originsBuf, uint32_t origCols,
                          const render::ComputeBuffer& dirsBuf, uint32_t dirCols,
                          const render::ComputeBuffer* maxDistBuf, float sharedMax, size_t count,
                          uint32_t mask, bool maskValidW, render::ComputeBuffer& outBuf);

    /// Queue a non-blocking async ray batch executed inside the next `buildFrame` (0 extra submits).
    uint64_t queueAsyncRays(std::span<const RtRayQueryDesc> rays, uint32_t mask = kMaskVisible);

    /// Stamp the main render submission's timeline ticket onto any recorded async query slot.
    void submitted(uint64_t ticket);

    /// Non-blocking poll of the newest completed async ray batch (`isComplete(ticket)`).
    bool pollAsyncRays(SceneVkDevice& device, uint64_t& outBatchId, std::vector<RtRayQueryHit>& outHits);

private:
    struct StaticBlas {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        SceneVkBuffer storage;
        VkDeviceAddress deviceAddress = 0;
        uint64_t geometry = 0;   // MeshDraw::geometry it was built of
        VkBuffer vertices = VK_NULL_HANDLE;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        uint32_t triOffset = 0;
        uint32_t triCount = 0;
        uint64_t lastUsedFrame = 0;
    };

    struct DynamicBlas {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        SceneVkBuffer storage;
        SceneVkBuffer bakedVerts;
        VkDeviceAddress deviceAddress = 0;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        uint32_t triOffset = 0;
        uint32_t triCount = 0;
        uint64_t lastUsedFrame = 0;
        uint64_t pose = 0;         // the pose (and geometry) it was last built in
        uint64_t bakedFrame = 0;   // a hook's: the frame it was last baked
        uint64_t bakedChangeGen = 0;
        uint64_t bakedEditGen = 0;
        uint64_t bakedGeometryGen = 0;   // a hook's: MeshNode::geometryGeneration() as last baked
        bool bakedFragColor = false;
        bool bakedHookCutout = false;
        bool bakedVoxelCarve = false;
    };

    struct HookBakePipeline {
        // Built off the frame thread: a hook's bake is a compute variant of
        // it the driver compiles anew, and a frame that waited for that one
        // (a pane's frost) never went on. Its mesh is left unbaked until in.
        AsyncComputePipeline pipeline;
        VkShaderModule module = VK_NULL_HANDLE;   // (outlives the build)
        bool bakesFragmentColor = false;
        bool hasFragmentDiscard = false;
        bool usesVoxelCarve = false;
        bool failed = false;
    };

    struct HookBakeFlags {
        bool bakedFragColor = false;
        bool hookCutout = false;
        bool voxelCarve = false;
    };

    struct GpuInstanceBatch {
        VkBuffer rowsBuffer = VK_NULL_HANDLE;
        VkDeviceSize rowsSize = 0;
        VkBuffer countBuffer = VK_NULL_HANDLE;
        VkDeviceSize countSize = 0;
        uint32_t countWord = 0;
        bool hasCountBuf = false;
        float model[16] = {};
        RtGeomGpu baseGeom{};
        uint32_t slotCount = 0;
        uint32_t maxInstances = 0;
        uint32_t step = 1;
        uint32_t dstBase = 0;
        VkDeviceAddress blasAddr = 0;
        uint32_t mask = 0;
        uint32_t instFlags = 0;
        float minDistance = 0.0f;  // MeshDraw::rayMinDistance, rayMaxDistance
        float maxDistance = 0.0f;
    };

    struct VoxelBlas {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        SceneVkBuffer storage;
        VkDeviceAddress deviceAddress = 0;
        uint32_t regionCount = 0;
    };

    struct AtlasSlot {
        uint32_t nodeId = 0;
        uint64_t texGen = 0;
        uint64_t lastUsedFrame = 0;
        bool occupied = false;
    };

    // Helpers implemented in scene_rt_blas.cpp
    bool ensureBakeTriPipeline(SceneGpu& gpu);
    bool ensureBakeSkinPipeline(SceneGpu& gpu);
    void cleanupBlasPipelines(SceneGpu& gpu);
    bool ensureWorldResources(SceneGpu& gpu);
    VkDeviceAddress bufferAddress(VkBuffer buf) const;
    bool ensureScratch(SceneGpu& gpu, VkDeviceSize minBytes);
    bool ensureTriBuffer(SceneGpu& gpu, VkCommandBuffer cmd, uint32_t neededTris);
    /// A range of `triCount` triangles in the arena: a freed range that fits,
    /// else the arena's end; UINT32_MAX when the arena is full (the mesh then
    /// stays out of the ray world, nothing else is touched).
    uint32_t allocTriRange(SceneGpu& gpu, VkCommandBuffer cmd, uint32_t triCount);
    /// Give a range back once the frames in flight that read it have retired.
    void releaseTriRange(SceneGpu& gpu, uint32_t offset, uint32_t count);
    /// A mesh's triangle attributes (RtTri) to bake into triBuf_ at
    /// `dstOffset`, from its vertices and indices: queued, and all of a
    /// frame's baked together by flushTriBakes once its BLAS builds are
    /// recorded. (A bake dispatched between two builds, with nothing ordering
    /// it against the next one, lost the device: a room's first frame builds
    /// twenty-odd.) `sentLight`: the vertices are a fragment hook's bake,
    /// the light it sends on where the tangent was (RtTri's emissive).
    void queueTriBake(VkBuffer vb, VkBuffer ib, uint32_t triCount, uint32_t dstOffset, bool sentLight = false);
    void flushTriBakes(SceneGpu& gpu, VkCommandBuffer cmd);
    void dispatchBakeSkinned(SceneGpu& gpu, VkCommandBuffer cmd, VkBuffer srcVb, VkBuffer skinBuf,
                             VkBuffer dstVb, const VkDescriptorBufferInfo& paletteUbo, uint32_t vertexCount);
    StaticBlas* ensureStaticBlas(SceneGpu& gpu, VkCommandBuffer cmd, const MeshDraw& draw,
                                 uint64_t frameIndex);
    // Skinned meshes (scene_rt_skinned.cpp): each one is readied
    // as it is met, then all are posed, moved by their vertex hooks, and
    // their BLASes built together. `draw` is read again by the flush.
    DynamicBlas* prepareSkinnedBlas(SceneGpu& gpu, VkCommandBuffer cmd, const MeshDraw& draw,
                                    const float* bonePalette, size_t boneFloats, uint64_t frameIndex,
                                    HookBakeFlags& outFlags);
    void flushSkinnedBlas(SceneFrame& frame, VkCommandBuffer cmd);
    struct SkinnedBuild {
        HookBakePipeline* hook = nullptr;   // its vertex hook's bake, when it has one
        const MeshDraw* draw = nullptr;
        VkBuffer vertices = VK_NULL_HANDLE, skin = VK_NULL_HANDLE, posed = VK_NULL_HANDLE;
        VkDescriptorBufferInfo palette{};
        uint32_t vertexCount = 0;
        VkAccelerationStructureGeometryKHR geom{};
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        uint32_t triCount = 0;
        bool create = false;
        VkDeviceSize scratch = 0;
    };
    std::vector<SkinnedBuild> skinnedBuilds_;
    DynamicBlas* updateDynamicVertexBlas(SceneGpu& gpu, VkCommandBuffer cmd, const MeshDraw& draw,
                                         uint64_t frameIndex);
    bool buildVoxelAabbBlas(SceneGpu& gpu, VkCommandBuffer cmd, const std::vector<VkAabbPositionsKHR>& aabbs);
    bool ensureAtlasTile(SceneGpu& gpu, uint32_t nodeId, const NodeTexture& tex, uint64_t frameIndex, float outUv[4]);
    void destroyAsDeferred(SceneGpu& gpu, VkAccelerationStructureKHR& as, SceneVkBuffer& storage);
    void pruneUnusedBlas(SceneGpu& gpu, uint64_t currentFrame);
    /// Drops the BLASes of meshes whose buffers are gone (`freed`, their vertices).
    void dropFreedBlas(SceneGpu& gpu, std::vector<VkBuffer> freed, uint64_t currentFrame);

    // Helpers implemented in scene_rt_hooks_and_instances.cpp
    bool ensureEmitInstPipeline(SceneGpu& gpu);
    bool ensureHookBakeLayout(SceneGpu& gpu);
    void cleanupHookAndInstancePipelines(SceneGpu& gpu);
    bool ensureGpuTlasBuffers(SceneGpu& gpu, uint32_t totalInstances);
    void dispatchEmitGpuInstances(SceneGpu& gpu, VkCommandBuffer cmd, const GpuInstanceBatch& batch);
    /// The draw's hook's bake, compiled the first time it is asked for; null
    /// while it is being built, and when it cannot be.
    HookBakePipeline* hookBakePipeline(SceneGpu& gpu, const MeshDraw& draw);
    /// Run it over the draw's vertices from `src` into `dst` (they may be one
    /// buffer: each vertex is read before it is written).
    bool dispatchHookBake(SceneFrame& frame, VkCommandBuffer cmd, HookBakePipeline& hp, const MeshDraw& draw,
                          VkBuffer src, VkBuffer dst);
    DynamicBlas* updateCustomHookBlas(SceneFrame& frame, VkCommandBuffer cmd, const MeshDraw& draw,
                                      const MeshNode& node, uint64_t frameIndex, HookBakeFlags& outFlags);

    // Helpers implemented in scene_rt_queries.cpp
    bool ensureQueryPipeline(SceneGpu& gpu);
    bool ensureTensorQueryPipeline(SceneGpu& gpu);
    void cleanupQueryPipelines(SceneGpu& gpu);
    bool ensurePersistentVoxelRegs(SceneGpu& gpu, VkDeviceSize bytes);
    void updatePersistentRtSet(SceneGpu& gpu, VkBuffer geomBuf, VkDeviceSize geomBytes,
                               VkBuffer voxelRegsBuf, VkDeviceSize voxelRegsBytes,
                               const void* voxelPoolPtr, const double eyeWorld[3], uint32_t voxelNodeId);
    VkDescriptorSet allocateQueryRtSet(SceneGpu& gpu) const;
    void recordAsyncRays(SceneFrame& frame, VkCommandBuffer cmd, VkDescriptorSet rtSet, const double eyeWorld[3]);

    SceneVkDevice* device_ = nullptr;
    bool available_ = false;
    bool worldReady_ = false;
    bool worldFailed_ = false;
    bool bakeTriFailed_ = false;
    bool bakeSkinFailed_ = false;
    bool emitInstFailed_ = false;
    bool hookLayoutFailed_ = false;
    // Colour-only hook bakes are paid for from a credit of this many vertices
    // a frame (updateCustomHookBlas); the frame it was last given in.
    static constexpr int64_t kRebakeVertsPerFrame = 65536;
    uint64_t rebakeFrame_ = ~0ull;
    int64_t rebakeCredit_ = 0;
    bool queryPipeFailed_ = false;
    bool tensorQueryPipeFailed_ = false;
    uint64_t frameSerial_ = 0;
    // buildFrame's lists, kept between frames so a frame allocates none:
    // the frame's mesh and instanced nodes by id (sorted), its TLAS
    // instances, their geometry records and GPU-emitted batches.
    std::vector<std::pair<uint32_t, const MeshNode*>> frameMeshNodes_;
    std::vector<std::pair<uint32_t, const InstancedMeshNode*>> frameInstNodes_;
    /// One of the many instances of a set (frameSets_) that there may be room for: `far` is how far
    /// off it is, squared, weighed by what it is worth.
    struct InstancePick {
        float far;
        uint32_t set, row, mask;
    };
    std::vector<InstancePick> framePicks_;
    std::vector<float> framePickFars_;
    std::vector<const MeshDraw*> frameSets_;
    std::vector<VkAccelerationStructureInstanceKHR> frameInstances_;
    std::vector<RtGeomGpu> frameGeoms_;
    std::vector<GpuInstanceBatch> frameGpuBatches_;

    // Shared Set 3 layout:
    //   0: TLAS, 1: rt_geoms, 2: rt_tris, 3: rt_atlas, 4: rt_cache, 5..11: voxel_*
    VkDescriptorSetLayout rtSetLayout_ = VK_NULL_HANDLE;

    // Bake compute pipelines (Set 0 only)
    VkDescriptorSetLayout bakeTriLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout bakeTriPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline bakeTriPipe_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout bakeSkinLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout bakeSkinPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline bakeSkinPipe_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout emitInstLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout emitInstPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline emitInstPipe_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout bakeHookSet3Layout_ = VK_NULL_HANDLE;
    VkPipelineLayout bakeHookPipeLayout_ = VK_NULL_HANDLE;
    std::unordered_map<std::string, HookBakePipeline> hookBakePipes_;

    // Persistent GPU resources
    SceneVkBuffer scratchBuf_;
    SceneVkBuffer tlasInstBuf_;
    uint32_t tlasInstCapacity_ = 0;
    SceneVkBuffer rtGeomBuf_;
    uint32_t rtGeomCapacity_ = 0;
    SceneVkBuffer triBuf_;
    uint32_t triCapacity_ = 0;
    uint32_t triCursor_ = 0;   // the arena's high-water mark
    uint64_t memoryTris_ = 0;  // how many a twelfth of the device's memory holds (0: not asked yet)
    bool full_ = false;        // a mesh found no room since the last prune
    bool saidFull_ = false;    // (told once: a mesh found no room in it)
    // The arena's freed ranges (offset → count), coalesced. Shared, so a
    // release still deferred when the arena is torn down lands in a list
    // nothing reads any more.
    struct TriFreeList { std::map<uint32_t, uint32_t> ranges; };
    std::shared_ptr<TriFreeList> triFree_ = std::make_shared<TriFreeList>();
    struct TriBake {
        VkBuffer vb, ib;
        uint32_t triCount, dstOffset;
        bool sentLight;
    };
    std::vector<TriBake> triBakes_;   // queueTriBake's, until flushTriBakes
    SceneVkBuffer cacheBuf_;
    SceneVkBuffer dummySsbo_;
    SceneVkImage atlasImg_;
    std::array<AtlasSlot, kAtlasSlots> atlasSlots_{};
    std::unordered_map<uint32_t, uint32_t> nodeToAtlasSlot_;

    // BLAS caches
    std::unordered_map<uint64_t, StaticBlas> staticBlas_;    // keyed by (uint64_t)VkBuffer
    std::unordered_map<uint32_t, DynamicBlas> dynamicBlas_;  // keyed by nodeId
    VoxelBlas voxelBlas_;

    // Active TLAS (retired via defer() on rebuild)
    VkAccelerationStructureKHR tlas_ = VK_NULL_HANDLE;
    SceneVkBuffer tlasStorage_;
    uint32_t tlasInstanceCount_ = 0;

    // Hardware ray-query batch service (scene_rt_queries.cpp)
    static constexpr uint32_t kAsyncQueryRing = 3;
    struct AsyncRaySlot {
        SceneVkBuffer rayBuf;      // device-local input rays (2 vec4s/ray)
        SceneVkBuffer hitDevBuf;   // device-local output hits (2 vec4s/ray)
        SceneVkBuffer hitReadBuf;  // host-visible cached readback hits
        std::vector<RtRayQueryDesc> rays;
        uint32_t capacity = 0;
        uint32_t count = 0;
        uint64_t batchId = 0;
        uint64_t ticket = 0;
        bool recorded = false;
        bool pending = false;
    };
    VkDescriptorSetLayout querySetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout queryPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline queryPipe_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout tensorQuerySetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout tensorQueryPipeLayout_ = VK_NULL_HANDLE;
    VkPipeline tensorQueryPipe_ = VK_NULL_HANDLE;
    struct LastRtBindings {
        VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
        VkBuffer geomBuf = VK_NULL_HANDLE;
        VkDeviceSize geomBytes = 0;
        VkBuffer voxelRegsBuf = VK_NULL_HANDLE;
        VkDeviceSize voxelRegsBytes = 0;
        VkDescriptorBufferInfo voxelBufs[6]{};
    } lastRtBindings_{};
    bool persistentRtReady_ = false;
    double lastTlasEye_[3] = {0.0, 0.0, 0.0};
    uint32_t primaryVoxelNodeId_ = 0;
    SceneVkBuffer voxelRegsBuf_;
    VkDeviceSize voxelRegsCap_ = 0;
    std::vector<RtRayQueryDesc> queuedAsyncRays_;
    uint32_t queuedAsyncMask_ = kMaskVisible;
    uint64_t queuedAsyncBatchId_ = 0;
    uint64_t nextAsyncBatchId_ = 1;
    uint64_t lastPolledBatchId_ = 0;
    std::array<AsyncRaySlot, kAsyncQueryRing> asyncRing_{};
    uint32_t asyncNextSlot_ = 0;
    // Reusable scratch buffers for immediate `raycastBatch`
    SceneVkBuffer syncRayBuf_;
    SceneVkBuffer syncHitDevBuf_;
    SceneVkBuffer syncHitReadBuf_;
    uint32_t syncQueryCap_ = 0;
};

/// Builds/updates SceneRayWorld BLASes and the camera-relative TLAS before
/// PassRtGi, PassRtReflections, and PassDeferredLight.
class PassRtBuild final : public ScenePass {
public:
    explicit PassRtBuild(PassVoxelDag& voxelDag) : voxelDag_(voxelDag) {}

    const char* name() const override { return "rt-build"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    bool apart(const SceneFrame& frame) const override;
    void recordApart(SceneFrame& frame, VkCommandBuffer cmd) override;
    void releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) override;
    void cleanup(SceneGpu&) override {}

private:
    PassVoxelDag& voxelDag_;
};

}  // namespace bro::scene::vk
