#pragma once

// Where an instanced mesh's rows stand, as a few boxes of rows near one
// another. A node's rows may be all over the land (every oak of a country), so
// that its own box is in every view; these say whether a view holds any of them.

#include <bromath/aabb.h>
#include <bromath/frustum.h>
#include <bromath/mat.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bro::scene {

class InstanceCells {
public:
    struct Rows {
        const float* data;   // 16 floats a row, three rows of a matrix first
        size_t count;
        uint64_t generation;    // changes with them
        bromath::AABB3 bounds;  // of what stands at each
    };

    /// Whether `view` may hold any of the rows under `world`: never false for
    /// one that does. `margin`: how far past its bounds a row may draw (m).
    /// The boxes are made when first asked for and again once the rows have
    /// changed; of many rows that are written anew every render (`render`: which
    /// this is) none are made, and every view may hold them.
    bool meet(const Rows& rows, const bromath::Mat4& world, const bromath::Frustum& view, float margin,
              uint32_t render);

    /// How often the boxes were made (for tests).
    uint32_t made() const { return made_; }

private:
    void make(const Rows& rows);

    static constexpr size_t kMany = 256;   // rows
    static constexpr size_t kMost = 64;    // boxes

    std::vector<bromath::AABB3> boxes_;   // node space
    bromath::AABB3 bounds_{};
    size_t count_ = 0;
    uint64_t generation_ = 0, asked_ = 0;
    uint32_t askedAt_ = 0, made_ = 0;
};

}  // namespace bro::scene
