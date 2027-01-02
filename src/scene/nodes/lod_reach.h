#pragma once

// Which levels of an instanced mesh's LOD chain hold a row at all. A level is
// drawn where its rows lie within a band of distances from the eye, and most
// levels of a node have none there: such a one need not be prepared, culled
// or recorded. The rows are measured once, and again only when the eye has
// come so far that the answer for some level may be another: no row's
// distance changes by more than the eye has moved.
//
// Where few rows are in or near a level's band they are remembered, and the
// level can be asked whether a view holds any of them: a node's rows may stand
// all over the land, so that its own box is in every view.

#include <bromath/aabb.h>
#include <bromath/frustum.h>
#include <bromath/mat.h>
#include <bromath/sphere.h>
#include <bromath/vec.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bro::scene {

class LodReach {
public:
    struct Band {
        float from = 0.0f;
        float to = 0.0f;   // 0: no end
        bool operator==(const Band&) const = default;
    };
    /// What the rows are: `generation` and `boundsGeneration` change with them
    /// and with the bounds of what stands at each.
    struct Rows {
        const float* data;   // 16 floats a row, three rows of a matrix first
        size_t count;
        uint64_t generation, boundsGeneration;
        bromath::AABB3 bounds;
    };

    /// Whether band k may hold a row, for each k: never false for one that
    /// does. Good until the next call.
    std::span<const uint8_t> reached(const Rows& rows, const bromath::Mat4& world, bromath::Vec3 eye,
                                     std::span<const Band> bands);

    /// Whether `view` may hold a row of band k, as reached() was last asked:
    /// never false for one that does. `margin`: how far past its bounds a row
    /// may draw.
    bool seen(size_t k, const bromath::Frustum& view, float margin) const;

    /// How often the rows were measured (for tests).
    uint32_t measured() const { return measured_; }

private:
    void measure(const Rows& rows, const bromath::Mat4& world, bromath::Vec3 eye);

    /// The rows in a band or within kAbout of it, if they are kFew at most.
    struct Near {
        std::vector<bromath::Sphere> rows;
        bool few = true;
    };
    static constexpr size_t kFew = 64;
    static constexpr float kAbout = 30.0f;

    std::vector<Band> bands_;
    std::vector<Near> near_;
    std::vector<uint8_t> reached_;
    bromath::Mat4 world_{};
    bromath::Vec3 eye_{};
    float good_ = -1.0f;   // how far from eye_ the answer holds
    size_t count_ = 0;
    uint64_t generation_ = 0, boundsGeneration_ = 0;
    uint32_t measured_ = 0;
};

}  // namespace bro::scene
