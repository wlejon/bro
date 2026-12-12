#pragma once
// On-demand GPU ComputeBuffer readback helpers for MeshNode (64-byte PackedVertex)
// and InstancedMeshNode (64-byte instance rows + optional GPU u32 count buffer).
// Shared by bro.eye.structure and bro.ai.game.bakeNavMesh({ fromScene }).

#include <bromesh/mesh_data.h>

#include <array>
#include <cstddef>
#include <vector>

namespace bro::render {
class VulkanCompute;
}  // namespace bro::render

namespace bro::scene {

class MeshNode;
class InstancedMeshNode;

/// Read live 64-byte PackedVertex records from `mn.externalVertexBuffer()` into `outLocalMesh`
/// (positions, normals, and indices from `mn.currentMesh()`). Returns false if the node has no
/// external GPU vertex buffer or readback fails.
bool readGpuMeshNodeGeometry(const MeshNode& mn,
                             render::VulkanCompute* compute,
                             bromesh::MeshData& outLocalMesh);

/// Read live 12-float affine instance rows from `im.instanceRowsBuffer()` (honoring
/// `im.instanceCountBuffer()` / `im.instanceCountWord()` when bound). Returns false if
/// the node has no GPU instance rows buffer or readback fails.
bool readGpuInstancedRows(const InstancedMeshNode& im,
                          render::VulkanCompute* compute,
                          size_t maxInstances,
                          std::vector<std::array<float, 12>>& outRows);

}  // namespace bro::scene
