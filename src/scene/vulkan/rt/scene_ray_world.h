#pragma once

// Hardware Ray-Tracing Acceleration Structure & Proxy Scene (SceneRayWorld).
//
// Owns:
//   - Cached static triangle BLASes (keyed by vertex buffer handle, always
//     slicing 1 copy of GpuMesh::repeated buffers) + unified 32 B/tri RtTri SSBO
//   - Dynamic vertex-baked BLASes for SkinnedMeshNode (via rt_bake_skinned)
//   - Procedural AABB BLASes for VoxelWorldNode regions (reusing PassVoxelDag's
//     synced GPU pools so secondary rays intersect full SVDAG geometry)
//   - 2048x2048 RGBA8 Material Proxy Atlas (16x16 grid of 128x128 tiles) for
//     textured albedo & alpha-cutout evaluation inside ray queries
//   - Per-frame camera-relative TLAS + RtGeom SSBO + shared 40 MB world-space
//     spatial-hash radiance cache (`rt_cache`) + Set 3 descriptor set
//
// All Vulkan resources retire via SceneVkDevice::defer() (never vkDeviceWaitIdle).

#include "scene/vulkan/frame/scene_pass.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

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

    // 1M cells * 10 u32 words * 4 bytes = 40 MB world-space spatial-hash radiance cache.
    static constexpr uint32_t kCacheCells = 1048576u;
    static constexpr uint32_t kCacheWords = 10u;
    static constexpr VkDeviceSize kCacheBytes =
        static_cast<VkDeviceSize>(kCacheCells) * kCacheWords * sizeof(uint32_t);

    // 2048x2048 RGBA8 Material Proxy Atlas: 16x16 grid of 128x128 tiles (256 slots).
    static constexpr uint32_t kAtlasSize = 2048u;
    static constexpr uint32_t kAtlasTile = 128u;
    static constexpr uint32_t kAtlasGrid = kAtlasSize / kAtlasTile;
    static constexpr uint32_t kAtlasSlots = kAtlasGrid * kAtlasGrid;

    // Unified RtTri SSBO arena capacity (2M triangles = 64 MB max, grown lazily).
    static constexpr uint32_t kRtTriBytes = 32u;
    static constexpr uint32_t kInitialTriCapacity = 1048576u;
    static constexpr uint32_t kMaxTriCapacity = 2097152u;

    // Per-frame TLAS instance cap (keeps build < 0.25 ms on huge instanced foliage worlds).
    static constexpr uint32_t kMaxTlasInstances = 16384u;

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
    void buildFrame(SceneFrame& frame, PassVoxelDag& voxelDag);

private:
    struct StaticBlas {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        SceneVkBuffer storage;
        VkDeviceAddress deviceAddress = 0;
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
        uint64_t bakedChangeGen = 0;
        uint64_t bakedEditGen = 0;
        bool bakedFragColor = false;
    };

    struct HookBakePipeline {
        VkPipeline pipeline = VK_NULL_HANDLE;
        bool bakesFragmentColor = false;
        bool failed = false;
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
    bool setupBlasPipelines(SceneGpu& gpu);
    void cleanupBlasPipelines(SceneGpu& gpu);
    VkDeviceAddress bufferAddress(VkBuffer buf) const;
    bool ensureScratch(SceneGpu& gpu, VkDeviceSize minBytes);
    bool ensureTriBuffer(SceneGpu& gpu, VkCommandBuffer cmd, uint32_t neededTris);
    uint32_t allocTriRange(SceneGpu& gpu, VkCommandBuffer cmd, uint32_t triCount);
    void dispatchBakeStaticTris(SceneGpu& gpu, VkCommandBuffer cmd, VkBuffer vb, VkBuffer ib,
                                uint32_t triCount, uint32_t dstOffset);
    void dispatchBakeSkinned(SceneGpu& gpu, VkCommandBuffer cmd, VkBuffer srcVb, VkBuffer skinBuf,
                             VkBuffer dstVb, const VkDescriptorBufferInfo& paletteUbo, uint32_t vertexCount);
    StaticBlas* ensureStaticBlas(SceneGpu& gpu, VkCommandBuffer cmd, const MeshDraw& draw,
                                 uint64_t frameIndex);
    DynamicBlas* updateSkinnedBlas(SceneGpu& gpu, VkCommandBuffer cmd, const MeshDraw& draw,
                                   const float* bonePalette, size_t boneFloats, uint64_t frameIndex);
    DynamicBlas* updateDynamicVertexBlas(SceneGpu& gpu, VkCommandBuffer cmd, const MeshDraw& draw,
                                         uint64_t frameIndex);
    bool buildVoxelAabbBlas(SceneGpu& gpu, VkCommandBuffer cmd, const std::vector<VkAabbPositionsKHR>& aabbs);
    bool ensureAtlasTile(SceneGpu& gpu, uint32_t nodeId, const NodeTexture& tex, uint64_t frameIndex, float outUv[4]);
    void destroyAsDeferred(SceneGpu& gpu, VkAccelerationStructureKHR& as, SceneVkBuffer& storage);
    void pruneUnusedBlas(SceneGpu& gpu, uint64_t currentFrame);

    // Helpers implemented in scene_rt_hooks_and_instances.cpp
    bool setupHookAndInstancePipelines(SceneGpu& gpu);
    void cleanupHookAndInstancePipelines(SceneGpu& gpu);
    bool ensureGpuTlasBuffers(SceneGpu& gpu, uint32_t totalInstances);
    void dispatchEmitGpuInstances(SceneGpu& gpu, VkCommandBuffer cmd, const GpuInstanceBatch& batch);
    DynamicBlas* updateCustomHookBlas(SceneFrame& frame, VkCommandBuffer cmd, const MeshDraw& draw,
                                      const MeshNode& node, uint64_t frameIndex, bool& outBakesFragColor);

    SceneVkDevice* device_ = nullptr;
    bool available_ = false;
    uint64_t frameSerial_ = 0;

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
    uint32_t triCursor_ = 0;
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
    void releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) override;
    void cleanup(SceneGpu&) override {}

private:
    PassVoxelDag& voxelDag_;
};

}  // namespace bro::scene::vk
