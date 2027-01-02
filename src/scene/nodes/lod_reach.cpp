#include "scene/nodes/lod_reach.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace bro::scene {

using bromath::Vec3;

std::span<const uint8_t> LodReach::reached(const Rows& rows, const bromath::Mat4& world, Vec3 eye,
                                           std::span<const Band> bands) {
    const bool same = good_ >= 0.0f && count_ == rows.count && generation_ == rows.generation &&
                      boundsGeneration_ == rows.boundsGeneration && std::ranges::equal(bands_, bands) &&
                      std::memcmp(world_.data, world.data, sizeof(world.data)) == 0;
    if (!same || !(bromath::vlen(eye - eye_) <= good_)) {
        bands_.assign(bands.begin(), bands.end());
        count_ = rows.count;
        generation_ = rows.generation;
        boundsGeneration_ = rows.boundsGeneration;
        measure(rows, world, eye);
    }
    return reached_;
}

void LodReach::measure(const Rows& rows, const bromath::Mat4& world, Vec3 eye) {
    ++measured_;
    world_ = world;
    eye_ = eye;
    const float* m = world.data;
    const Vec3 cx{m[0], m[1], m[2]}, cy{m[4], m[5], m[6]}, cz{m[8], m[9], m[10]};
    const Vec3 t = Vec3{m[12], m[13], m[14]} - eye;
    const float wide = std::max({bromath::vlen(cx), bromath::vlen(cy), bromath::vlen(cz)});
    const Vec3 mid = (rows.bounds.min + rows.bounds.max) * 0.5f;
    // (With the row's own place in it, which rays measure from.)
    const float radius = std::max(0.5f * bromath::vlen(rows.bounds.max - rows.bounds.min), bromath::vlen(mid)) * wide;

    // A band's depth: how far the row deepest in it (its sphere) is from
    // leaving it, or, below 0, how far the row nearest to it is from entering.
    constexpr float kNone = -std::numeric_limits<float>::infinity();
    thread_local std::vector<float> depth;
    depth.assign(bands_.size(), kNone);
    near_.resize(bands_.size());
    for (Near& n : near_) {
        n.rows.clear();
        n.few = true;
    }
    for (size_t i = 0; i < rows.count; ++i) {
        const float* o = rows.data + i * 16;
        const float x = o[0] * mid.x + o[1] * mid.y + o[2] * mid.z + o[3];
        const float y = o[4] * mid.x + o[5] * mid.y + o[6] * mid.z + o[7];
        const float z = o[8] * mid.x + o[9] * mid.y + o[10] * mid.z + o[11];
        const float scale2 = std::max({o[0] * o[0] + o[4] * o[4] + o[8] * o[8],
                                       o[1] * o[1] + o[5] * o[5] + o[9] * o[9],
                                       o[2] * o[2] + o[6] * o[6] + o[10] * o[10]});
        const Vec3 from = cx * x + cy * y + cz * z + t;
        const float away = bromath::vlen(from), r = radius * std::sqrt(scale2);
        for (size_t k = 0; k < bands_.size(); ++k) {
            const Band& b = bands_[k];
            float in = b.from > 0.0f ? away + r - b.from : std::numeric_limits<float>::max();
            if (b.to > 0.0f) in = std::min(in, b.to - (away - r));
            depth[k] = std::max(depth[k], in);
            Near& n = near_[k];
            // (Not a number: near, and seen by every view.)
            if (n.few && !(in < -kAbout)) {
                n.few = n.rows.size() < kFew;
                if (n.few) n.rows.push_back({from + eye, r});
            }
        }
    }
    // (A little is kept back for rounding, a world's width from its origin.)
    const float slack = 0.01f + 1e-5f * (bromath::vlen(eye) + bromath::vlen(t));
    reached_.assign(bands_.size(), 0);
    good_ = std::numeric_limits<float>::max();
    for (size_t k = 0; k < bands_.size(); ++k) {
        // (Not a number: a row that is none says nothing, and is drawn.)
        reached_[k] = !(depth[k] < -slack);
        if (depth[k] != kNone) good_ = std::min(good_, std::max(std::abs(depth[k]) - slack, 0.0f));
        // (Farther on, a row not remembered may be in the band.)
        if (near_[k].few) good_ = std::min(good_, std::max(kAbout - slack, 0.0f));
    }
}

bool LodReach::seen(size_t k, const bromath::Frustum& view, float margin) const {
    if (k >= near_.size() || !near_[k].few) return true;
    for (const bromath::Sphere& s : near_[k].rows) {
        const float slack = 0.01f + 1e-5f * bromath::vlen(s.center);
        if (bromath::fintersects(view, bromath::Sphere{s.center, s.radius + margin + slack})) return true;
    }
    return false;
}

}  // namespace bro::scene
