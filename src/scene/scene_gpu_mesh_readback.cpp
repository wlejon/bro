#include "scene/scene_gpu_mesh_readback.h"

#include "render/vulkan_compute.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::scene {

bool readGpuMeshNodeGeometry(const MeshNode& mn,
                             render::VulkanCompute* compute,
                             bromesh::MeshData& outLocalMesh) {
    outLocalMesh.clear();
    const auto& extBuf = mn.externalVertexBuffer();
    if (!extBuf || !compute || !compute->available()) return false;

    const bromesh::MeshData& srcMesh = mn.currentMesh();
    if (srcMesh.indices.size() < 3) return false;

    const size_t bufVerts = static_cast<size_t>(extBuf->size() / 64ull);
    const size_t srcVerts = srcMesh.vertexCount();
    const size_t vertCount = srcVerts > 0 ? std::min(srcVerts, bufVerts) : bufVerts;
    if (vertCount == 0) return false;

    std::vector<float> packed(vertCount * 16u);
    if (!compute->read(*extBuf, 0, packed.data(), static_cast<VkDeviceSize>(packed.size() * sizeof(float)))) {
        return false;
    }

    outLocalMesh.positions.resize(vertCount * 3u);
    outLocalMesh.normals.resize(vertCount * 3u);
    for (size_t i = 0; i < vertCount; ++i) {
        const float* v = packed.data() + i * 16u;
        const float px = std::isfinite(v[0]) ? v[0] : 0.0f;
        const float py = std::isfinite(v[1]) ? v[1] : 0.0f;
        const float pz = std::isfinite(v[2]) ? v[2] : 0.0f;
        float nx = std::isfinite(v[3]) ? v[3] : 0.0f;
        float ny = std::isfinite(v[4]) ? v[4] : 1.0f;
        float nz = std::isfinite(v[5]) ? v[5] : 0.0f;
        const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nl > 1e-6f) {
            nx /= nl; ny /= nl; nz /= nl;
        } else {
            nx = 0.0f; ny = 1.0f; nz = 0.0f;
        }
        outLocalMesh.positions[i * 3u + 0u] = px;
        outLocalMesh.positions[i * 3u + 1u] = py;
        outLocalMesh.positions[i * 3u + 2u] = pz;
        outLocalMesh.normals[i * 3u + 0u] = nx;
        outLocalMesh.normals[i * 3u + 1u] = ny;
        outLocalMesh.normals[i * 3u + 2u] = nz;
    }

    outLocalMesh.indices.reserve(srcMesh.indices.size());
    const size_t triCount = srcMesh.indices.size() / 3u;
    for (size_t t = 0; t < triCount; ++t) {
        const uint32_t i0 = srcMesh.indices[t * 3u + 0u];
        const uint32_t i1 = srcMesh.indices[t * 3u + 1u];
        const uint32_t i2 = srcMesh.indices[t * 3u + 2u];
        if (i0 < vertCount && i1 < vertCount && i2 < vertCount) {
            outLocalMesh.indices.push_back(i0);
            outLocalMesh.indices.push_back(i1);
            outLocalMesh.indices.push_back(i2);
        }
    }
    return !outLocalMesh.indices.empty();
}

bool readGpuInstancedRows(const InstancedMeshNode& im,
                          render::VulkanCompute* compute,
                          size_t maxInstances,
                          std::vector<std::array<float, 12>>& outRows) {
    outRows.clear();
    const auto& rowsBuf = im.instanceRowsBuffer();
    if (!rowsBuf || !compute || !compute->available()) return false;

    size_t liveCount = im.instanceCount();
    if (liveCount == 0 || maxInstances == 0) return true;

    if (const auto& countBuf = im.instanceCountBuffer()) {
        const VkDeviceSize byteOffset = static_cast<VkDeviceSize>(im.instanceCountWord()) * sizeof(uint32_t);
        if (byteOffset + sizeof(uint32_t) <= countBuf->size()) {
            uint32_t gpuCount = 0;
            if (compute->read(*countBuf, byteOffset, &gpuCount, sizeof(uint32_t))) {
                liveCount = std::min<size_t>(liveCount, gpuCount);
            }
        }
    }

    const size_t bufRows = static_cast<size_t>(rowsBuf->size() / 64ull);
    liveCount = std::min({liveCount, maxInstances, bufRows});
    if (liveCount == 0) return true;

    std::vector<float> raw(liveCount * 16u);
    if (!compute->read(*rowsBuf, 0, raw.data(), static_cast<VkDeviceSize>(raw.size() * sizeof(float)))) {
        return false;
    }

    outRows.resize(liveCount);
    for (size_t i = 0; i < liveCount; ++i) {
        const float* src = raw.data() + i * 16u;
        for (int k = 0; k < 12; ++k) outRows[i][k] = src[k];
    }
    return true;
}

}  // namespace bro::scene
