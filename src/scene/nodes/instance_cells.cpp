#include "scene/nodes/instance_cells.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene {

using bromath::AABB3;
using bromath::Vec3;

bool InstanceCells::meet(const Rows& rows, const bromath::Mat4& world, const bromath::Frustum& view, float margin,
                         uint32_t render) {
    const bool same = made_ && generation_ == rows.generation && count_ == rows.count &&
                      std::memcmp(&bounds_, &rows.bounds, sizeof(bounds_)) == 0;
    if (!same) {
        // (Many rows: once they have stayed the same from one render to the next.)
        if (rows.count > kMany && (asked_ != rows.generation || askedAt_ == render)) {
            if (asked_ != rows.generation) {
                asked_ = rows.generation;
                askedAt_ = render;
            }
            return true;
        }
        make(rows);
    }
    // The view's planes in the node's space, each moved out by the margin.
    const float* m = world.data;
    const Vec3 cx{m[0], m[1], m[2]}, cy{m[4], m[5], m[6]}, cz{m[8], m[9], m[10]}, t{m[12], m[13], m[14]};
    bromath::Frustum own = view;
    for (bromath::Plane& p : own.planes) {
        const Vec3 n = p.normal;
        // (A little over for rounding, a world's width from its origin.)
        const float slack = 0.01f + 1e-5f * (bromath::vlen(t) + std::abs(p.d));
        p.d += bromath::vdot(n, t) + (margin + slack) * bromath::vlen(n);
        p.normal = Vec3{bromath::vdot(n, cx), bromath::vdot(n, cy), bromath::vdot(n, cz)};
    }
    for (const AABB3& box : boxes_)
        if (bromath::fintersects(own, box)) return true;
    return false;
}

void InstanceCells::make(const Rows& rows) {
    ++made_;
    generation_ = rows.generation;
    count_ = rows.count;
    bounds_ = rows.bounds;
    boxes_.clear();
    thread_local std::vector<AABB3> each;
    each.clear();
    const Vec3 mid = (rows.bounds.min + rows.bounds.max) * 0.5f, half = (rows.bounds.max - rows.bounds.min) * 0.5f;
    for (size_t i = 0; i < rows.count; ++i) {
        const float* o = rows.data + i * 16;
        Vec3 c, h;
        float* at[2] = {&c.x, &h.x};
        for (int r = 0; r < 3; ++r) {
            const float* q = o + r * 4;
            at[0][r] = q[0] * mid.x + q[1] * mid.y + q[2] * mid.z + q[3];
            at[1][r] = std::abs(q[0]) * half.x + std::abs(q[1]) * half.y + std::abs(q[2]) * half.z;
        }
        const AABB3 box{c - h, c + h};
        const float sum = box.min.x + box.min.y + box.min.z + box.max.x + box.max.y + box.max.z;
        // (Not a number, or no bounds at all: every view may hold it.)
        if (!std::isfinite(sum)) {
            constexpr float kAll = 1e30f;
            boxes_.assign(1, AABB3{{-kAll, -kAll, -kAll}, {kAll, kAll, kAll}});
            return;
        }
        each.push_back(box);
    }
    // Halved by the longer side of where their middles lie until few are left together.
    const size_t together = std::max<size_t>(1, (rows.count * 2 + kMost - 1) / kMost);
    const auto halve = [&](auto& self, size_t from, size_t to) -> void {
        AABB3 all = bromath::aempty3(), mids = bromath::aempty3();
        for (size_t i = from; i < to; ++i) {
            all = bromath::amerge(all, each[i]);
            mids = bromath::aexpand(mids, each[i].min + each[i].max);
        }
        if (to - from <= together) {
            boxes_.push_back(all);
            return;
        }
        const Vec3 wide = mids.max - mids.min;
        float Vec3::*axis = wide.x >= wide.y && wide.x >= wide.z ? &Vec3::x : wide.y >= wide.z ? &Vec3::y : &Vec3::z;
        const size_t half2 = from + (to - from) / 2;
        std::nth_element(each.begin() + static_cast<std::ptrdiff_t>(from), each.begin() + static_cast<std::ptrdiff_t>(half2),
                         each.begin() + static_cast<std::ptrdiff_t>(to), [axis](const AABB3& a, const AABB3& b) {
                             return a.min.*axis + a.max.*axis < b.min.*axis + b.max.*axis;
                         });
        self(self, from, half2);
        self(self, half2, to);
    };
    if (!each.empty()) halve(halve, 0, each.size());
}

}  // namespace bro::scene
