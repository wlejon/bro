// A world's rays: the nearest of its bodies, its bridges (kernel fields, instance tables) and
// what stands of its structures along a ray, in double precision.

#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::dynamics {

using namespace world_detail;

namespace {
// A body's structure as a ray hit gives it: -1 for a body of none.
std::int32_t structureIdOf(std::uint32_t s) { return s == kWorld ? -1 : static_cast<std::int32_t>(s); }

bool rayAabbSlab(const float o[3], const float d[3], float maxT,
                 const float mn[3], const float mx[3]) noexcept {
    float t0 = 0.0f;
    float t1 = maxT;
    for (int k = 0; k < 3; ++k) {
        if (std::fabs(d[k]) < 1e-9f) {
            if (o[k] < mn[k] || o[k] > mx[k]) return false;
            continue;
        }
        float ta = (mn[k] - o[k]) / d[k];
        float tb = (mx[k] - o[k]) / d[k];
        if (ta > tb) std::swap(ta, tb);
        if (ta > t0) t0 = ta;
        if (tb < t1) t1 = tb;
        if (t0 > t1) return false;
    }
    return true;
}
}  // namespace

RayHit World::raycast(const float origin[3], const float dir[3], float maxDistance, std::uint32_t mask) const {
    if (!finite3f(origin) || !finite3f(dir) || !std::isfinite(maxDistance) || !(maxDistance > 0.0f)) return {};
    const double o[3] = {origin[0], origin[1], origin[2]};
    const double d[3] = {dir[0], dir[1], dir[2]};
    const RayHitD h = raycastD(o, d, static_cast<double>(maxDistance), mask);
    RayHit out;
    out.hit = h.hit;
    out.body = h.body;
    out.instance = h.instance;
    out.structure = h.structure;
    out.cell = h.cell;
    out.point[0] = static_cast<float>(h.point[0]);
    out.point[1] = static_cast<float>(h.point[1]);
    out.point[2] = static_cast<float>(h.point[2]);
    out.normal[0] = h.normal[0];
    out.normal[1] = h.normal[1];
    out.normal[2] = h.normal[2];
    out.distance = static_cast<float>(h.distance);
    return out;
}

RayHitD World::raycastD(const double origin[3], const double dir[3], double maxDistance, std::uint32_t mask) const {
    RayHitD out;
    if (!finite3d(origin) || !finite3d(dir) || !std::isfinite(maxDistance) || !(maxDistance > 0.0)) return out;
    const double len = std::hypot(dir[0], std::hypot(dir[1], dir[2]));
    if (!std::isfinite(len) || !(len > 1e-12)) return out;
    const double inv = 1.0 / len;
    const double u[3] = {dir[0] * inv, dir[1] * inv, dir[2] * inv};
    out.distance = maxDistance;

    b3QueryFilter f = b3DefaultQueryFilter();
    f.maskBits = mask;
    const double castMax = std::min(maxDistance, 1.0e7);
    const bool hasBridges = !impl_->fields.empty() || !impl_->instanceTables.empty();
    if (!hasBridges) {
        const b3RayResult r = b3World_CastRayClosest(
            impl_->world, b3Pos{origin[0], origin[1], origin[2]},
            b3Vec3{static_cast<float>(u[0] * castMax), static_cast<float>(u[1] * castMax),
                   static_cast<float>(u[2] * castMax)},
            f);
        if (r.hit && impl_->bodyOf(r.shapeId, out.body)) {
            out.hit = true;
            out.instance = -1;
            out.structure = structureIdOf(impl_->bodies[out.body].structure);
            out.point[0] = r.point.x;
            out.point[1] = r.point.y;
            out.point[2] = r.point.z;
            put(out.normal, r.normal);
            out.distance = static_cast<double>(r.fraction) * castMax;
        }
    } else {
        // Skip cached proxy bodies belonging to virtual KernelField / InstanceTable slots
        // so analytical field raymarching and double-precision BVH tables always return
        // exact surfaces and instance indices without proxy shadowing.
        struct RayCtx {
            const World::Impl* impl;
            RayHitD* out;
            double castMax;
        } ctx{impl_.get(), &out, castMax};
        auto fcn = [](b3ShapeId shapeId, b3Pos point, b3Vec3 normal, float fraction,
                      std::uint64_t, int, int, void* context) -> float {
            if (fraction <= 0.0f && (normal.x == 0.0f && normal.y == 0.0f && normal.z == 0.0f)) {
                return -1.0f;
            }
            auto* c = static_cast<RayCtx*>(context);
            std::uint32_t slot = 0;
            if (!c->impl->bodyOf(shapeId, slot) || slot >= c->impl->bodies.size() ||
                !b3Body_IsValid(c->impl->bodies[slot].id)) {
                return -1.0f;
            }
            const double dist = static_cast<double>(fraction) * c->castMax;
            if (dist < c->out->distance) {
                c->out->hit = true;
                c->out->body = slot;
                c->out->instance = -1;
                c->out->structure = structureIdOf(c->impl->bodies[slot].structure);
                c->out->cell = -1;
                c->out->point[0] = point.x;
                c->out->point[1] = point.y;
                c->out->point[2] = point.z;
                put(c->out->normal, normal);
                c->out->distance = dist;
            }
            return fraction;
        };
        b3World_CastRay(
            impl_->world, b3Pos{origin[0], origin[1], origin[2]},
            b3Vec3{static_cast<float>(u[0] * castMax), static_cast<float>(u[1] * castMax),
                   static_cast<float>(u[2] * castMax)},
            f, fcn, &ctx);
        impl_->raycastBridges(origin, u, mask, out);
    }
    if (!impl_->structures.empty()) impl_->raycastStructures(origin, u, mask, out);
    if (!out.hit) out.distance = 0.0;
    return out;
}

void World::Impl::raycastStructures(const double origin[3], const double dirUnit[3], std::uint32_t mask,
                                    RayHitD& best) const {
    const float o[3] = {static_cast<float>(origin[0]), static_cast<float>(origin[1]), static_cast<float>(origin[2])};
    const float d[3] = {static_cast<float>(dirUnit[0]), static_cast<float>(dirUnit[1]), static_cast<float>(dirUnit[2])};
    for (std::size_t i = 0; i < structures.size(); i++) {
        const Structure* s = structures[i].get();
        if (!s || !(s->layers() & mask)) continue;
        float sMin[3], sMax[3];
        const float limit = static_cast<float>(best.distance) + 1e-3f;
        if (!s->standingBounds(sMin, sMax) || !rayAabbSlab(o, d, limit, sMin, sMax)) continue;
        // (A member held has a body the cast above met at the same face: the cell is the
        // better answer, so it is taken within a millimetre of what was.)
        const RayHit h = s->raycast(o, d, limit);
        if (!h.hit) continue;
        best.hit = true;
        best.body = kWorld;
        best.instance = -1;
        best.structure = static_cast<std::int32_t>(i);
        best.cell = static_cast<std::int32_t>(h.body);
        for (int k = 0; k < 3; k++) {
            best.point[k] = h.point[k];
            best.normal[k] = h.normal[k];
        }
        best.distance = h.distance;
    }
}

}  // namespace bro::dynamics
