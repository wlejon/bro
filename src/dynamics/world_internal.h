#pragma once

#include "dynamics/world.h"
#include "dynamics/frame.h"
#include "dynamics/event_tap.h"
#include "dynamics/structure.h"
#include "dynamics/thin_solver.h"
#include "world_snapshot.h"
#include "world_water.h"
#include "fanout.h"

#include "box3d/box3d.h"
#include "box3d/math_functions.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bro::dynamics {

namespace world_detail {

inline b3Vec3 v3(const float* p) { return b3Vec3{p[0], p[1], p[2]}; }
inline b3Quat quat(const float* q) { return b3Quat{{q[0], q[1], q[2]}, q[3]}; }

inline bool finite3f(const float v[3]) noexcept {
    return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline bool finite3d(const double v[3]) noexcept {
    return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline bool finiteQuat4f(const float q[4]) noexcept {
    if (!q || !std::isfinite(q[0]) || !std::isfinite(q[1]) || !std::isfinite(q[2]) || !std::isfinite(q[3])) {
        return false;
    }
    const double n2 = static_cast<double>(q[0]) * q[0] + static_cast<double>(q[1]) * q[1] +
                      static_cast<double>(q[2]) * q[2] + static_cast<double>(q[3]) * q[3];
    return std::isfinite(n2) && n2 > 1e-12;
}

inline b3Quat normalizedQuat(const float q[4]) noexcept {
    const double n2 = static_cast<double>(q[0]) * q[0] + static_cast<double>(q[1]) * q[1] +
                      static_cast<double>(q[2]) * q[2] + static_cast<double>(q[3]) * q[3];
    if (!std::isfinite(n2) || n2 <= 1e-12) return b3Quat_identity;
    const double inv = 1.0 / std::sqrt(n2);
    return b3Quat{{static_cast<float>(q[0] * inv), static_cast<float>(q[1] * inv), static_cast<float>(q[2] * inv)},
                  static_cast<float>(q[3] * inv)};
}

inline bool finitePose(const Pose& p) noexcept { return finite3f(p.p) && finiteQuat4f(p.q); }
inline bool finitePoseD(const PoseD& p) noexcept { return finite3d(p.p) && finiteQuat4f(p.q); }

inline bool finiteBodyDesc(const BodyDesc& d) noexcept {
    const bool posOk = d.hasPosD ? (finite3d(d.posD) && finiteQuat4f(d.pose.q)) : finitePose(d.pose);
    return posOk && std::isfinite(d.mass) && d.mass >= 0.0f &&
           std::isfinite(d.friction) && d.friction >= 0.0f &&
           std::isfinite(d.restitution) && d.restitution >= 0.0f &&
           finite3f(d.velocity) && finite3f(d.angular) &&
           std::isfinite(d.linearDamping) && d.linearDamping >= 0.0f &&
           std::isfinite(d.angularDamping) && d.angularDamping >= 0.0f &&
           std::isfinite(d.gravityScale) &&
           std::isfinite(d.sleepThreshold) && d.sleepThreshold >= 0.0f;
}

inline bool finiteDensity(float mass, float volume) noexcept {
    if (!(mass > 0.0f)) return true;
    return std::isfinite(volume) && volume > 0.0f && std::isfinite(mass / volume);
}

inline Pose poseOf(const b3WorldTransform& t) {
    Pose p;
    p.p[0] = static_cast<float>(t.p.x);
    p.p[1] = static_cast<float>(t.p.y);
    p.p[2] = static_cast<float>(t.p.z);
    p.q[0] = t.q.v.x;
    p.q[1] = t.q.v.y;
    p.q[2] = t.q.v.z;
    p.q[3] = t.q.s;
    return p;
}

inline void* tag(std::uint32_t slot) { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(slot) + 1); }
inline std::uint32_t slotOf(void* userData) {
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(userData) - 1);
}

struct JointRec {
    b3JointId id = b3_nullJointId;
    JointKind kind = JointKind::Weld;
    std::uint32_t a = kWorld, b = kWorld;
    bool alive = false;
};

inline b3Vec3 normalizeOr(b3Vec3 v, b3Vec3 fallback) {
    const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return len > 1e-6f ? b3Vec3{v.x / len, v.y / len, v.z / len} : fallback;
}

inline b3Quat quatFromBasis(b3Vec3 x, b3Vec3 y, b3Vec3 z) {
    const float trace = x.x + y.y + z.z;
    b3Quat q;
    if (trace > 0.0f) {
        const float s = std::sqrt(std::max(1e-12f, trace + 1.0f)) * 2.0f;
        q.s = 0.25f * s;
        q.v.x = (y.z - z.y) / s;
        q.v.y = (z.x - x.z) / s;
        q.v.z = (x.y - y.x) / s;
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(std::max(1e-12f, 1.0f + x.x - y.y - z.z)) * 2.0f;
        q.s = (y.z - z.y) / s;
        q.v.x = 0.25f * s;
        q.v.y = (y.x + x.y) / s;
        q.v.z = (z.x + x.z) / s;
    } else if (y.y > z.z) {
        const float s = std::sqrt(std::max(1e-12f, 1.0f + y.y - x.x - z.z)) * 2.0f;
        q.s = (z.x - x.z) / s;
        q.v.x = (y.x + x.y) / s;
        q.v.y = 0.25f * s;
        q.v.z = (z.y + y.z) / s;
    } else {
        const float s = std::sqrt(std::max(1e-12f, 1.0f + z.z - x.x - y.y)) * 2.0f;
        q.s = (x.y - y.x) / s;
        q.v.x = (z.x + x.z) / s;
        q.v.y = (z.y + y.z) / s;
        q.v.z = 0.25f * s;
    }
    if (!std::isfinite(q.s) || !std::isfinite(q.v.x) || !std::isfinite(q.v.y) || !std::isfinite(q.v.z)) {
        return b3Quat_identity;
    }
    return b3NormalizeQuat(q);
}

struct BodyRec {
    b3BodyId id = b3_nullBodyId;
    std::vector<std::uint32_t> joints;
    b3MeshData* mesh = nullptr;  // a mesh body's triangles, which its shape reads in place
    b3HeightFieldData* heightField = nullptr;
    std::uint32_t layers = 1;
    std::uint32_t structure = kWorld;  // the structure it is a body of
    BodyShape shape = BodyShape::Box;
    float extentSize = 1.0f;
    float localHalf[3] = {0.5f, 0.5f, 0.5f};
    float localRadius = 0.5f;
    float localHalfHeight = 0.0f;
    std::uint8_t snapGeom = 0;  // 0=Aabb, 1=Box, 2=Sphere, 3=Capsule
    PoseD prevPose;
    PoseD currPose;
    float linVel[3] = {0, 0, 0};
    float angVel[3] = {0, 0, 0};
    std::string material;
    bool fixed = false;
    bool alive = false;
    bool bullet = false;
    bool events = false;
    // Its bounds as the snapshot last took them, and of what: the same body (its id carries a
    // generation), as many shapes, where it was. A body that has not moved keeps them.
    mutable b3AABB aabb{};
    mutable b3BodyId aabbOf = b3_nullBodyId;
    mutable int aabbShapes = -1;
    mutable b3WorldTransform aabbAt{};
};

inline void classifyBoxShape(const float half[3], BodyShape& shapeOut, float& sizeOut) {
    float h[3] = {std::fabs(half[0]), std::fabs(half[1]), std::fabs(half[2])};
    if (h[0] > h[1]) std::swap(h[0], h[1]);
    if (h[1] > h[2]) std::swap(h[1], h[2]);
    if (h[0] > h[1]) std::swap(h[0], h[1]);
    const float mid = std::max(1e-4f, h[1]);
    if (h[0] / mid < 0.25f) {
        shapeOut = BodyShape::Slab;
        sizeOut = 2.0f * std::sqrt(std::max(1e-6f, h[1] * h[2]));
    } else if (h[2] / mid > 3.0f) {
        shapeOut = BodyShape::Rod;
        sizeOut = 2.0f * h[2];
    } else {
        shapeOut = BodyShape::Box;
        sizeOut = 2.0f * std::cbrt(std::max(1e-9f, h[0] * h[1] * h[2]));
    }
}

// A live body's bounds: the union of its shapes' as Box3D has them, taken again only when it
// is another body, has other shapes, or has moved since they were last taken.
inline const b3AABB& boundsOf(const BodyRec& r) {
    const b3WorldTransform at = b3Body_GetTransform(r.id);
    const int shapes = b3Body_GetShapeCount(r.id);
    if (!B3_ID_EQUALS(r.aabbOf, r.id) || r.aabbShapes != shapes || std::memcmp(&r.aabbAt, &at, sizeof at) != 0) {
        r.aabb = b3Body_ComputeAABB(r.id);
        r.aabbOf = r.id;
        r.aabbShapes = shapes;
        r.aabbAt = at;
    }
    return r.aabb;
}

inline void put(float* out, b3Vec3 v) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

inline void putPos(float* out, const b3Pos& p) {
    out[0] = static_cast<float>(p.x);
    out[1] = static_cast<float>(p.y);
    out[2] = static_cast<float>(p.z);
}

}  // namespace world_detail

struct PatchKey {
    std::int32_t face = 0;
    std::int32_t ix = 0;
    std::int32_t iz = 0;
    bool operator==(const PatchKey& o) const noexcept {
        return face == o.face && ix == o.ix && iz == o.iz;
    }
};

struct PatchKeyHash {
    std::size_t operator()(const PatchKey& k) const noexcept {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.ix));
        h = (h * 0x9e3779b97f4a7c15ull) ^ static_cast<std::uint32_t>(k.iz);
        h = (h * 0x9e3779b97f4a7c15ull) ^ static_cast<std::uint32_t>(k.face);
        return static_cast<std::size_t>(h ^ (h >> 32));
    }
};

struct FieldPatch {
    b3BodyId bodyId = b3_nullBodyId;
    b3HeightFieldData* heightField = nullptr;
    b3MeshData* mesh = nullptr;
    double min[3] = {0, 0, 0};
    double max[3] = {0, 0, 0};
    std::uint64_t lastUsed = 0;
    // Its (cells + 1)^2 vertices' heights, row by row: a plane's world height
    // (as float), a sphere's elevation over the radius. What the collision
    // surface queries read (world_field_surface.cpp).
    std::vector<double> heights;
};

inline void destroyPatch(FieldPatch& p) {
    if (b3Body_IsValid(p.bodyId)) b3DestroyBody(p.bodyId);
    if (p.heightField) b3DestroyHeightField(p.heightField);
    if (p.mesh) b3DestroyMesh(p.mesh);
    p.bodyId = b3_nullBodyId;
    p.heightField = nullptr;
    p.mesh = nullptr;
}

struct FieldState {
    std::uint32_t bodySlot = kWorld;
    FieldDesc desc;
    std::shared_ptr<const FieldSampler> sampler;
    std::unordered_map<PatchKey, FieldPatch, PatchKeyHash> patches;

    ~FieldState() { clearPatches(); }

    void clearPatches() {
        for (auto& [k, p] : patches) destroyPatch(p);
        patches.clear();
    }

    // Past maxPatches, the least recently used go; never one used at `tick`
    // (asked for by this step's pass or this query): when those alone pass
    // the limit, the cache holds more until they age.
    void evictIfFull(std::uint64_t tick) {
        const std::size_t limit = static_cast<std::size_t>(std::max(8, desc.maxPatches));
        while (patches.size() > limit) {
            auto oldest = patches.begin();
            for (auto it = patches.begin(); it != patches.end(); ++it) {
                if (it->second.lastUsed < oldest->second.lastUsed) oldest = it;
            }
            if (oldest->second.lastUsed >= tick) return;
            destroyPatch(oldest->second);
            patches.erase(oldest);
        }
    }
};

// Implemented in world_sdf.cpp:
void ensureSdfPatchesForAABB(b3WorldId worldId, const b3ShapeDef& sd, FieldState& f,
                             const double min[3], const double max[3], std::uint64_t tick);
void raycastSdfField(const FieldState& f, const double origin[3], const double dirUnit[3], RayHitD& best);
double sampleSdfField(const FieldState& f, const double coords[3]);
void sampleSdfFieldNormal(const FieldState& f, const double coords[3], double step, float outNormal[3]);
void sampleSdfFieldBatch(const FieldState& f, const double* coords, std::size_t count, double* out);

struct InstanceTableState;

struct GravityZoneRec {
    std::uint32_t id = 0;
    GravityZoneDesc desc;
    bool alive = false;
};

struct World::Impl {
    b3WorldId world = b3_nullWorldId;
    b3BodyId ground = b3_nullBodyId;  // what a joint to the world itself is made to
    std::vector<world_detail::BodyRec> bodies;
    std::vector<world_detail::JointRec> joints;
    std::vector<std::uint32_t> freeBodies, freeJoints;
    std::vector<std::uint32_t> fresh;  // the moving bodies made since the last step
    std::vector<std::unique_ptr<Structure>> structures;
    std::vector<std::shared_ptr<FieldState>> fields;
    std::vector<std::shared_ptr<InstanceTableState>> instanceTables;
    float baseGravity[3] = {0.0f, -9.81f, 0.0f};
    Sea sea;
    WaterFaces waterFaces;                               // as waterMesh last had them, without the hulls' sides
    std::unordered_map<std::uint32_t, WaterSkin> skins;  // by body: what of it meets the water
    const WaterSkin* skinFor(std::uint32_t slot);
    void applyWater(const World& self, float dt, int parts);  // before Box3D's step (world_water.cpp)
    void makeWakes(double dt, double g);
    std::vector<b3BodyId> afloat;                        // and those kept from sleeping through it
    void letSleep() {
        for (b3BodyId id : afloat) if (b3Body_IsValid(id)) b3Body_EnableSleep(id, true);
        afloat.clear();
    }
    std::shared_ptr<ReferenceFrame> frame;
    FrameCoupling coupling;
    std::vector<GravityZoneRec> gravityZones;
    std::uint32_t nextZoneId = 1;
    bool customForcesActive = false;
    float prevInertialLin[3] = {0.0f, 0.0f, 0.0f};
    bool hadPrevInertial = false;
    mutable std::uint64_t bridgeTick = 0;
    std::vector<Moved> moved;
    std::vector<std::uint32_t> broken;
    std::vector<Touch> touched;
    std::vector<Hit> hits;
    std::vector<Awake> awake;
    ThinSolver thin;                   // the ropes and cloth (thin_solver.cpp)
    void carryThin();                  // before Box3D's step: what they hold their bodies with
    void stepThin(const World& self, float dt);  // after it
    std::vector<Structure*> weighing;  // step()'s: the structures, then those whose weight is due
    // The threads the structures' own work runs on at once (as many as Box3D's workers,
    // counting the stepping thread), made at the first step that has structures.
    std::unique_ptr<Fanout> fanoutPool;
    Fanout& fanout() {
        if (!fanoutPool) fanoutPool = std::make_unique<Fanout>(std::max(0, workerCount - 1));
        return *fanoutPool;
    }
    mutable std::vector<b3ContactData> contactScratch;
    int bodyCount = 0, jointCount = 0;
    int workerCount = 1;
    mutable std::vector<std::uint32_t> tableQueryScratch;
    double stepMs = 0, beforeMs = 0, solveMs = 0, afterMs = 0;
    mutable double publishMs = 0;  // the last snapshot's making (publishSnapshotNow)
    std::uint64_t steps = 0;
    float lastDt = 1.0f / 60.0f;
    int lastSubsteps = 1;
    double simTime = 0.0;
    WorldTap tap;
    std::vector<std::uint32_t> prevMovedSlots;
    const std::thread::id ownerThread = std::this_thread::get_id();
    mutable std::mutex snapshotMutex;
    mutable std::mutex publishMutex;
    mutable std::shared_ptr<const snap_detail::WorldSnapshot> publishedSnapshot;
    mutable std::shared_ptr<const snap_detail::SnapBodyBvh> cachedStaticBvh;
    mutable bool snapshotDirty = true;
    mutable bool staticSnapDirty = true;

    void publishSnapshotNow() const;
    std::shared_ptr<const snap_detail::WorldSnapshot> loadSnapshot() const noexcept;
    snap_detail::InstanceTableSnap makeTableSnap(const InstanceTableState& t) const;
    void tapStep(float dt);

    // World::stepAsync's thread, started by the first such step: it takes the step asked
    // for (dt, substeps), runs it, and clears inFlight.
    std::thread stepper;
    std::mutex stepMutex;
    std::condition_variable stepCv;
    std::atomic<bool> inFlight{false};
    bool stepAsked = false, stopStepper = false;
    float askedDt = 0;
    int askedSubsteps = 1;

    // A contact of a structure's body, before it is solved: the structure says whether
    // the other is stopped by it.
    static bool preSolve(b3ShapeId shapeA, b3ShapeId shapeB, b3Pos point, b3Vec3 normal, void* context) {
        Impl& self = *static_cast<Impl*>(context);
        std::uint32_t a, b;
        if (!self.bodyOf(shapeA, a) || !self.bodyOf(shapeB, b)) return true;
        const float p[3] = {static_cast<float>(point.x), static_cast<float>(point.y), static_cast<float>(point.z)};
        const float n[3] = {normal.x, normal.y, normal.z};
        bool stops = true;
        for (int side = 0; side < 2; side++) {
            const std::uint32_t mine = side ? b : a, other = side ? a : b;
            const std::uint32_t s = self.bodies[mine].structure;
            if (s < self.structures.size() && self.structures[s]) {
                stops = self.structures[s]->meet(mine, other, p, n) && stops;
            }
        }
        return stops;
    }

    // (world_warnings.cpp)
    std::vector<Warning> warned;
    void warn(const char* kind, std::uint32_t body, std::uint32_t thin, double how, std::string text);
    bool can(const char* what, std::uint32_t body, bool sound, bool pushes);
    void sent(std::uint32_t body, const b3WorldTransform& to, float dt);
    bool hasValidBody(std::uint32_t body) const noexcept {
        return body < bodies.size() && bodies[body].alive && b3Body_IsValid(bodies[body].id);
    }

    // The body a shape is on, by its number; false for one that is not ours.
    bool bodyOf(b3ShapeId shape, std::uint32_t& out) const {
        void* u = b3Body_GetUserData(b3Shape_GetBody(shape));
        if (!u) return false;
        out = world_detail::slotOf(u);
        return true;
    }

    std::uint32_t add(const BodyDesc& d, b3BodyId& out, bool fixed = false) {
        b3BodyDef bd = b3DefaultBodyDef();
        fixed = fixed || (!d.kinematic && !(d.mass > 0.0f));
        bd.type = fixed ? b3_staticBody : d.kinematic ? b3_kinematicBody : b3_dynamicBody;
        bd.position = d.hasPosD ? b3Pos{d.posD[0], d.posD[1], d.posD[2]}
                                : b3Pos{d.pose.p[0], d.pose.p[1], d.pose.p[2]};
        bd.rotation = world_detail::normalizedQuat(d.pose.q);
        bd.linearVelocity = world_detail::v3(d.velocity);
        bd.angularVelocity = world_detail::v3(d.angular);
        bd.linearDamping = d.linearDamping;
        bd.angularDamping = d.angularDamping;
        bd.gravityScale = d.gravityScale;
        bd.isBullet = d.bullet;
        if (d.sleepThreshold > 0.0f) bd.sleepThreshold = d.sleepThreshold;
        std::uint32_t slot;
        const bool reused = !freeBodies.empty();
        if (reused) {
            slot = freeBodies.back();
            freeBodies.pop_back();
        } else {
            slot = static_cast<std::uint32_t>(bodies.size());
            bodies.emplace_back();
        }
        bd.userData = world_detail::tag(slot);
        out = b3CreateBody(world, &bd);
        if (!b3Body_IsValid(out)) {
            if (reused) freeBodies.push_back(slot);
            else bodies.pop_back();
            return kWorld;
        }
        bodies[slot].id = out;
        bodies[slot].alive = true;
        bodies[slot].fixed = fixed;
        bodies[slot].bullet = d.bullet;
        bodies[slot].events = d.events;
        bodies[slot].layers = d.layers;
        bodies[slot].structure = d.structure;
        bodies[slot].shape = BodyShape::Box;
        bodies[slot].extentSize = 1.0f;
        bodies[slot].localHalf[0] = bodies[slot].localHalf[1] = bodies[slot].localHalf[2] = 0.5f;
        bodies[slot].localRadius = 0.5f;
        bodies[slot].localHalfHeight = 0.0f;
        bodies[slot].snapGeom = 0;
        bodies[slot].currPose.p[0] = bd.position.x;
        bodies[slot].currPose.p[1] = bd.position.y;
        bodies[slot].currPose.p[2] = bd.position.z;
        bodies[slot].currPose.q[0] = bd.rotation.v.x;
        bodies[slot].currPose.q[1] = bd.rotation.v.y;
        bodies[slot].currPose.q[2] = bd.rotation.v.z;
        bodies[slot].currPose.q[3] = bd.rotation.s;
        bodies[slot].prevPose = bodies[slot].currPose;
        bodies[slot].linVel[0] = bd.linearVelocity.x;
        bodies[slot].linVel[1] = bd.linearVelocity.y;
        bodies[slot].linVel[2] = bd.linearVelocity.z;
        bodies[slot].angVel[0] = bd.angularVelocity.x;
        bodies[slot].angVel[1] = bd.angularVelocity.y;
        bodies[slot].angVel[2] = bd.angularVelocity.z;
        bodies[slot].material = d.material;
        bodies[slot].mesh = nullptr;
        bodies[slot].heightField = nullptr;
        bodies[slot].joints.clear();
        bodyCount++;
        snapshotDirty = true;
        if (fixed) staticSnapDirty = true;
        if (!fixed) fresh.push_back(slot);
        if (d.planar && !fixed && !d.kinematic) {
            b3MotionLockJointDef jd = b3DefaultMotionLockJointDef();
            jd.base.bodyIdA = ground;
            jd.base.bodyIdB = out;
            jd.base.localFrameA.p = d.hasPosD
                ? b3Vec3{static_cast<float>(d.posD[0]), static_cast<float>(d.posD[1]), static_cast<float>(d.posD[2])}
                : world_detail::v3(d.pose.p);
            jd.base.localFrameA.q = b3Quat_identity;
            jd.base.localFrameB.p = b3Vec3{0, 0, 0};
            jd.base.localFrameB.q = b3InvMulQuat(bd.rotation, b3Quat_identity);
            jd.lockLinearZ = true;
            jd.lockAngularXY = true;
            b3CreateMotionLockJoint(world, &jd);
        }
        return slot;
    }

    b3ShapeDef shape(const BodyDesc& d, float volume) const {
        b3ShapeDef sd = b3DefaultShapeDef();
        const float dens = (d.mass > 0.0f && volume > 0.0f) ? (d.mass / volume) : 0.0f;
        sd.density = std::isfinite(dens) ? dens : 0.0f;
        sd.baseMaterial.friction = d.friction;
        sd.baseMaterial.restitution = d.restitution;
        sd.filter.categoryBits = d.layers;
        sd.filter.maskBits = d.mask;
        sd.enableContactEvents = d.events;
        sd.enableHitEvents = d.events;
        sd.enablePreSolveEvents = d.structure != kWorld;
        return sd;
    }

    void dropJoint(std::uint32_t j, bool destroy) {
        world_detail::JointRec& r = joints[j];
        if (!r.alive) return;
        if (destroy && b3Joint_IsValid(r.id)) b3DestroyJoint(r.id, true);
        for (std::uint32_t body : {r.a, r.b}) {
            if (body == kWorld || body >= bodies.size()) continue;
            auto& list = bodies[body].joints;
            for (std::size_t i = 0; i < list.size(); i++) {
                if (list[i] == j) { list[i] = list.back(); list.pop_back(); break; }
            }
        }
        r.alive = false;
        r.id = b3_nullJointId;
        freeJoints.push_back(j);
        jointCount--;
    }

    std::uint32_t allocVirtualStaticSlot(const BodyDesc& d, float extentSize) {
        std::uint32_t slot;
        if (!freeBodies.empty()) {
            slot = freeBodies.back();
            freeBodies.pop_back();
        } else {
            slot = static_cast<std::uint32_t>(bodies.size());
            bodies.emplace_back();
        }
        world_detail::BodyRec& r = bodies[slot];
        r.id = b3_nullBodyId;
        r.alive = true;
        r.fixed = true;
        r.layers = d.layers;
        r.structure = kWorld;
        r.shape = BodyShape::Mesh;
        r.extentSize = extentSize;
        r.material = d.material;
        r.mesh = nullptr;
        r.heightField = nullptr;
        r.joints.clear();
        bodyCount++;
        return slot;
    }

    void destroyFields();
    void destroyInstanceTables();
    void destroyBridges() {
        destroyFields();
        destroyInstanceTables();
    }
    void removeFieldForBody(std::uint32_t body);
    void removeTableForBody(std::uint32_t body);
    void removeBridgeForBody(std::uint32_t body) {
        removeFieldForBody(body);
        removeTableForBody(body);
    }
    void ensureFieldsForAABB(const double min[3], const double max[3], std::uint32_t mask, std::uint64_t tick) const;
    void ensureTablesForAABB(const double min[3], const double max[3], std::uint32_t mask, std::uint64_t tick) const;
    // The patches and instance bodies about a box, made if they are not yet.
    // `tick`: when they are used (one per step's pass over its bodies, one per
    // query), so none used at it is evicted to make another.
    void ensureBridgesForAABB(const double min[3], const double max[3], std::uint32_t mask) const {
        ensureBridgesForAABB(min, max, mask, ++bridgeTick);
    }
    void ensureBridgesForAABB(const double min[3], const double max[3], std::uint32_t mask,
                              std::uint64_t tick) const {
        if (!fields.empty()) ensureFieldsForAABB(min, max, mask, tick);
        if (!instanceTables.empty()) ensureTablesForAABB(min, max, mask, tick);
    }
    void ensureBridgesForAwakeBodies(float dt);
    void raycastFields(const double origin[3], const double dirUnit[3], std::uint32_t mask, RayHitD& best) const;
    void raycastTables(const double origin[3], const double dirUnit[3], std::uint32_t mask, RayHitD& best) const;
    void raycastBridges(const double origin[3], const double dirUnit[3], std::uint32_t mask, RayHitD& best) const {
        if (!instanceTables.empty()) raycastTables(origin, dirUnit, mask, best);
        if (!fields.empty()) raycastFields(origin, dirUnit, mask, best);
    }
    // What stands of the structures on `mask` (it has no bodies but where something is near):
    // a ray meets their standing cells; a capsule's query about a box holds the members there.
    void raycastStructures(const double origin[3], const double dirUnit[3], std::uint32_t mask, RayHitD& best) const;
    void holdStructuresForAABB(const double min[3], const double max[3], std::uint32_t mask) const {
        const float mn[3] = {static_cast<float>(min[0]), static_cast<float>(min[1]), static_cast<float>(min[2])};
        const float mx[3] = {static_cast<float>(max[0]), static_cast<float>(max[1]), static_cast<float>(max[2])};
        for (const auto& s : structures) {
            if (!s || !(s->layers() & mask)) continue;
            float sMin[3], sMax[3];
            if (!s->standingBounds(sMin, sMax)) continue;
            if (mx[0] < sMin[0] || mn[0] > sMax[0] || mx[1] < sMin[1] || mn[1] > sMax[1] ||
                mx[2] < sMin[2] || mn[2] > sMax[2]) {
                continue;
            }
            s->holdBox(mn, mx);
        }
    }
    void applyFrameAndGravityForces(float dt);
    void wakeDynamicBodiesInZone(const GravityZoneDesc& d);
};

}  // namespace bro::dynamics
