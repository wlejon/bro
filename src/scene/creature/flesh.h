#pragma once

// An animal's body from tapered volumes: each a cone with round ends laid
// along a bone, run together where they meet (a soft union of their distance
// fields), surfaced as one mesh (a vertex in each grid cell the surface
// crosses, at the mean of its edge crossings) and skinned to the bones whose
// flesh lies nearest each vertex.

#include <bromath/vec.h>

#include <cstdint>
#include <vector>

namespace bro::scene::creature {

struct FleshPart {
    bromath::Vec3 a{0, 0, 0}, b{0, 0, 0};
    float ra = 0.0f, rb = 0.0f;
    float flat = 1.0f;   // how wide it is for its height (1: round)
    int bone = 0;
};

struct FleshOptions {
    float cell = 0.0125f;   // the surface's grain (m)
    float melt = 0.011f;    // how softly parts run together (m)
    float share = 0.026f;   // how far from a bone's own flesh it still holds (m)
};

struct FleshMesh {
    std::vector<float> positions, normals;   // xyz per vertex
    std::vector<uint32_t> indices;
    std::vector<float> weights;              // 4 per vertex
    std::vector<uint32_t> bones;             // 4 per vertex
};

/// False when there are no parts or the grid would pass `maxCells`.
bool buildFlesh(const std::vector<FleshPart>& parts, const FleshOptions& opts, FleshMesh& out,
                size_t maxCells = size_t(64) << 20);

} // namespace bro::scene::creature
