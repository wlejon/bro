#include "scene/nodes/shared_geometry.h"

#include "scene/texture_source.h"

#include <bromesh/analysis/bbox.h>
#include <bromesh/manipulation/normals.h>

#include <algorithm>
#include <cmath>

namespace bro::scene {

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
    if (!g->mesh.empty()) g->bounds = bromesh::computeBBox(g->mesh);
    for (size_t i = 3; i < g->mesh.vegetation.size(); i += 16)
        if (std::isfinite(g->mesh.vegetation[i])) g->vegetationHeight = std::max(g->vegetationHeight, g->mesh.vegetation[i]);
    g->generation = nextResourceGeneration();
    return g;
}

}  // namespace bro::scene
