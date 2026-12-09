#include "world_internal.h"

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cmath>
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
    impl_->baseGravity[0] = x;
    impl_->baseGravity[1] = y;
    impl_->baseGravity[2] = z;
    if (!impl_->customForcesActive) b3World_SetGravity(impl_->world, b3Vec3{x, y, z});
}
void World::setMaxSpeed(float speed) { b3World_SetMaximumLinearSpeed(impl_->world, speed); }
void World::setHitSpeed(float speed) { b3World_SetHitEventThreshold(impl_->world, speed); }
void World::setWorkers(int workers) { b3World_SetWorkerCount(impl_->world, std::clamp(workers, 1, 16)); }

std::uint32_t World::addCapsule(const BodyDesc& d, float radius, float halfHeight) {
    if (!(radius > 0.0f) || !(halfHeight >= 0.0f)) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    const float volume = 3.14159265f * radius * radius * (2.0f * halfHeight + 1.33333333f * radius);
    const b3ShapeDef sd = impl_->shape(d, volume);
    const b3Capsule c{b3Vec3{0, -halfHeight, 0}, b3Vec3{0, halfHeight, 0}, radius};
    b3CreateCapsuleShape(id, &sd, &c);
    impl_->bodies[slot].shape = BodyShape::Capsule;
    impl_->bodies[slot].extentSize = 2.0f * (radius + halfHeight);
    return slot;
}

std::uint32_t World::addHull(const BodyDesc& d, const float* xyz, int points) {
    if (!xyz || points < 4) return kWorld;
    std::vector<b3Vec3> pts(static_cast<std::size_t>(points));
    for (int i = 0; i < points; i++) pts[static_cast<std::size_t>(i)] = v3(xyz + 3 * static_cast<std::size_t>(i));
    b3HullData* hull = b3CreateHull(pts.data(), points, points);
    if (!hull) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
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
    if (!xyz || !indices || vertices < 3 || triangles < 1) return kWorld;
    std::vector<b3Vec3> verts(static_cast<std::size_t>(vertices));
    for (int i = 0; i < vertices; i++) verts[static_cast<std::size_t>(i)] = v3(xyz + 3 * static_cast<std::size_t>(i));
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
    if (!heights || countX < 2 || countZ < 2 || !(scale[0] > 0.0f) || !(scale[1] > 0.0f) || !(scale[2] > 0.0f) ||
        maxH < minH) {
        return kWorld;
    }
    const std::size_t n = static_cast<std::size_t>(countX) * static_cast<std::size_t>(countZ);
    std::vector<float> copy(heights, heights + n);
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
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    const b3ShapeDef sd = impl_->shape(d, 8.0f * half[0] * half[1] * half[2]);
    const b3BoxHull hull = b3MakeBoxHull(half[0], half[1], half[2]);
    b3CreateHullShape(id, &sd, &hull.base);
    classifyBoxShape(half, impl_->bodies[slot].shape, impl_->bodies[slot].extentSize);
    return slot;
}

std::uint32_t World::addBoxes(const BodyDesc& d, const Part* parts, int count) {
    if (count < 1) return kWorld;
    bool massless = true;
    for (int i = 0; i < count; i++) massless = massless && !(parts[i].mass > 0.0f);
    BodyDesc whole = d;
    whole.mass = massless ? 0.0f : 1.0f;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(whole, id);
    b3ShapeDef sd = impl_->shape(d, 0.0f);
    sd.updateBodyMass = false;
    for (int i = 0; i < count; i++) {
        const Part& p = parts[i];
        const float volume = 8.0f * p.h[0] * p.h[1] * p.h[2];
        sd.density = p.mass > 0.0f && volume > 0.0f ? p.mass / volume : 0.0f;
        b3Transform at;
        at.p = v3(p.c);
        at.q = quat(p.q);
        const b3BoxHull hull = b3MakeTransformedBoxHull(p.h[0], p.h[1], p.h[2], at);
        b3CreateHullShape(id, &sd, &hull.base);
    }
    b3Body_ApplyMassFromShapes(id);
    const b3AABB box = b3Body_ComputeAABB(id);
    const float half[3] = {0.5f * (box.upperBound.x - box.lowerBound.x),
                           0.5f * (box.upperBound.y - box.lowerBound.y),
                           0.5f * (box.upperBound.z - box.lowerBound.z)};
    classifyBoxShape(half, impl_->bodies[slot].shape, impl_->bodies[slot].extentSize);
    return slot;
}

void World::bounds(std::uint32_t body, float min[3], float max[3]) const {
    min[0] = min[1] = min[2] = max[0] = max[1] = max[2] = 0.0f;
    if (!hasBody(body)) return;
    const b3AABB box = b3Body_ComputeAABB(impl_->bodies[body].id);
    put(min, box.lowerBound);
    put(max, box.upperBound);
}

void World::pressing(std::uint32_t body, std::vector<Press>& out) const {
    out.clear();
    if (!hasBody(body)) return;
    const b3BodyId id = impl_->bodies[body].id;
    const int capacity = b3Body_GetContactCapacity(id);
    if (capacity < 1) return;
    if (static_cast<int>(impl_->contactScratch.size()) < capacity) {
        impl_->contactScratch.resize(static_cast<std::size_t>(capacity));
    }
    const int count = b3Body_GetContactData(id, impl_->contactScratch.data(), capacity);
    for (int i = 0; i < count; i++) {
        const b3ContactData& c = impl_->contactScratch[static_cast<std::size_t>(i)];
        std::uint32_t a, b;
        if (!impl_->bodyOf(c.shapeIdA, a) || !impl_->bodyOf(c.shapeIdB, b)) continue;
        const bool first = a == body;
        const b3Pos origin = b3Body_GetWorldCenter(b3Shape_GetBody(c.shapeIdA));
        for (int m = 0; m < c.manifoldCount; m++) {
            const b3Manifold& mf = c.manifolds[m];
            for (int k = 0; k < mf.pointCount; k++) {
                const float imp = mf.points[k].totalNormalImpulse;
                if (!(imp > 0.0f)) continue;
                Press p;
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
    if (hasBody(body)) putPos(out, b3Body_GetWorldCenter(impl_->bodies[body].id));
}

void World::velocityAt(std::uint32_t body, const float at[3], float out[3]) const {
    out[0] = out[1] = out[2] = 0.0f;
    if (hasBody(body)) put(out, b3Body_GetWorldPointVelocity(impl_->bodies[body].id, b3Pos{at[0], at[1], at[2]}));
}

int World::touching(std::uint32_t body) const {
    return hasBody(body) ? b3Body_GetContactCapacity(impl_->bodies[body].id) : 0;
}

bool World::isAwake(std::uint32_t body) const {
    return hasBody(body) && b3Body_IsAwake(impl_->bodies[body].id);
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
        const b3AABB box = b3Body_ComputeAABB(id);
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
    return slot;
}

void World::removeStructure(std::uint32_t structure) {
    if (structure >= impl_->structures.size() || !impl_->structures[structure]) return;
    impl_->structures[structure]->clear();
    impl_->structures[structure].reset();
}

Structure* World::structure(std::uint32_t structure) const {
    return structure < impl_->structures.size() ? impl_->structures[structure].get() : nullptr;
}

std::uint32_t World::addSphere(const BodyDesc& d, float radius) {
    if (!(radius > 0.0f)) return kWorld;
    b3BodyId id;
    const std::uint32_t slot = impl_->add(d, id);
    const b3ShapeDef sd = impl_->shape(d, 4.18879020f * radius * radius * radius);
    const b3Sphere s{b3Vec3{0, 0, 0}, radius};
    b3CreateSphereShape(id, &sd, &s);
    impl_->bodies[slot].shape = BodyShape::Sphere;
    impl_->bodies[slot].extentSize = 2.0f * radius;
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
    if (b3Body_IsValid(r.id)) b3DestroyBody(r.id);
    if (r.mesh) b3DestroyMesh(r.mesh);
    if (r.heightField) b3DestroyHeightField(r.heightField);
    r.mesh = nullptr;
    r.heightField = nullptr;
    r.alive = false;
    r.id = b3_nullBodyId;
    r.joints.clear();
    impl_->freeBodies.push_back(body);
    impl_->bodyCount--;
}

void World::step(float dt, int substeps) {
    join();
    stepNow(dt, substeps);
}

void World::stepAsync(float dt, int substeps) {
    join();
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
    if (!impl_->structures.empty()) {
        awake(impl_->awake);
        for (auto& s : impl_->structures) {
            if (s) s->before(dt, impl_->awake);
        }
    }
    if (!impl_->fields.empty() || !impl_->instanceTables.empty()) {
        impl_->ensureBridgesForAwakeBodies(dt);
    }
    impl_->applyFrameAndGravityForces(dt);
    const auto t1 = std::chrono::steady_clock::now();
    impl_->fresh.clear();
    b3World_Step(impl_->world, dt, substeps < 1 ? 1 : substeps);
    impl_->moved.clear();
    const b3BodyEvents be = b3World_GetBodyEvents(impl_->world);
    impl_->moved.reserve(static_cast<std::size_t>(be.moveCount));
    for (int i = 0; i < be.moveCount; i++) {
        const b3BodyMoveEvent& e = be.moveEvents[i];
        if (!e.userData) continue;
        Moved m;
        m.body = slotOf(e.userData);
        m.pose = poseOf(e.transform);
        m.asleep = e.fellAsleep;
        impl_->moved.push_back(m);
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
    for (auto& s : impl_->structures) {
        if (s) s->after(dt);
    }
    const auto t3 = std::chrono::steady_clock::now();
    using Ms = std::chrono::duration<double, std::milli>;
    impl_->beforeMs = Ms(t1 - t0).count();
    impl_->solveMs = Ms(t2 - t1).count();
    impl_->afterMs = Ms(t3 - t2).count();
    impl_->stepMs = Ms(t3 - t0).count();
    impl_->lastDt = dt > 1e-5f ? dt : (1.0f / 60.0f);
    impl_->tapStep(dt);
    impl_->steps++;
}

Pose World::pose(std::uint32_t body) const {
    if (!hasBody(body)) return {};
    return poseOf(b3Body_GetTransform(impl_->bodies[body].id));
}

PoseD World::poseD(std::uint32_t body) const {
    PoseD out;
    if (!hasBody(body)) return out;
    const b3WorldTransform t = b3Body_GetTransform(impl_->bodies[body].id);
    out.p[0] = t.p.x; out.p[1] = t.p.y; out.p[2] = t.p.z;
    out.q[0] = t.q.v.x; out.q[1] = t.q.v.y; out.q[2] = t.q.v.z; out.q[3] = t.q.s;
    return out;
}

void World::setPose(std::uint32_t body, const Pose& pose) {
    if (!hasBody(body)) return;
    b3Body_SetTransform(impl_->bodies[body].id, b3Pos{pose.p[0], pose.p[1], pose.p[2]}, quat(pose.q));
}

void World::setPoseD(std::uint32_t body, const PoseD& pose) {
    if (!hasBody(body)) return;
    b3Body_SetTransform(impl_->bodies[body].id, b3Pos{pose.p[0], pose.p[1], pose.p[2]}, quat(pose.q));
}

void World::velocity(std::uint32_t body, float linear[3], float angular[3]) const {
    b3Vec3 v{0, 0, 0}, w{0, 0, 0};
    if (hasBody(body)) {
        v = b3Body_GetLinearVelocity(impl_->bodies[body].id);
        w = b3Body_GetAngularVelocity(impl_->bodies[body].id);
    }
    linear[0] = v.x; linear[1] = v.y; linear[2] = v.z;
    angular[0] = w.x; angular[1] = w.y; angular[2] = w.z;
}

void World::setVelocity(std::uint32_t body, const float linear[3], const float angular[3]) {
    if (!hasBody(body)) return;
    b3Body_SetLinearVelocity(impl_->bodies[body].id, v3(linear));
    b3Body_SetAngularVelocity(impl_->bodies[body].id, v3(angular));
}

void World::applyImpulse(std::uint32_t body, const float impulse[3], const float at[3]) {
    if (!hasBody(body)) return;
    b3Body_ApplyLinearImpulse(impl_->bodies[body].id, v3(impulse), b3Pos{at[0], at[1], at[2]}, true);
}

void World::applyForce(std::uint32_t body, const float force[3], const float at[3]) {
    if (!hasBody(body)) return;
    b3Body_ApplyForce(impl_->bodies[body].id, v3(force), b3Pos{at[0], at[1], at[2]}, true);
}

void World::applyTorque(std::uint32_t body, const float torque[3]) {
    if (!hasBody(body)) return;
    b3Body_ApplyTorque(impl_->bodies[body].id, v3(torque), true);
}

float World::mass(std::uint32_t body) const { return hasBody(body) ? b3Body_GetMass(impl_->bodies[body].id) : 0.0f; }

void World::moveTo(std::uint32_t body, const Pose& pose, float dt) {
    if (!hasBody(body) || !(dt > 0.0f)) return;
    b3WorldTransform t;
    t.p = b3Pos{pose.p[0], pose.p[1], pose.p[2]};
    t.q = quat(pose.q);
    b3Body_SetTargetTransform(impl_->bodies[body].id, t, dt, true);
}

void World::moveToD(std::uint32_t body, const PoseD& pose, float dt) {
    if (!hasBody(body) || !(dt > 0.0f)) return;
    b3WorldTransform t;
    t.p = b3Pos{pose.p[0], pose.p[1], pose.p[2]};
    t.q = quat(pose.q);
    b3Body_SetTargetTransform(impl_->bodies[body].id, t, dt, true);
}

void World::wake(std::uint32_t body) {
    if (hasBody(body)) b3Body_SetAwake(impl_->bodies[body].id, true);
}

void World::setFilter(std::uint32_t body, std::uint32_t layers, std::uint32_t mask) {
    if (!hasBody(body)) return;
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
    info.mass = r.fixed ? 0.0f : b3Body_GetMass(r.id);
    return info;
}

std::uint64_t World::stepCount() const { return impl_->steps; }
float World::lastStepDt() const { return impl_->lastDt; }
std::uint32_t World::structureCount() const { return static_cast<std::uint32_t>(impl_->structures.size()); }

void World::activeContacts(std::vector<ContactState>& out) const {
    out.clear();
    const float invDt = 1.0f / std::max(1e-4f, impl_->lastDt);
    std::vector<std::uint64_t> seenPairs;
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
            if (std::find(seenPairs.begin(), seenPairs.end(), key) != seenPairs.end()) continue;
            seenPairs.push_back(key);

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

namespace {
// A body's structure as a ray hit gives it: -1 for a body of none.
std::int32_t structureIdOf(std::uint32_t s) { return s == kWorld ? -1 : static_cast<std::int32_t>(s); }
}  // namespace

RayHit World::raycast(const float origin[3], const float dir[3], float maxDistance, std::uint32_t mask) const {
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
    const double len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(len > 1e-12) || !(maxDistance > 0.0)) return out;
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
        // (A member held has a body the cast above met at the same face: the cell is the
        // better answer, so it is taken within a millimetre of what was.)
        const RayHit h = s->raycast(o, d, static_cast<float>(best.distance) + 1e-3f);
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

}  // namespace

std::vector<MoverPlane> World::collideCapsule(const float position[3], const Capsule& c, std::uint32_t mask) const {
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

void World::fixedTriangles(std::uint32_t mask, std::vector<float>& xyz, std::vector<std::uint32_t>& indices) const {
    std::vector<b3ShapeId> shapes;
    for (const BodyRec& r : impl_->bodies) {
        if (!r.alive || !r.fixed || !(r.layers & mask)) continue;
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
        if (!r.alive || !r.fixed || !(r.layers & mask)) continue;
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
    c.stepMs = impl_->stepMs;
    c.beforeMs = impl_->beforeMs;
    c.solveMs = impl_->solveMs;
    c.afterMs = impl_->afterMs;
    return c;
}

}  // namespace bro::dynamics
