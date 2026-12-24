#include "world_internal.h"

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <unordered_set>
#include <cstdint>

namespace bro::dynamics {

using namespace world_detail;

World::World() : impl_(std::make_unique<Impl>()) {
    b3WorldDef wd = b3DefaultWorldDef();
    wd.gravity = b3Vec3{0.0f, -9.81f, 0.0f};
    impl_->world = b3CreateWorld(&wd);
    b3BodyDef gd = b3DefaultBodyDef();
    impl_->ground = b3CreateBody(impl_->world, &gd);
    b3World_SetPreSolveCallback(impl_->world, &Impl::preSolve, impl_.get());
}

void World::setWarmStarting(bool enable) {
    if (impl_) b3World_EnableWarmStarting(impl_->world, enable);
}

void World::setContactRecycleDistance(float distance) {
    if (impl_ && std::isfinite(distance) && distance >= 0.0f) {
        b3World_SetContactRecycleDistance(impl_->world, distance);
    }
}

World::~World() {
    if (impl_->stepper.joinable()) {
        {
            std::lock_guard<std::mutex> lock(impl_->stepMutex);
            impl_->stopStepper = true;
        }
        impl_->stepCv.notify_all();
        impl_->stepper.join();  // (after the step in flight, if one is)
    }
    impl_->structures.clear();
    impl_->destroyBridges();
    if (b3World_IsValid(impl_->world)) b3DestroyWorld(impl_->world);
    for (BodyRec& r : impl_->bodies) {
        if (r.mesh) b3DestroyMesh(r.mesh);
        if (r.heightField) b3DestroyHeightField(r.heightField);
    }
}

void World::setGravity(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    impl_->baseGravity[0] = x;
    impl_->baseGravity[1] = y;
    impl_->baseGravity[2] = z;
    impl_->sea.set(impl_->sea.water, std::abs(static_cast<double>(y)));
    if (!impl_->customForcesActive) b3World_SetGravity(impl_->world, b3Vec3{x, y, z});
}
int World::autoWorkerCount() noexcept {
    const unsigned hw = std::thread::hardware_concurrency();
    return std::clamp<int>(static_cast<int>(hw / 2u), 2, 12);
}

void World::setMaxSpeed(float speed) {
    if (!std::isfinite(speed) || !(speed > 0.0f)) return;
    b3World_SetMaximumLinearSpeed(impl_->world, speed);
}
void World::setContactHertz(float hertz) {
    if (!std::isfinite(hertz)) return;
    // (Damping and push-out speed stay Box3D's defaults.)
    const b3WorldDef d = b3DefaultWorldDef();
    b3World_SetContactTuning(impl_->world, hertz > 0.0f ? hertz : d.contactHertz, d.contactDampingRatio, d.contactSpeed);
}
void World::setHitSpeed(float speed) {
    if (!std::isfinite(speed) || speed < 0.0f) return;
    b3World_SetHitEventThreshold(impl_->world, speed);
}
void World::setWorkers(int workers) {
    const int next = workers <= 0 ? autoWorkerCount() : std::clamp(workers, 1, 16);
    if (next != impl_->workerCount) {
        impl_->workerCount = next;
        impl_->fanoutPool.reset();
    }
    b3World_SetWorkerCount(impl_->world, impl_->workerCount);
}

std::uint32_t World::addCapsule(const BodyDesc& d, float radius, float halfHeight) {
    if (!finiteBodyDesc(d) || !std::isfinite(radius) || !std::isfinite(halfHeight) ||
        !(radius > 0.0f) || !(halfHeight >= 0.0f)) {
        return kWorld;
    }
    const float volume = 3.14159265f * radius * radius * (2.0f * halfHeight + 1.33333333f * radius);
    if (!finiteDensity(d.mass, volume)) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    if (slot == kWorld) return kWorld;
    const b3ShapeDef sd = impl_->shape(d, volume);
    const b3Capsule c{b3Vec3{0, -halfHeight, 0}, b3Vec3{0, halfHeight, 0}, radius};
    b3CreateCapsuleShape(id, &sd, &c);
    impl_->bodies[slot].shape = BodyShape::Capsule;
    impl_->bodies[slot].extentSize = 2.0f * (radius + halfHeight);
    impl_->bodies[slot].snapGeom = 3;
    impl_->bodies[slot].localRadius = radius;
    impl_->bodies[slot].localHalfHeight = halfHeight;
    return slot;
}

std::uint32_t World::addHull(const BodyDesc& d, const float* xyz, int points) {
    if (!finiteBodyDesc(d) || !xyz || points < 4) return kWorld;
    std::vector<b3Vec3> pts(static_cast<std::size_t>(points));
    for (int i = 0; i < points; i++) {
        const float* p = xyz + 3 * static_cast<std::size_t>(i);
        if (!finite3f(p)) return kWorld;
        pts[static_cast<std::size_t>(i)] = v3(p);
    }
    b3HullData* hull = b3CreateHull(pts.data(), points, points);
    if (!hull) return kWorld;
    if (!finiteDensity(d.mass, hull->volume)) {
        b3DestroyHull(hull);
        return kWorld;
    }
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    if (slot == kWorld) {
        b3DestroyHull(hull);
        return kWorld;
    }
    const b3ShapeDef sd = impl_->shape(d, hull->volume);
    b3CreateHullShape(id, &sd, hull);
    float mn[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, mx[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (int i = 0; i < points; ++i) {
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], xyz[3 * i + k]);
            mx[k] = std::max(mx[k], xyz[3 * i + k]);
        }
    }
    const float half[3] = {0.5f * (mx[0] - mn[0]), 0.5f * (mx[1] - mn[1]), 0.5f * (mx[2] - mn[2])};
    classifyBoxShape(half, impl_->bodies[slot].shape, impl_->bodies[slot].extentSize);
    b3DestroyHull(hull);
    return slot;
}

std::uint32_t World::addMesh(const BodyDesc& d, const float* xyz, int vertices, const std::int32_t* indices,
                             int triangles) {
    if (!finiteBodyDesc(d) || !xyz || !indices || vertices < 3 || triangles < 1) return kWorld;
    std::vector<b3Vec3> verts(static_cast<std::size_t>(vertices));
    for (int i = 0; i < vertices; i++) {
        const float* p = xyz + 3 * static_cast<std::size_t>(i);
        if (!finite3f(p)) return kWorld;
        verts[static_cast<std::size_t>(i)] = v3(p);
    }
    std::vector<std::int32_t> idx(indices, indices + 3 * static_cast<std::size_t>(triangles));
    for (std::int32_t i : idx) {
        if (i < 0 || i >= vertices) return kWorld;
    }
    b3MeshDef md = {};
    md.vertices = verts.data();
    md.indices = idx.data();
    md.vertexCount = vertices;
    md.triangleCount = triangles;
    md.identifyEdges = true;
    b3MeshData* mesh = b3CreateMesh(&md, nullptr, 0);
    if (!mesh) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id, true);
    if (slot == kWorld) {
        b3DestroyMesh(mesh);
        return kWorld;
    }
    const b3ShapeDef sd = impl_->shape(d, 0.0f);
    b3CreateMeshShape(id, &sd, mesh, b3Vec3{1, 1, 1});
    impl_->bodies[slot].mesh = mesh;
    impl_->bodies[slot].shape = BodyShape::Mesh;
    float mn[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, mx[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (int i = 0; i < vertices; ++i) {
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], xyz[3 * i + k]);
            mx[k] = std::max(mx[k], xyz[3 * i + k]);
        }
    }
    impl_->bodies[slot].extentSize = std::max(0.25f, std::cbrt(std::max(1e-6f,
        (mx[0] - mn[0]) * (mx[1] - mn[1]) * (mx[2] - mn[2]))));
    return slot;
}

std::uint32_t World::addHeightField(const BodyDesc& d, const float* heights, int countX, int countZ,
                                    const float scale[3], float minH, float maxH) {
    if (!finiteBodyDesc(d) || !heights || countX < 2 || countZ < 2 || !finite3f(scale) ||
        !(scale[0] > 0.0f) || !(scale[1] > 0.0f) || !(scale[2] > 0.0f) ||
        !std::isfinite(minH) || !std::isfinite(maxH) || maxH < minH) {
        return kWorld;
    }
    const std::size_t n = static_cast<std::size_t>(countX) * static_cast<std::size_t>(countZ);
    std::vector<float> copy(heights, heights + n);
    for (float h : copy) {
        if (!std::isfinite(h)) return kWorld;
    }
    b3HeightFieldDef hfd = {};
    hfd.heights = copy.data();
    hfd.materialIndices = nullptr;
    hfd.scale = v3(scale);
    hfd.countX = countX;
    hfd.countZ = countZ;
    hfd.globalMinimumHeight = minH;
    hfd.globalMaximumHeight = maxH;
    hfd.clockwiseWinding = false;
    b3HeightFieldData* hf = b3CreateHeightField(&hfd);
    if (!hf) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id, true);
    if (slot == kWorld) {
        b3DestroyHeightField(hf);
        return kWorld;
    }
    BodyDesc sdDesc = d;
    sdDesc.events = false;
    const b3ShapeDef sd = impl_->shape(sdDesc, 0.0f);
    b3CreateHeightFieldShape(id, &sd, hf);
    impl_->bodies[slot].heightField = hf;
    impl_->bodies[slot].shape = BodyShape::Mesh;
    impl_->bodies[slot].extentSize = std::max(4.0f, std::sqrt(static_cast<float>(countX) * scale[0] *
                                                              static_cast<float>(countZ) * scale[2]));
    return slot;
}

std::uint32_t World::addBox(const BodyDesc& d, const float half[3]) {
    if (!finiteBodyDesc(d) || !finite3f(half) ||
        !(half[0] > 0.0f) || !(half[1] > 0.0f) || !(half[2] > 0.0f)) {
        return kWorld;
    }
    const float volume = 8.0f * half[0] * half[1] * half[2];
    if (!finiteDensity(d.mass, volume)) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    if (slot == kWorld) return kWorld;
    const b3ShapeDef sd = impl_->shape(d, volume);
    const b3BoxHull hull = b3MakeBoxHull(half[0], half[1], half[2]);
    b3CreateHullShape(id, &sd, &hull.base);
    classifyBoxShape(half, impl_->bodies[slot].shape, impl_->bodies[slot].extentSize);
    impl_->bodies[slot].snapGeom = 1;
    impl_->bodies[slot].localHalf[0] = half[0];
    impl_->bodies[slot].localHalf[1] = half[1];
    impl_->bodies[slot].localHalf[2] = half[2];
    return slot;
}

std::uint32_t World::addBoxes(const BodyDesc& d, const Part* parts, int count) {
    if (!parts || count < 1) return kWorld;
    bool massless = true;
    for (int i = 0; i < count; i++) {
        const Part& p = parts[i];
        if (!finite3f(p.h) || !(p.h[0] > 0.0f) || !(p.h[1] > 0.0f) || !(p.h[2] > 0.0f) ||
            !finite3f(p.c) || !finiteQuat4f(p.q) || !std::isfinite(p.mass) || p.mass < 0.0f) {
            return kWorld;
        }
        const float volume = 8.0f * p.h[0] * p.h[1] * p.h[2];
        if (!finiteDensity(p.mass, volume)) return kWorld;
        massless = massless && !(p.mass > 0.0f);
    }
    BodyDesc whole = d;
    whole.mass = massless ? 0.0f : 1.0f;
    if (!finiteBodyDesc(whole)) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(whole, id);
    if (slot == kWorld) return kWorld;
    b3ShapeDef sd = impl_->shape(d, 0.0f);
    sd.updateBodyMass = false;
    for (int i = 0; i < count; i++) {
        const Part& p = parts[i];
        const float volume = 8.0f * p.h[0] * p.h[1] * p.h[2];
        sd.density = p.mass > 0.0f && volume > 0.0f ? p.mass / volume : 0.0f;
        b3Transform at;
        at.p = v3(p.c);
        at.q = normalizedQuat(p.q);
        const b3BoxHull hull = b3MakeTransformedBoxHull(p.h[0], p.h[1], p.h[2], at);
        b3CreateHullShape(id, &sd, &hull.base);
    }
    b3Body_ApplyMassFromShapes(id);
    const b3AABB box = b3Body_ComputeAABB(id);
    const float half[3] = {0.5f * (box.upperBound.x - box.lowerBound.x),
                           0.5f * (box.upperBound.y - box.lowerBound.y),
                           0.5f * (box.upperBound.z - box.lowerBound.z)};
    classifyBoxShape(half, impl_->bodies[slot].shape, impl_->bodies[slot].extentSize);
    if (count == 1 && parts[0].c[0] == 0.0f && parts[0].c[1] == 0.0f && parts[0].c[2] == 0.0f &&
        parts[0].q[0] == 0.0f && parts[0].q[1] == 0.0f && parts[0].q[2] == 0.0f) {
        impl_->bodies[slot].snapGeom = 1;
        impl_->bodies[slot].localHalf[0] = parts[0].h[0];
        impl_->bodies[slot].localHalf[1] = parts[0].h[1];
        impl_->bodies[slot].localHalf[2] = parts[0].h[2];
    }
    return slot;
}

void World::bounds(std::uint32_t body, float min[3], float max[3]) const {
    min[0] = min[1] = min[2] = max[0] = max[1] = max[2] = 0.0f;
    if (!impl_->hasValidBody(body)) return;
    const b3AABB box = b3Body_ComputeAABB(impl_->bodies[body].id);
    put(min, box.lowerBound);
    put(max, box.upperBound);
}

void World::pressing(std::uint32_t body, std::vector<Press>& out) const {
    out.clear();
    if (!impl_->hasValidBody(body)) return;
    const b3BodyId id = impl_->bodies[body].id;
    const int capacity = b3Body_GetContactCapacity(id);
    if (capacity < 1) return;
    // (Its own on each thread: the structures ask this of their bodies at once.)
    thread_local std::vector<b3ContactData> scratch;
    if (static_cast<int>(scratch.size()) < capacity) scratch.resize(static_cast<std::size_t>(capacity));
    const int count = b3Body_GetContactData(id, scratch.data(), capacity);
    for (int i = 0; i < count; i++) {
        const b3ContactData& c = scratch[static_cast<std::size_t>(i)];
        std::uint32_t a, b;
        if (!impl_->bodyOf(c.shapeIdA, a) || !impl_->bodyOf(c.shapeIdB, b)) continue;
        const bool first = a == body;
        const b3Pos origin = b3Body_GetWorldCenter(b3Shape_GetBody(c.shapeIdA));
        for (int m = 0; m < c.manifoldCount; m++) {
            const b3Manifold& mf = c.manifolds[m];
            bool gripped = false;
            for (int k = 0; k < mf.pointCount; k++) {
                const float imp = mf.points[k].totalNormalImpulse;
                if (!(imp > 0.0f)) continue;
                Press p;
                if (!gripped) {
                    gripped = true;
                    const float s = (first ? -1.0f : 1.0f) * static_cast<float>(impl_->lastSubsteps);
                    p.friction[0] = mf.frictionImpulse.x * s;
                    p.friction[1] = mf.frictionImpulse.y * s;
                    p.friction[2] = mf.frictionImpulse.z * s;
                }
                p.other = first ? b : a;
                putPos(p.point, b3OffsetPos(origin, mf.points[k].anchorA));
                // The normal runs from the first to the second, which is how the second is pushed.
                const float s = first ? -imp : imp;
                p.impulse[0] = mf.normal.x * s;
                p.impulse[1] = mf.normal.y * s;
                p.impulse[2] = mf.normal.z * s;
                out.push_back(p);
            }
        }
    }
}

void World::gravity(float out[3]) const {
    out[0] = impl_->baseGravity[0];
    out[1] = impl_->baseGravity[1];
    out[2] = impl_->baseGravity[2];
}

void World::center(std::uint32_t body, float out[3]) const {
    out[0] = out[1] = out[2] = 0.0f;
    if (impl_->hasValidBody(body)) putPos(out, b3Body_GetWorldCenter(impl_->bodies[body].id));
}

void World::velocityAt(std::uint32_t body, const float at[3], float out[3]) const {
    out[0] = out[1] = out[2] = 0.0f;
    if (impl_->hasValidBody(body)) put(out, b3Body_GetWorldPointVelocity(impl_->bodies[body].id, b3Pos{at[0], at[1], at[2]}));
}

int World::touching(std::uint32_t body) const {
    return impl_->hasValidBody(body) ? b3Body_GetContactCapacity(impl_->bodies[body].id) : 0;
}

bool World::isAwake(std::uint32_t body) const {
    return impl_->hasValidBody(body) && b3Body_IsAwake(impl_->bodies[body].id);
}

void World::awake(std::vector<Awake>& out) const {
    out.clear();
    std::vector<std::uint8_t> seen(impl_->bodies.size(), 0u);
    const auto take = [&](std::uint32_t body) {
        if (!hasBody(body) || impl_->bodies[body].fixed) return;
        if (seen[body]) return;
        seen[body] = 1u;
        const b3BodyId id = impl_->bodies[body].id;
        if (b3Body_GetType(id) == b3_staticBody || !b3Body_IsAwake(id)) return;
        Awake a;
        a.body = body;
        const b3AABB& box = boundsOf(impl_->bodies[body]);
        put(a.min, box.lowerBound);
        put(a.max, box.upperBound);
        put(a.velocity, b3Body_GetLinearVelocity(id));
        a.mass = b3Body_GetMass(id);
        out.push_back(a);
    };
    for (const Moved& m : impl_->moved) {
        if (!m.asleep) take(m.body);
    }
    for (std::uint32_t body : impl_->fresh) take(body);
}

std::uint32_t World::addStructure(const StructureDesc& d) {
    float gv[3];
    gravity(gv);
    return addStructure(*planStructure(d, gv));
}

std::uint32_t World::addStructure(const StructurePlan& plan) {
    std::uint32_t slot = 0;
    while (slot < impl_->structures.size() && impl_->structures[slot]) slot++;
    if (slot == impl_->structures.size()) impl_->structures.emplace_back();
    impl_->structures[slot] = std::make_unique<Structure>(*this, slot, plan);
    impl_->snapshotDirty = true;
    return slot;
}

void World::removeStructure(std::uint32_t structure) {
    if (structure >= impl_->structures.size() || !impl_->structures[structure]) return;
    impl_->structures[structure]->clear();
    impl_->structures[structure].reset();
    impl_->snapshotDirty = true;
}

Structure* World::structure(std::uint32_t structure) const {
    return structure < impl_->structures.size() ? impl_->structures[structure].get() : nullptr;
}

std::uint32_t World::addSphere(const BodyDesc& d, float radius) {
    if (!finiteBodyDesc(d) || !std::isfinite(radius) || !(radius > 0.0f)) return kWorld;
    const float volume = 4.18879020f * radius * radius * radius;
    if (!finiteDensity(d.mass, volume)) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    if (slot == kWorld) return kWorld;
    const b3ShapeDef sd = impl_->shape(d, volume);
    const b3Sphere s{b3Vec3{0, 0, 0}, radius};
    b3CreateSphereShape(id, &sd, &s);
    impl_->bodies[slot].shape = BodyShape::Sphere;
    impl_->bodies[slot].extentSize = 2.0f * radius;
    impl_->bodies[slot].snapGeom = 2;
    impl_->bodies[slot].localRadius = radius;
    return slot;
}

bool World::hasBody(std::uint32_t body) const { return body < impl_->bodies.size() && impl_->bodies[body].alive; }

void World::removeBody(std::uint32_t body) {
    if (!hasBody(body)) return;
    BodyRec& r = impl_->bodies[body];
    // Box3D takes a body's joints with it; the records go first.
    const std::vector<std::uint32_t> on = r.joints;
    for (std::uint32_t j : on) impl_->dropJoint(j, false);
    impl_->removeBridgeForBody(body);
    for (auto& t : impl_->thin.things) if (t) t->letGoOf(body);
    impl_->skins.erase(body);
    std::erase_if(impl_->thin.carried, [&](const auto& c) { return c.body == body; });
    if (b3Body_IsValid(r.id)) b3DestroyBody(r.id);
    if (r.mesh) b3DestroyMesh(r.mesh);
    if (r.heightField) b3DestroyHeightField(r.heightField);
    r.mesh = nullptr;
    r.heightField = nullptr;
    const bool wasFixed = r.fixed;
    r.alive = false;
    r.id = b3_nullBodyId;
    r.joints.clear();
    impl_->freeBodies.push_back(body);
    impl_->bodyCount--;
    impl_->snapshotDirty = true;
    if (wasFixed) impl_->staticSnapDirty = true;
}

void World::step(float dt, int substeps) {
    join();
    if (!std::isfinite(dt) || !(dt > 0.0f)) return;
    stepNow(dt, substeps);
}

void World::stepAsync(float dt, int substeps) {
    join();
    if (!std::isfinite(dt) || !(dt > 0.0f)) return;
    Impl& s = *impl_;
    if (!s.stepper.joinable()) {
        s.stepper = std::thread([&s, this] {
            std::unique_lock<std::mutex> lock(s.stepMutex);
            for (;;) {
                s.stepCv.wait(lock, [&s] { return s.stepAsked || s.stopStepper; });
                if (s.stepAsked) {
                    s.stepAsked = false;
                    const float dt = s.askedDt;
                    const int substeps = s.askedSubsteps;
                    lock.unlock();
                    stepNow(dt, substeps);
                    lock.lock();
                    s.inFlight.store(false, std::memory_order_release);
                    s.stepCv.notify_all();
                    continue;
                }
                return;
            }
        });
    }
    {
        // Serialize with loadSnapshot()'s lazy publishSnapshotNow() so a
        // snapshot read never overlaps the background step's start.
        std::lock_guard<std::mutex> pubLock(s.publishMutex);
        std::lock_guard<std::mutex> lock(s.stepMutex);
        s.askedDt = dt;
        s.askedSubsteps = substeps;
        s.stepAsked = true;
        s.inFlight.store(true, std::memory_order_release);
    }
    s.stepCv.notify_all();
}

void World::join() {
    Impl& s = *impl_;
    if (!s.inFlight.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> lock(s.stepMutex);
    s.stepCv.wait(lock, [&s] { return !s.inFlight.load(std::memory_order_acquire); });
}

bool World::stepping() const { return impl_->inFlight.load(std::memory_order_acquire); }

void World::stepNow(float dt, int substeps) {
    const auto t0 = std::chrono::steady_clock::now();
    // Advance prevPose for bodies that moved in the previous step (or were created since)
    // so dual-pose interpolation spans [prevPose, currPose] cleanly with O(moved) work.
    for (std::uint32_t slot : impl_->prevMovedSlots) {
        if (slot < impl_->bodies.size() && impl_->bodies[slot].alive) {
            impl_->bodies[slot].prevPose = impl_->bodies[slot].currPose;
        }
    }
    impl_->prevMovedSlots.clear();
    for (std::uint32_t slot : impl_->fresh) {
        if (slot < impl_->bodies.size() && impl_->bodies[slot].alive) {
            impl_->bodies[slot].prevPose = impl_->bodies[slot].currPose;
        }
    }
    if (!impl_->structures.empty()) {
        awake(impl_->awake);
        // What nears each structure, all at once; then their bodies made, one by one.
        std::vector<Structure*>& all = impl_->weighing;
        all.clear();
        for (auto& s : impl_->structures) {
            if (s) all.push_back(s.get());
        }
        impl_->fanout().run(all.size(), [&](std::size_t i) { all[i]->near(dt, impl_->awake); });
        for (Structure* s : all) s->before();
    }
    if (!impl_->fields.empty() || !impl_->instanceTables.empty()) {
        impl_->ensureBridgesForAwakeBodies(dt);
    }
    impl_->applyFrameAndGravityForces(dt);
    impl_->applyWater(*this, dt, substeps);
    impl_->carryThin();
    const auto t1 = std::chrono::steady_clock::now();
    impl_->fresh.clear();
    b3World_Step(impl_->world, dt, substeps < 1 ? 1 : substeps);
    impl_->moved.clear();
    const b3BodyEvents be = b3World_GetBodyEvents(impl_->world);
    impl_->moved.reserve(static_cast<std::size_t>(be.moveCount));
    impl_->prevMovedSlots.reserve(static_cast<std::size_t>(be.moveCount));
    for (int i = 0; i < be.moveCount; i++) {
        const b3BodyMoveEvent& e = be.moveEvents[i];
        if (!e.userData) continue;
        Moved m;
        m.body = slotOf(e.userData);
        m.pose = poseOf(e.transform);
        m.asleep = e.fellAsleep;
        impl_->moved.push_back(m);
        if (m.body < impl_->bodies.size() && impl_->bodies[m.body].alive) {
            BodyRec& r = impl_->bodies[m.body];
            r.currPose.p[0] = e.transform.p.x;
            r.currPose.p[1] = e.transform.p.y;
            r.currPose.p[2] = e.transform.p.z;
            r.currPose.q[0] = e.transform.q.v.x;
            r.currPose.q[1] = e.transform.q.v.y;
            r.currPose.q[2] = e.transform.q.v.z;
            r.currPose.q[3] = e.transform.q.s;
            if (b3Body_IsValid(r.id)) {
                put(r.linVel, b3Body_GetLinearVelocity(r.id));
                put(r.angVel, b3Body_GetAngularVelocity(r.id));
            }
            impl_->prevMovedSlots.push_back(m.body);
        }
    }
    // More went through these than they were made to take.
    impl_->broken.clear();
    const b3JointEvents je = b3World_GetJointEvents(impl_->world);
    for (int i = 0; i < je.count; i++) {
        if (!je.jointEvents[i].userData) continue;
        impl_->broken.push_back(slotOf(je.jointEvents[i].userData));
    }
    for (std::uint32_t j : impl_->broken) impl_->dropJoint(j, true);
    impl_->touched.clear();
    impl_->hits.clear();
    const b3ContactEvents ce = b3World_GetContactEvents(impl_->world);
    for (int i = 0; i < ce.beginCount; i++) {
        Touch t;
        if (impl_->bodyOf(ce.beginEvents[i].shapeIdA, t.a) && impl_->bodyOf(ce.beginEvents[i].shapeIdB, t.b)) {
            impl_->touched.push_back(t);
        }
    }
    for (int i = 0; i < ce.hitCount; i++) {
        const b3ContactHitEvent& e = ce.hitEvents[i];
        Hit h;
        if (!impl_->bodyOf(e.shapeIdA, h.a) || !impl_->bodyOf(e.shapeIdB, h.b)) continue;
        putPos(h.point, e.point);
        put(h.normal, e.normal);
        h.speed = e.approachSpeed;
        impl_->hits.push_back(h);
    }
    const auto t2 = std::chrono::steady_clock::now();
    impl_->letSleep();
    impl_->stepThin(*this, dt);
    const auto t2b = std::chrono::steady_clock::now();
    // What presses on each structure, all at once (each reads the world, writes only its
    // own); then each's work after the step, one by one (it adds and takes bodies); then
    // those whose weight is due weighed, all at once.
    std::vector<Structure*>& some = impl_->weighing;
    some.clear();
    for (auto& s : impl_->structures) {
        if (s) some.push_back(s.get());
    }
    impl_->fanout().run(some.size(), [&](std::size_t i) { some[i]->pressNow(dt); });
    for (Structure* s : some) s->after(dt);
    some.erase(std::remove_if(some.begin(), some.end(), [](Structure* s) { return !s->weighDue(); }), some.end());
    impl_->fanout().run(some.size(), [&](std::size_t i) { some[i]->weighNow(); });
    const auto t3 = std::chrono::steady_clock::now();
    using Ms = std::chrono::duration<double, std::milli>;
    impl_->beforeMs = Ms(t1 - t0).count();
    impl_->solveMs = Ms(t2 - t1).count();
    impl_->afterMs = Ms(t3 - t2b).count();
    impl_->stepMs = Ms(t3 - t0).count();
    impl_->lastDt = dt > 1e-5f ? dt : (1.0f / 60.0f);
    impl_->lastSubsteps = std::max(1, substeps);
    impl_->tapStep(dt);
    impl_->steps++;
    {
        std::lock_guard<std::mutex> pubLock(impl_->publishMutex);
        impl_->publishSnapshotNow();
    }
}

Pose World::pose(std::uint32_t body) const {
    if (!impl_->hasValidBody(body)) return {};
    return poseOf(b3Body_GetTransform(impl_->bodies[body].id));
}

PoseD World::poseD(std::uint32_t body) const {
    PoseD out;
    if (!impl_->hasValidBody(body)) return out;
    const b3WorldTransform t = b3Body_GetTransform(impl_->bodies[body].id);
    out.p[0] = t.p.x; out.p[1] = t.p.y; out.p[2] = t.p.z;
    out.q[0] = t.q.v.x; out.q[1] = t.q.v.y; out.q[2] = t.q.v.z; out.q[3] = t.q.s;
    return out;
}

void World::setPose(std::uint32_t body, const Pose& pose) {
    if (!impl_->can("setPose", body, finitePose(pose), false)) return;
    PoseD d;
    std::copy(pose.p, pose.p + 3, d.p);
    std::copy(pose.q, pose.q + 4, d.q);
    setPoseD(body, d);
}

void World::setPoseD(std::uint32_t body, const PoseD& pose) {
    if (!impl_->can("setPose", body, finitePoseD(pose), false)) return;
    const b3BodyId id = impl_->bodies[body].id;
    const b3Quat q = normalizedQuat(pose.q);
    const b3WorldTransform was = b3Body_GetTransform(id);
    // (By more than pose() rounds: what is put back where it was read has not moved.)
    const auto differs = [](double x, double y) { return std::abs(x - y) > 2e-7 * std::max(1.0, std::abs(x)); };
    const bool moves = differs(was.p.x, pose.p[0]) || differs(was.p.y, pose.p[1]) || differs(was.p.z, pose.p[2]) ||
                       differs(was.q.v.x, q.v.x) || differs(was.q.v.y, q.v.y) || differs(was.q.v.z, q.v.z) || differs(was.q.s, q.s);
    // Moved, it wakes, and with it the bodies at rest on it; or it would hang where it is put, and they where they
    // were. (Nothing that is fixed is awake or asleep: what sleeps against it is looked for, before and after.)
    const bool fixed = b3Body_GetType(id) == b3_staticBody;
    const auto wakeAbout = [&] {
        std::vector<b3BodyId> about;
        b3AABB box = b3Body_ComputeAABB(id);
        constexpr float reach = 0.02f;
        box.lowerBound = b3Sub(box.lowerBound, b3Vec3{reach, reach, reach});
        box.upperBound = b3Add(box.upperBound, b3Vec3{reach, reach, reach});
        b3World_OverlapAABB(impl_->world, box, b3DefaultQueryFilter(), [](b3ShapeId shape, void* to) {
            const b3BodyId other = b3Shape_GetBody(shape);
            if (b3Body_GetType(other) == b3_dynamicBody && !b3Body_IsAwake(other)) static_cast<std::vector<b3BodyId>*>(to)->push_back(other);
            return true;
        }, &about);
        for (const b3BodyId other : about) b3Body_SetAwake(other, true);
    };
    if (moves && fixed) wakeAbout();
    if (moves && !fixed) b3Body_SetAwake(id, true);
    b3Body_SetTransform(id, b3Pos{pose.p[0], pose.p[1], pose.p[2]}, q);
    if (moves && fixed) wakeAbout();
    PoseD norm = pose;
    norm.q[0] = q.v.x; norm.q[1] = q.v.y; norm.q[2] = q.v.z; norm.q[3] = q.s;
    impl_->bodies[body].prevPose = norm;
    impl_->bodies[body].currPose = norm;
    impl_->snapshotDirty = true;
    if (impl_->bodies[body].fixed) impl_->staticSnapDirty = true;
}

void World::velocity(std::uint32_t body, float linear[3], float angular[3]) const {
    b3Vec3 v{0, 0, 0}, w{0, 0, 0};
    if (impl_->hasValidBody(body)) {
        v = b3Body_GetLinearVelocity(impl_->bodies[body].id);
        w = b3Body_GetAngularVelocity(impl_->bodies[body].id);
    }
    linear[0] = v.x; linear[1] = v.y; linear[2] = v.z;
    angular[0] = w.x; angular[1] = w.y; angular[2] = w.z;
}

void World::setVelocity(std::uint32_t body, const float linear[3], const float angular[3]) {
    if (!impl_->can("setVelocity", body, finite3f(linear) && finite3f(angular), false)) return;
    b3Body_SetLinearVelocity(impl_->bodies[body].id, v3(linear));
    b3Body_SetAngularVelocity(impl_->bodies[body].id, v3(angular));
}

void World::applyImpulse(std::uint32_t body, const float impulse[3], const float at[3]) {
    if (!impl_->can("applyImpulse", body, finite3f(impulse) && finite3f(at), true)) return;
    b3Body_ApplyLinearImpulse(impl_->bodies[body].id, v3(impulse), b3Pos{at[0], at[1], at[2]}, true);
}

void World::applyForce(std::uint32_t body, const float force[3], const float at[3]) {
    if (!impl_->can("applyForce", body, finite3f(force) && finite3f(at), true)) return;
    b3Body_ApplyForce(impl_->bodies[body].id, v3(force), b3Pos{at[0], at[1], at[2]}, true);
}

void World::applyTorque(std::uint32_t body, const float torque[3]) {
    if (!impl_->can("applyTorque", body, finite3f(torque), true)) return;
    b3Body_ApplyTorque(impl_->bodies[body].id, v3(torque), true);
}

float World::mass(std::uint32_t body) const { return impl_->hasValidBody(body) ? b3Body_GetMass(impl_->bodies[body].id) : 0.0f; }

void World::moveTo(std::uint32_t body, const Pose& pose, float dt) {
    if (!impl_->can("moveTo", body, finitePose(pose) && std::isfinite(dt) && dt > 0.0f, false)) return;
    b3WorldTransform t;
    t.p = b3Pos{pose.p[0], pose.p[1], pose.p[2]};
    t.q = normalizedQuat(pose.q);
    impl_->sent(body, t, dt);
    b3Body_SetTargetTransform(impl_->bodies[body].id, t, dt, true);
}

void World::moveToD(std::uint32_t body, const PoseD& pose, float dt) {
    if (!impl_->can("moveTo", body, finitePoseD(pose) && std::isfinite(dt) && dt > 0.0f, false)) return;
    b3WorldTransform t;
    t.p = b3Pos{pose.p[0], pose.p[1], pose.p[2]};
    t.q = normalizedQuat(pose.q);
    impl_->sent(body, t, dt);
    b3Body_SetTargetTransform(impl_->bodies[body].id, t, dt, true);
}

void World::wake(std::uint32_t body) {
    if (impl_->hasValidBody(body)) b3Body_SetAwake(impl_->bodies[body].id, true);
}

void World::setFilter(std::uint32_t body, std::uint32_t layers, std::uint32_t mask) {
    if (!impl_->hasValidBody(body)) return;
    world_detail::BodyRec& r = impl_->bodies[body];
    const int n = b3Body_GetShapeCount(r.id);
    std::vector<b3ShapeId> shapes(static_cast<std::size_t>(std::max(0, n)));
    b3Body_GetShapes(r.id, shapes.data(), n);
    for (const b3ShapeId s : shapes) {
        b3Filter f = b3Shape_GetFilter(s);
        f.categoryBits = layers;
        f.maskBits = mask;
        b3Shape_SetFilter(s, f, true);
    }
    r.layers = layers;
}

const std::vector<Moved>& World::moved() const { return impl_->moved; }
const std::vector<std::uint32_t>& World::broken() const { return impl_->broken; }
const std::vector<Touch>& World::touched() const { return impl_->touched; }
const std::vector<Hit>& World::hits() const { return impl_->hits; }

void World::setBodyMaterial(std::uint32_t body, std::string material) {
    if (hasBody(body)) impl_->bodies[body].material = std::move(material);
}

const std::string& World::bodyMaterial(std::uint32_t body) const {
    static const std::string kEmpty;
    return hasBody(body) ? impl_->bodies[body].material : kEmpty;
}

BodyShapeInfo World::bodyShapeInfo(std::uint32_t body) const {
    BodyShapeInfo info;
    if (!hasBody(body)) return info;
    const BodyRec& r = impl_->bodies[body];
    info.shape = r.shape;
    info.extentSize = r.extentSize;
    info.mass = (r.fixed || !b3Body_IsValid(r.id)) ? 0.0f : b3Body_GetMass(r.id);
    return info;
}

std::uint64_t World::stepCount() const { return impl_->steps; }
float World::lastStepDt() const { return impl_->lastDt; }
std::uint32_t World::addThin(ThinDesc d) {
    join();
    if (!Thin::sound(d)) return kWorld;
    auto& all = impl_->thin.things;
    std::uint32_t slot = 0;
    while (slot < all.size() && all[slot]) slot++;
    if (slot == all.size()) all.emplace_back();
    all[slot] = std::make_unique<Thin>(std::move(d));
    impl_->thin.kept.clear();
    impl_->thin.touching.clear();
    return slot;
}

void World::removeThin(std::uint32_t thin) {
    join();
    if (thin >= impl_->thin.things.size()) return;
    impl_->thin.things[thin].reset();
    impl_->thin.kept.clear();
    impl_->thin.touching.clear();
}

Thin* World::thin(std::uint32_t thin) const {
    return thin < impl_->thin.things.size() ? impl_->thin.things[thin].get() : nullptr;
}

std::uint32_t World::thinCount() const { return static_cast<std::uint32_t>(impl_->thin.things.size()); }

void World::setThinRate(float hertz) {
    if (std::isfinite(hertz)) impl_->thin.rate = std::clamp(hertz, 60.0f, 20000.0f);
}

std::uint32_t World::structureCount() const { return static_cast<std::uint32_t>(impl_->structures.size()); }

void World::activeContacts(std::vector<ContactState>& out) const {
    out.clear();
    const float invDt = 1.0f / std::max(1e-4f, impl_->lastDt);
    std::unordered_set<std::uint64_t> seenPairs;
    seenPairs.reserve(impl_->moved.size() * 2);
    for (const Moved& mv : impl_->moved) {
        const std::uint32_t body = mv.body;
        if (!hasBody(body) || impl_->bodies[body].fixed) continue;
        const b3BodyId id = impl_->bodies[body].id;
        const int cap = b3Body_GetContactCapacity(id);
        if (cap < 1) continue;
        if (static_cast<int>(impl_->contactScratch.size()) < cap) {
            impl_->contactScratch.resize(static_cast<std::size_t>(cap));
        }
        const int n = b3Body_GetContactData(id, impl_->contactScratch.data(), cap);
        for (int i = 0; i < n; ++i) {
            const b3ContactData& c = impl_->contactScratch[static_cast<std::size_t>(i)];
            std::uint32_t a, b;
            if (!impl_->bodyOf(c.shapeIdA, a) || !impl_->bodyOf(c.shapeIdB, b)) continue;
            const std::uint32_t lo = std::min(a, b), hi = std::max(a, b);
            const std::uint64_t key = (static_cast<std::uint64_t>(lo) << 32) | hi;
            if (!seenPairs.insert(key).second) continue;

            float totalImp = 0.0f;
            float pt[3] = {0, 0, 0};
            float norm[3] = {0, 1, 0};
            int ptCount = 0;
            const b3Pos originA = b3Body_GetWorldCenter(b3Shape_GetBody(c.shapeIdA));
            for (int m = 0; m < c.manifoldCount; ++m) {
                const b3Manifold& mf = c.manifolds[m];
                for (int k = 0; k < mf.pointCount; ++k) {
                    const float imp = mf.points[k].totalNormalImpulse;
                    if (!(imp > 0.0f)) continue;
                    totalImp += imp;
                    float wp[3];
                    putPos(wp, b3OffsetPos(originA, mf.points[k].anchorA));
                    pt[0] += wp[0]; pt[1] += wp[1]; pt[2] += wp[2];
                    norm[0] = mf.normal.x; norm[1] = mf.normal.y; norm[2] = mf.normal.z;
                    ++ptCount;
                }
            }
            if (ptCount == 0 || !(totalImp > 1e-5f)) continue;
            const float invPts = 1.0f / static_cast<float>(ptCount);
            pt[0] *= invPts; pt[1] *= invPts; pt[2] *= invPts;

            float va[3], vb[3];
            velocityAt(a, pt, va);
            velocityAt(b, pt, vb);
            const float vr[3] = {va[0] - vb[0], va[1] - vb[1], va[2] - vb[2]};
            const float vn = vr[0] * norm[0] + vr[1] * norm[1] + vr[2] * norm[2];
            const float vt[3] = {vr[0] - norm[0] * vn, vr[1] - norm[1] * vn, vr[2] - norm[2] * vn};
            const float slide = std::sqrt(vt[0] * vt[0] + vt[1] * vt[1] + vt[2] * vt[2]);

            // Rolling speed estimate from relative angular speed times radius to contact.
            float la[3], wa[3], lb[3], wb[3], ca[3], cb[3];
            velocity(a, la, wa);
            velocity(b, lb, wb);
            center(a, ca);
            center(b, cb);
            const float ra[3] = {pt[0] - ca[0], pt[1] - ca[1], pt[2] - ca[2]};
            const float rb[3] = {pt[0] - cb[0], pt[1] - cb[1], pt[2] - cb[2]};
            const float waMag = std::sqrt(wa[0] * wa[0] + wa[1] * wa[1] + wa[2] * wa[2]);
            const float wbMag = std::sqrt(wb[0] * wb[0] + wb[1] * wb[1] + wb[2] * wb[2]);
            const float rA = std::sqrt(ra[0] * ra[0] + ra[1] * ra[1] + ra[2] * ra[2]);
            const float rB = std::sqrt(rb[0] * rb[0] + rb[1] * rb[1] + rb[2] * rb[2]);
            const float spinSurf = std::max(waMag * rA, wbMag * rB);
            const float roll = spinSurf > 0.05f ? std::max(0.0f, spinSurf - 0.5f * slide) : 0.0f;

            ContactState cs;
            cs.a = a;
            cs.b = b;
            cs.point[0] = pt[0]; cs.point[1] = pt[1]; cs.point[2] = pt[2];
            cs.normal[0] = norm[0]; cs.normal[1] = norm[1]; cs.normal[2] = norm[2];
            cs.normalForce = totalImp * invDt;
            cs.slideSpeed = slide;
            cs.rollSpeed = roll;
            out.push_back(cs);
        }
    }
}

void World::reportHit(const Hit& hit) { impl_->hits.push_back(hit); }

void World::fixedTriangles(std::uint32_t mask, std::vector<float>& xyz, std::vector<std::uint32_t>& indices) const {
    std::vector<b3ShapeId> shapes;
    for (const BodyRec& r : impl_->bodies) {
        if (!r.alive || !r.fixed || !b3Body_IsValid(r.id) || !(r.layers & mask)) continue;
        const b3WorldTransform t = b3Body_GetTransform(r.id);
        shapes.resize(static_cast<std::size_t>(b3Body_GetShapeCount(r.id)));
        const int n = b3Body_GetShapes(r.id, shapes.data(), static_cast<int>(shapes.size()));
        for (int s = 0; s < n; s++) {
            const std::uint32_t base = static_cast<std::uint32_t>(xyz.size() / 3);
            const auto vertex = [&](b3Vec3 local) {
                float p[3];
                putPos(p, b3TransformWorldPoint(t, local));
                xyz.insert(xyz.end(), p, p + 3);
            };
            const b3ShapeType type = b3Shape_GetType(shapes[static_cast<std::size_t>(s)]);
            if (type == b3_hullShape) {
                const b3HullData* h = b3Shape_GetHull(shapes[static_cast<std::size_t>(s)]);
                const b3Vec3* pts = b3GetHullPoints(h);
                const b3HullHalfEdge* edges = b3GetHullEdges(h);
                const b3HullFace* faces = b3GetHullFaces(h);
                for (int i = 0; i < h->vertexCount; i++) vertex(pts[i]);
                for (int fi = 0; fi < h->faceCount; fi++) {
                    const std::uint8_t first = faces[fi].edge;
                    const std::uint32_t v0 = edges[first].origin;
                    for (std::uint8_t e = edges[first].next; edges[e].next != first; e = edges[e].next) {
                        indices.push_back(base + v0);
                        indices.push_back(base + edges[e].origin);
                        indices.push_back(base + edges[edges[e].next].origin);
                    }
                }
            } else if (type == b3_meshShape) {
                const b3Mesh m = b3Shape_GetMesh(shapes[static_cast<std::size_t>(s)]);
                const b3Vec3* verts = b3GetMeshVertices(m.data);
                const b3MeshTriangle* tris = b3GetMeshTriangles(m.data);
                for (int i = 0; i < m.data->vertexCount; i++) {
                    vertex(b3Vec3{verts[i].x * m.scale.x, verts[i].y * m.scale.y, verts[i].z * m.scale.z});
                }
                for (int i = 0; i < m.data->triangleCount; i++) {
                    indices.push_back(base + static_cast<std::uint32_t>(tris[i].index1));
                    indices.push_back(base + static_cast<std::uint32_t>(tris[i].index2));
                    indices.push_back(base + static_cast<std::uint32_t>(tris[i].index3));
                }
            }
        }
    }
}

std::vector<Bounds> World::fixedBounds(std::uint32_t mask) const {
    std::vector<Bounds> out;
    for (std::size_t i = 0; i < impl_->bodies.size(); i++) {
        const BodyRec& r = impl_->bodies[i];
        if (!r.alive || !r.fixed || !b3Body_IsValid(r.id) || !(r.layers & mask)) continue;
        const b3AABB box = b3Body_ComputeAABB(r.id);
        Bounds b;
        b.body = static_cast<std::uint32_t>(i);
        put(b.min, box.lowerBound);
        put(b.max, box.upperBound);
        out.push_back(b);
    }
    return out;
}

Counts World::counts() const {
    Counts c;
    c.bodies = impl_->bodyCount;
    c.joints = impl_->jointCount;
    c.awake = b3World_GetAwakeBodyCount(impl_->world);
    c.workers = impl_->workerCount;
    c.stepMs = impl_->stepMs;
    c.beforeMs = impl_->beforeMs;
    c.solveMs = impl_->solveMs;
    c.afterMs = impl_->afterMs;
    c.thinMs = impl_->thin.any() ? impl_->thin.ms : 0;
    c.publishMs = impl_->publishMs;
    return c;
}

}  // namespace bro::dynamics
