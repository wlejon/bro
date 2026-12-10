#pragma once

// Where an instanced mesh's rows lie, a box a block of them
// (InstancedMeshNode::setInstanceBlocks): block b is rows b * per to
// (b + 1) * per - 1, and its box (node space) holds their cull spheres; an
// empty box is a block with nothing in it. A view asks for the blocks it
// reaches (PassDrawCounts), so a node spread about the eye costs a view the
// rows near it, and one that reaches none nothing.

#include <bromath/aabb.h>
#include <bromath/frustum.h>

#include <cstdint>
#include <vector>

namespace bro::scene {

class InstanceBlocks {
public:
    InstanceBlocks(uint32_t per, std::vector<bromath::AABB3> boxes);

    uint32_t per() const { return per_; }
    size_t count() const { return boxes_.size(); }

    /// The blocks a view reaches, appended to `out`: its planes relative to
    /// the eye, `model` the node's matrix (column major) relative to it too,
    /// and the distances from the eye within which a row is drawn (0: none).
    void collect(const bromath::Frustum& eyeFrustum, const float* model, float minDistance, float maxDistance,
                 std::vector<uint32_t>& out) const;

private:
    // A tree over the boxes: a node's children follow it, the first at once,
    // the second at `second`; a leaf (second 0) holds order_[first, first + n).
    struct Node {
        bromath::AABB3 box;
        uint32_t second, first, n;
    };
    uint32_t build(uint32_t first, uint32_t n);

    uint32_t per_;
    std::vector<bromath::AABB3> boxes_;
    std::vector<uint32_t> order_;
    std::vector<Node> nodes_;
};

}  // namespace bro::scene
