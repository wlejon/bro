#include "scene/nodes/instance_blocks.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::scene {

using bromath::AABB3;
using bromath::Vec3;

InstanceBlocks::InstanceBlocks(uint32_t per, std::vector<AABB3> boxes) : per_(per), boxes_(std::move(boxes)) {
    order_.reserve(boxes_.size());
    for (uint32_t b = 0; b < boxes_.size(); ++b)
        if (!bromath::aisEmpty(boxes_[b])) order_.push_back(b);
    if (!order_.empty()) build(0, static_cast<uint32_t>(order_.size()));
}

uint32_t InstanceBlocks::build(uint32_t first, uint32_t n) {
    AABB3 box = bromath::aempty3(), mids = bromath::aempty3();
    for (uint32_t i = first; i < first + n; ++i) {
        const AABB3& b = boxes_[order_[i]];
        const Vec3 mid = (b.min + b.max) * 0.5f;
        box = bromath::amerge(box, b);
        mids = bromath::amerge(mids, {mid, mid});
    }
    const auto at = static_cast<uint32_t>(nodes_.size());
    nodes_.push_back({box, 0, first, n});
    if (n <= 4) return at;
    const Vec3 wide = mids.max - mids.min;
    float Vec3::*axis = wide.x >= wide.y && wide.x >= wide.z ? &Vec3::x : wide.z >= wide.y ? &Vec3::z : &Vec3::y;
    const uint32_t half = n / 2;
    const auto from = order_.begin() + first;
    std::nth_element(from, from + half, from + n, [&](uint32_t a, uint32_t b) {
        return boxes_[a].min.*axis + boxes_[a].max.*axis < boxes_[b].min.*axis + boxes_[b].max.*axis;
    });
    build(first, half);
    const uint32_t second = build(first + half, n - half);
    nodes_[at].second = second;
    return at;
}

void InstanceBlocks::collect(const bromath::Frustum& eyeFrustum, const float* m, float minDistance,
                             float maxDistance, std::vector<uint32_t>& out) const {
    if (nodes_.empty()) return;
    const Vec3 cx{m[0], m[1], m[2]}, cy{m[4], m[5], m[6]}, cz{m[8], m[9], m[10]}, t{m[12], m[13], m[14]};
    // The planes in node space, not unit: which side a box lies on is the same.
    bromath::Frustum f;
    for (int i = 0; i < 6; ++i) {
        const bromath::Plane& p = eyeFrustum.planes[i];
        f.planes[i].normal = {bromath::vdot(p.normal, cx), bromath::vdot(p.normal, cy), bromath::vdot(p.normal, cz)};
        f.planes[i].d = p.d + bromath::vdot(p.normal, t);
    }
    const float scale = std::max({bromath::vlen(cx), bromath::vlen(cy), bromath::vlen(cz)});
    const auto reached = [&](const AABB3& b) {
        if (!bromath::fintersects(f, b)) return false;
        if (minDistance <= 0.0f && maxDistance <= 0.0f) return true;
        const Vec3 c = (b.min + b.max) * 0.5f;
        const float away = bromath::vlen(cx * c.x + cy * c.y + cz * c.z + t);
        const float r = 0.5f * scale * bromath::vlen(b.max - b.min);
        return !(maxDistance > 0.0f && away - r > maxDistance) && !(minDistance > 0.0f && away + r < minDistance);
    };
    uint32_t stack[64];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const uint32_t at = stack[--top];
        const Node& n = nodes_[at];
        if (!reached(n.box)) continue;
        if (n.second != 0) {
            stack[top++] = n.second;
            stack[top++] = at + 1;
            continue;
        }
        for (uint32_t i = n.first; i < n.first + n.n; ++i)
            if (n.n == 1 || reached(boxes_[order_[i]])) out.push_back(order_[i]);
    }
}

}  // namespace bro::scene
