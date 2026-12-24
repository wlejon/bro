// Kinematic capsule movers and where a body fits, for dynamics::World (raycasting lives in world_rays.cpp).
#include "world_internal.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;

namespace {

struct MoverPlanes {
    b3Pos origin;
    std::vector<b3CollisionPlane> planes;
    std::vector<MoverPlaneD> out;
};

bool gatherMoverPlanes(b3ShapeId shape, const b3PlaneResult* res, int count, void* context) {
    auto* g = static_cast<MoverPlanes*>(context);
    void* u = b3Body_GetUserData(b3Shape_GetBody(shape));
    const std::uint32_t body = u ? world_detail::slotOf(u) : 0xFFFFFFFFu;
    for (int i = 0; i < count && g->planes.size() < 64; i++) {
        g->planes.push_back(b3CollisionPlane{res[i].plane, FLT_MAX, 0.0f, true});
        MoverPlaneD p;
        put(p.normal, res[i].plane.normal);
        p.point[0] = g->origin.x + static_cast<double>(res[i].point.x);
        p.point[1] = g->origin.y + static_cast<double>(res[i].point.y);
        p.point[2] = g->origin.z + static_cast<double>(res[i].point.z);
        p.body = body;
        g->out.push_back(p);
    }
    return true;
}

// How far beyond its radius a mover counts what it touches.
constexpr float kMoverSkin = 0.02f;

b3Capsule toB3(const Capsule& c) {
    return b3Capsule{b3Vec3{c.a[0], c.a[1], c.a[2]}, b3Vec3{c.b[0], c.b[1], c.b[2]}, c.radius};
}

void capsuleSweptBounds(const double pos[3], const Capsule& c, const double trans[3],
                        double pad, double mn[3], double mx[3]) {
    const double r = static_cast<double>(c.radius) + pad;
    for (int k = 0; k < 3; ++k) {
        const double lo0 = pos[k] + std::min<double>(c.a[k], c.b[k]);
        const double hi0 = pos[k] + std::max<double>(c.a[k], c.b[k]);
        const double lo1 = lo0 + (trans ? trans[k] : 0.0);
        const double hi1 = hi0 + (trans ? trans[k] : 0.0);
        mn[k] = std::min(lo0, lo1) - r;
        mx[k] = std::max(hi0, hi1) + r;
    }
}

inline bool finiteCapsule(const Capsule& c) noexcept {
    return finite3f(c.a) && finite3f(c.b) && std::isfinite(c.radius) && c.radius > 0.0f;
}

}  // namespace

std::vector<MoverPlane> World::collideCapsule(const float position[3], const Capsule& c, std::uint32_t mask) const {
    if (!finite3f(position) || !finiteCapsule(c)) return {};
    const double p[3] = {position[0], position[1], position[2]};
    const auto res = collideCapsuleD(p, c, mask);
    std::vector<MoverPlane> out;
    out.reserve(res.size());
    for (const auto& mp : res) {
        MoverPlane f;
        f.normal[0] = mp.normal[0]; f.normal[1] = mp.normal[1]; f.normal[2] = mp.normal[2];
        f.point[0] = static_cast<float>(mp.point[0]);
        f.point[1] = static_cast<float>(mp.point[1]);
        f.point[2] = static_cast<float>(mp.point[2]);
        f.body = mp.body;
        out.push_back(f);
    }
    return out;
}

std::vector<MoverPlaneD> World::collideCapsuleD(const double position[3], const Capsule& c, std::uint32_t mask) const {
    if (!finite3d(position) || !finiteCapsule(c)) return {};
    if (!impl_->fields.empty() || !impl_->instanceTables.empty() || !impl_->structures.empty()) {
        double mn[3], mx[3];
        capsuleSweptBounds(position, c, nullptr, 0.25, mn, mx);
        impl_->ensureBridgesForAABB(mn, mx, mask);
        if (!impl_->structures.empty()) impl_->holdStructuresForAABB(mn, mx, mask);
    }
    b3QueryFilter f = b3DefaultQueryFilter();
    f.maskBits = mask;
    b3Capsule cap = toB3(c);
    cap.radius += kMoverSkin;
    MoverPlanes g{b3Pos{position[0], position[1], position[2]}, {}, {}};
    b3World_CollideMover(impl_->world, g.origin, &cap, f, gatherMoverPlanes, &g);
    return std::move(g.out);
}

MoveResult World::moveCapsule(const float position[3], const Capsule& c, const float translation[3],
                              const float velocity[3], std::uint32_t mask, int iterations) const {
    if (!finite3f(position) || !finiteCapsule(c) || !finite3f(translation) || !finite3f(velocity)) return {};
    const double p[3] = {position[0], position[1], position[2]};
    const double tr[3] = {translation[0], translation[1], translation[2]};
    const MoveResultD r = moveCapsuleD(p, c, tr, velocity, mask, iterations);
    MoveResult out;
    out.position[0] = static_cast<float>(r.position[0]);
    out.position[1] = static_cast<float>(r.position[1]);
    out.position[2] = static_cast<float>(r.position[2]);
    out.velocity[0] = r.velocity[0];
    out.velocity[1] = r.velocity[1];
    out.velocity[2] = r.velocity[2];
    out.planes.reserve(r.planes.size());
    for (const auto& mp : r.planes) {
        MoverPlane f;
        f.normal[0] = mp.normal[0]; f.normal[1] = mp.normal[1]; f.normal[2] = mp.normal[2];
        f.point[0] = static_cast<float>(mp.point[0]);
        f.point[1] = static_cast<float>(mp.point[1]);
        f.point[2] = static_cast<float>(mp.point[2]);
        f.body = mp.body;
        out.planes.push_back(f);
    }
    return out;
}

MoveResultD World::moveCapsuleD(const double position[3], const Capsule& c, const double translation[3],
                                const float velocity[3], std::uint32_t mask, int iterations) const {
    if (!finite3d(position) || !finiteCapsule(c) || !finite3d(translation) || !finite3f(velocity)) return {};
    if (!impl_->fields.empty() || !impl_->instanceTables.empty() || !impl_->structures.empty()) {
        double mn[3], mx[3];
        capsuleSweptBounds(position, c, translation, 0.5, mn, mx);
        impl_->ensureBridgesForAABB(mn, mx, mask);
        if (!impl_->structures.empty()) impl_->holdStructuresForAABB(mn, mx, mask);
    }
    MoveResultD out;
    b3QueryFilter f = b3DefaultQueryFilter();
    f.maskBits = mask;
    const b3Capsule cap = toB3(c);
    b3Pos pos{position[0], position[1], position[2]};
    const b3Pos target{pos.x + translation[0], pos.y + translation[1], pos.z + translation[2]};
    MoverPlanes g{pos, {}, {}};
    for (int it = 0; it < std::max(1, iterations); it++) {
        g.origin = pos;
        g.planes.clear();
        g.out.clear();
        b3World_CollideMover(impl_->world, pos, &cap, f, gatherMoverPlanes, &g);
        const b3Vec3 want{static_cast<float>(target.x - pos.x), static_cast<float>(target.y - pos.y),
                          static_cast<float>(target.z - pos.z)};
        const b3PlaneSolverResult solved = b3SolvePlanes(want, g.planes.data(), static_cast<int>(g.planes.size()));
        const float fraction = b3World_CastMover(impl_->world, pos, &cap, solved.delta, f, nullptr, nullptr);
        const b3Vec3 d{solved.delta.x * fraction, solved.delta.y * fraction, solved.delta.z * fraction};
        pos = b3Pos{pos.x + d.x, pos.y + d.y, pos.z + d.z};
        if (d.x * d.x + d.y * d.y + d.z * d.z < 1e-4f) break;
    }
    b3Capsule skin = cap;
    skin.radius += kMoverSkin;
    g.origin = pos;
    g.planes.clear();
    g.out.clear();
    b3World_CollideMover(impl_->world, pos, &skin, f, gatherMoverPlanes, &g);
    b3Vec3 v{velocity[0], velocity[1], velocity[2]};
    for (const b3CollisionPlane& p : g.planes) {
        const float into = std::min(0.0f, b3Dot(v, p.plane.normal));
        v = b3Vec3{v.x - into * p.plane.normal.x, v.y - into * p.plane.normal.y, v.z - into * p.plane.normal.z};
    }
    out.position[0] = pos.x; out.position[1] = pos.y; out.position[2] = pos.z;
    put(out.velocity, v);
    out.planes = std::move(g.out);
    return out;
}

bool World::overlaps(std::uint32_t body, const PoseD& pose, double gap, std::uint32_t mask, std::vector<std::uint32_t>& out) const {
    out.clear();
    const Impl& s = *impl_;
    if (!hasBody(body) || !finite3d(pose.p) || !std::isfinite(gap)) return true;
    const b3BodyId id = s.bodies[body].id;
    std::vector<b3ShapeId> shapes(static_cast<std::size_t>(b3Body_GetShapeCount(id)));
    shapes.resize(static_cast<std::size_t>(b3Body_GetShapes(id, shapes.data(), static_cast<int>(shapes.size()))));
    const b3Quat q = normalizedQuat(pose.q);
    const auto grow = static_cast<float>(gap);

    struct Asked { const Impl& s; std::uint32_t body; int group; std::vector<std::uint32_t>& out; };
    const auto met = [](b3ShapeId shape, void* context) {
        auto& a = *static_cast<Asked*>(context);
        const int group = b3Shape_GetFilter(shape).groupIndex;
        std::uint32_t other = kWorld;
        const bool apart = group < 0 && group == a.group;
        if (!apart && (!a.s.bodyOf(shape, other) || other != a.body)) a.out.push_back(other);
        return true;
    };
    std::vector<b3Vec3> points;
    for (const b3ShapeId shape : shapes) {
        float radius = 0;
        points.clear();
        switch (b3Shape_GetType(shape)) {
        case b3_sphereShape: {
            const b3Sphere c = b3Shape_GetSphere(shape);
            points = {c.center};
            radius = c.radius;
            break;
        }
        case b3_capsuleShape: {
            const b3Capsule c = b3Shape_GetCapsule(shape);
            points = {c.center1, c.center2};
            radius = c.radius;
            break;
        }
        case b3_hullShape: {
            const b3HullData* h = b3Shape_GetHull(shape);
            const b3Vec3* p = b3GetHullPoints(h);
            points.assign(p, p + h->vertexCount);
            if (grow < 0) {   // (each side of its box comes in by so much: to the last bit of a box, about so of others)
                const b3AABB box = b3MakeAABB(points.data(), static_cast<int>(points.size()), 0);
                const auto in = [&](float x, float lo, float hi) {
                    const float half = (hi - lo) / 2, middle = (hi + lo) / 2;
                    return half > 0 ? middle + (x - middle) * std::max(0.0f, 1 + grow / half) : x;
                };
                for (b3Vec3& x : points)
                    x = {in(x.x, box.lowerBound.x, box.upperBound.x), in(x.y, box.lowerBound.y, box.upperBound.y), in(x.z, box.lowerBound.z, box.upperBound.z)};
            }
            break;
        }
        default:
            out.clear();
            return false;
        }
        for (b3Vec3& x : points) x = b3RotateVector(q, x);
        const b3ShapeProxy proxy{points.data(), static_cast<int>(points.size()), std::max(0.0f, radius + grow)};
        const b3Filter of = b3Shape_GetFilter(shape);
        b3QueryFilter f = b3DefaultQueryFilter();
        f.categoryBits = of.categoryBits;
        f.maskBits = of.maskBits & mask;
        if (!s.fields.empty() || !s.instanceTables.empty() || !s.structures.empty()) {
            const b3AABB box = b3MakeAABB(proxy.points, proxy.count, proxy.radius);
            const double mn[3] = {pose.p[0] + box.lowerBound.x, pose.p[1] + box.lowerBound.y, pose.p[2] + box.lowerBound.z};
            const double mx[3] = {pose.p[0] + box.upperBound.x, pose.p[1] + box.upperBound.y, pose.p[2] + box.upperBound.z};
            const auto layers = static_cast<std::uint32_t>(f.maskBits);
            impl_->ensureBridgesForAABB(mn, mx, layers);
            if (!s.structures.empty()) impl_->holdStructuresForAABB(mn, mx, layers);
        }
        Asked asked{s, body, of.groupIndex, out};
        b3World_OverlapShape(s.world, b3Pos{pose.p[0], pose.p[1], pose.p[2]}, &proxy, f, met, &asked);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return true;
}

}  // namespace bro::dynamics
