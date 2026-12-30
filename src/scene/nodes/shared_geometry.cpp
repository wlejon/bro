#include "scene/nodes/shared_geometry.h"

#include "scene/texture_source.h"
#include "util/log.h"

#include <bromesh/analysis/bbox.h>
#include <bromesh/manipulation/normals.h>

#include <algorithm>
#include <cmath>

namespace bro::scene {

bromath::AABB3 drawnBounds(const bromesh::MeshData& mesh) {
    const int count = static_cast<int>(mesh.vertexCount());
    int skipped = 0;
    const bromath::AABB3 box = bromath::afromPoints(mesh.positions.data(), count, 3, &skipped);
    if (skipped > 0) {
        size_t first = 0;
        while (first < mesh.positions.size() && std::isfinite(mesh.positions[first])) ++first;
        LOG_WARN("mesh of %d vertices: %d have a position that is NaN or infinite, the first is vertex %zu's %c; "
                 "their triangles are not drawn",
                 count, skipped, first / 3, "xyz"[first % 3]);
    }
    return box;
}

std::shared_ptr<const SharedGeometry> SharedGeometry::make(bromesh::MeshData&& mesh, const bromesh::SkinData* skin) {
    auto g = std::make_shared<SharedGeometry>();
    g->mesh = std::move(mesh);
    if (skin) {
        size_t bones = skin->boneCount ? skin->boneCount : skin->inverseBindMatrices.size() / 16;
        if (bones == 0 || bones > 256 || skin->boneWeights.size() != skin->boneIndices.size() ||
            skin->boneWeights.size() != 4 * g->mesh.vertexCount())
            return nullptr;
        g->skin.bones = static_cast<int>(bones);
        g->skin.weights = skin->boneWeights;
        g->skin.joints.resize(skin->boneIndices.size());
        for (size_t i = 0; i < skin->boneIndices.size(); ++i)
            g->skin.joints[i] = static_cast<uint16_t>(skin->boneIndices[i] < bones ? skin->boneIndices[i] : 0);
    }
    // As MeshNode::setMesh: tangents for normal mapping where the mesh can have them.
    if (g->mesh.hasUVs() && g->mesh.hasNormals() && !g->mesh.hasTangents()) bromesh::generateTangents(g->mesh);
    if (!g->mesh.empty()) g->bounds = drawnBounds(g->mesh);
    for (size_t i = 3; i < g->mesh.vegetation.size(); i += 16)
        if (std::isfinite(g->mesh.vegetation[i])) g->vegetationHeight = std::max(g->vegetationHeight, g->mesh.vegetation[i]);
    g->generation = nextResourceGeneration();
    return g;
}

}  // namespace bro::scene
