// Skinned meshes in the ray world: each frame every skinned draw's vertices
// are posed by a compute bake into a buffer of its own (and moved on by its
// vertex hook's bake, when it has one that moves them), and then all their
// BLASes are refit (or first built) in one vkCmdBuildAccelerationStructures,
// each in its own part of the scratch buffer, between a single barrier
// before and one after. Refit one at a time, each behind barriers on the
// shared scratch, a herd's BLASes ran serially and cost 20 us apiece.
// The bakes wait for the plain meshes' builds too: one dispatched between two
// builds, with nothing ordering it against the next, loses the device.

#include "scene/vulkan/rt/scene_ray_world.h"

#include "render/vulkan_context.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

// The palette block the bake reads (SkinBones { bones: array<vec4<f32>, 1024> }).
constexpr VkDeviceSize kPaletteBytes = 1024 * 4 * sizeof(float);
// Whoever is nearer than twice this (m) is posed for the rays each frame; three times this, every third; and so on.
// (Seldomer nearer by, a galloping horse was darkened by where its own legs had been a frame ago.)
constexpr float kPosedEachFrame = 10.0f;
constexpr uint64_t kPosedSeldomest = 8;

/// What a pose is known again by.
uint64_t poseMark(const float* bones, size_t floats) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ floats;
    for (size_t i = 0; i + 1 < floats; i += 2) {
        uint64_t two;
        std::memcpy(&two, bones + i, sizeof(two));
        h = (h ^ two) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    return h;
}

VkDeviceSize alignUp(VkDeviceSize v, VkDeviceSize align) { return (v + align - 1) & ~(align - 1); }

}  // namespace

SceneRayWorld::DynamicBlas* SceneRayWorld::prepareSkinnedBlas(SceneGpu& gpu, VkCommandBuffer cmd,
                                                              const MeshDraw& draw, const float* bonePalette,
                                                              size_t boneFloats, uint64_t frameIndex,
                                                              HookBakeFlags& outFlags) {
    outFlags = {};
    if (draw.vertices == VK_NULL_HANDLE || draw.indices == VK_NULL_HANDLE || draw.skin == VK_NULL_HANDLE ||
        draw.vertexCount == 0 || draw.indexCount < 3 || !bonePalette || boneFloats < 16) {
        return nullptr;
    }
    // A hook that moves its vertices is run over them once they are posed, as
    // the vertex stage runs it. Without it the mesh would be shadowed, and
    // seen in reflections, where its bones alone have it: left out until its
    // bake is in.
    HookBakePipeline* hook = nullptr;
    if (draw.custom && draw.custom->hasVertexPos) {
        hook = hookBakePipeline(gpu, draw);
        if (!hook) return nullptr;
        outFlags.bakedFragColor = hook->bakesFragmentColor;
        outFlags.hookCutout = hook->hasFragmentDiscard;
        outFlags.voxelCarve = hook->usesVoxelCarve;
    }

    const uint32_t triCount = draw.indexCount / 3u;
    const VkDeviceSize vbBytes = static_cast<VkDeviceSize>(draw.vertexCount) * SceneGpuResources::kVertexStride;
    auto& entry = dynamicBlas_[draw.nodeId];
    // A level of detail swapped for another has other vertices: built anew.
    const bool needCreate = entry.as == VK_NULL_HANDLE || entry.vertexCount != draw.vertexCount ||
                            entry.indexCount != draw.indexCount || !entry.bakedVerts.isValid();
    // Posed anew each frame near by, and in turns the less often the farther off it is: the soft
    // light off it does not tell. (It goes where it goes every frame: that is its instance's.)
    const float away = std::hypot(draw.push.model[12], draw.push.model[13], draw.push.model[14]);
    const uint64_t every = std::clamp<uint64_t>(static_cast<uint64_t>(away / kPosedEachFrame), 1u, kPosedSeldomest);
    // And in the pose it is in there already, not at all (a hook may move it all the same).
    const uint64_t pose = poseMark(bonePalette, boneFloats) ^ (static_cast<uint64_t>(draw.geometry) * 0x9e3779b97f4a7c15ull);
    if (!needCreate && ((frameIndex + draw.nodeId) % every != 0 || (!hook && pose == entry.pose))) {
        entry.lastUsedFrame = frameIndex;
        return &entry;
    }
    if (needCreate) {
        destroyAsDeferred(gpu, entry.as, entry.storage);
        gpu.allocator.destroyBuffer(entry.bakedVerts);
        releaseTriRange(gpu, entry.triOffset, entry.triCount);
        entry.triCount = 0;
        const VkBufferUsageFlags vbUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        if (!gpu.allocator.createBuffer(vbBytes, vbUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, entry.bakedVerts)) {
            return nullptr;
        }
        entry.triOffset = allocTriRange(gpu, cmd, triCount);
        if (entry.triOffset == UINT32_MAX) return nullptr;
        entry.vertexCount = draw.vertexCount;
        entry.indexCount = draw.indexCount;
        entry.triCount = triCount;
    }

    const VkDescriptorBufferInfo ubo = gpu.device.frameUniform(
        bonePalette, std::min<VkDeviceSize>(boneFloats * sizeof(float), kPaletteBytes), kPaletteBytes);
    if (!ubo.buffer) return nullptr;
    entry.pose = pose;
    queueTriBake(entry.bakedVerts.buffer, draw.indices, triCount, entry.triOffset, outFlags.bakedFragColor);

    const auto& rt = gpu.device.context().rt();
    VkDevice dev = gpu.device.device();

    SkinnedBuild b;
    b.hook = hook;
    b.draw = &draw;
    b.vertices = draw.vertices;
    b.skin = draw.skin;
    b.posed = entry.bakedVerts.buffer;
    b.palette = ubo;
    b.vertexCount = draw.vertexCount;
    VkAccelerationStructureGeometryTrianglesDataKHR& tris = b.geom.geometry.triangles;
    tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tris.vertexData.deviceAddress = bufferAddress(entry.bakedVerts.buffer);
    tris.vertexStride = SceneGpuResources::kVertexStride;
    tris.maxVertex = draw.vertexCount - 1u;
    tris.indexType = VK_INDEX_TYPE_UINT32;
    tris.indexData.deviceAddress = bufferAddress(draw.indices);
    b.geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    b.geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    b.geom.flags = (draw.push.pbrParams[2] > 0.0f || outFlags.hookCutout) ? 0u : VK_GEOMETRY_OPAQUE_BIT_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
                 VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    info.geometryCount = 1;
    info.pGeometries = &b.geom;
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    rt.getAccelerationStructureBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &triCount,
                                          &sizes);

    if (needCreate) {
        const VkBufferUsageFlags asUsage =
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        if (!gpu.allocator.createBuffer(sizes.accelerationStructureSize, asUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                        entry.storage)) {
            return nullptr;
        }
        VkAccelerationStructureCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        ci.buffer = entry.storage.buffer;
        ci.size = sizes.accelerationStructureSize;
        ci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        if (rt.createAccelerationStructure(dev, &ci, nullptr, &entry.as) != VK_SUCCESS) {
            gpu.allocator.destroyBuffer(entry.storage);
            return nullptr;
        }
        VkAccelerationStructureDeviceAddressInfoKHR addrInfo{};
        addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        addrInfo.accelerationStructure = entry.as;
        entry.deviceAddress = rt.getAccelerationStructureDeviceAddress(dev, &addrInfo);
    }

    b.as = entry.as;
    b.triCount = triCount;
    b.create = needCreate;
    b.scratch = needCreate ? sizes.buildScratchSize : sizes.updateScratchSize;
    skinnedBuilds_.push_back(b);
    entry.lastUsedFrame = frameIndex;
    return &entry;
}

void SceneRayWorld::flushSkinnedBlas(SceneFrame& frame, VkCommandBuffer cmd) {
    if (skinnedBuilds_.empty()) return;
    SceneGpu& gpu = frame.gpu;
    const auto& rt = gpu.device.context().rt();
    const VkDeviceSize align = std::max<VkDeviceSize>(256, rt.props.minAccelerationStructureScratchOffsetAlignment);
    VkDeviceSize total = 0;
    for (const SkinnedBuild& b : skinnedBuilds_) total += alignUp(b.scratch, align);

    // The bakes, after the builds recorded so far (the plain meshes').
    VkMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    for (const SkinnedBuild& b : skinnedBuilds_)
        dispatchBakeSkinned(gpu, cmd, b.vertices, b.skin, b.posed, b.palette, b.vertexCount);

    // Their vertex hooks, over the vertices as posed.
    if (std::any_of(skinnedBuilds_.begin(), skinnedBuilds_.end(), [](const SkinnedBuild& b) { return b.hook; })) {
        VkMemoryBarrier posed{};
        posed.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        posed.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        posed.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                             &posed, 0, nullptr, 0, nullptr);
        for (const SkinnedBuild& b : skinnedBuilds_)
            if (b.hook) dispatchHookBake(frame, cmd, *b.hook, *b.draw, b.posed, b.posed);
    }

    // Every bake's vertices written before any build reads them.
    VkMemoryBarrier baked{};
    baked.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    baked.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    baked.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &baked, 0, nullptr, 0, nullptr);

    if (ensureScratch(gpu, total)) {
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos(skinnedBuilds_.size());
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(skinnedBuilds_.size());
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangePtrs(skinnedBuilds_.size());
        VkDeviceAddress at = (bufferAddress(scratchBuf_.buffer) + align - 1) & ~(align - 1);
        for (size_t i = 0; i < skinnedBuilds_.size(); ++i) {
            SkinnedBuild& b = skinnedBuilds_[i];
            VkAccelerationStructureBuildGeometryInfoKHR& info = infos[i];
            info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
                         VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
            info.mode = b.create ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR
                                 : VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
            info.srcAccelerationStructure = b.create ? VK_NULL_HANDLE : b.as;
            info.dstAccelerationStructure = b.as;
            info.geometryCount = 1;
            info.pGeometries = &b.geom;
            info.scratchData.deviceAddress = at;
            at += alignUp(b.scratch, align);
            ranges[i].primitiveCount = b.triCount;
            rangePtrs[i] = &ranges[i];
        }
        rt.cmdBuildAccelerationStructures(cmd, static_cast<uint32_t>(infos.size()), infos.data(), rangePtrs.data());
        // The scratch is the next build's, and the TLAS reads these.
        VkMemoryBarrier built{};
        built.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        built.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        built.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &built, 0, nullptr, 0,
                             nullptr);
    }
    skinnedBuilds_.clear();
}

}  // namespace bro::scene::vk
