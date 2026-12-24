#pragma once

#include "bronze_host/host_numeric.h"
#include "dynamics/frame.h"
#include "dynamics/structure.h"
#include "dynamics/thin.h"
#include "dynamics/world.h"
#include "embed/embed_bind.h"

#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <vector>

namespace bro::bronze_host {

namespace dynamics_detail {

inline std::uint32_t rawId(int32_t v) noexcept {
    return v < 0 ? bro::dynamics::kWorld : static_cast<std::uint32_t>(v);
}

inline int32_t namedId(std::uint32_t id) noexcept {
    return id == bro::dynamics::kWorld ? -1 : static_cast<int32_t>(id);
}

// The world named `id` on this thread, its step in flight (World::stepAsync) waited for:
// every use of a world from script goes through here, so none races its step.
bro::dynamics::World* worldOf(int32_t id) noexcept;
// The same without waiting: only for asking whether it is stepping.
bro::dynamics::World* worldInFlightOf(int32_t id) noexcept;
bro::dynamics::Structure* structureOf(int32_t worldId, int32_t structureId) noexcept;
bro::dynamics::World* worldOfValue(bronze::embed::Value v) noexcept;
bro::dynamics::Structure* structureOfValue(bronze::embed::Value v) noexcept;
std::shared_ptr<bro::dynamics::ReferenceFrame> frameOfValue(bronze::embed::Value v) noexcept;

// Kernel fields (native_dynamics_field_sources.cpp). A field's `kernel` and
// `args` are kept with its sampler so the field follows bro.kernel.reload():
// a world's use from script (worldOf) makes again the samplers whose module
// was reloaded, and rebuilds the field's patches.
struct KernelFieldSource;
struct KernelField {
    std::shared_ptr<const bro::dynamics::FieldSampler> sampler;
    std::shared_ptr<KernelFieldSource> source;
};
// The sampler of `kernel` bound with `args` (an array, or undefined) for a
// field of `domain`; throws (naming `what`) for a kernel that cannot be one.
KernelField makeKernelField(bronze::embed::Value kernel, bronze::embed::Value args, const char* what,
                            bro::dynamics::FieldDomain domain);
void rememberKernelField(int32_t worldId, std::uint32_t body, std::shared_ptr<KernelFieldSource> source);
// A kernel field's sampler made again from its kernel and arguments (their
// bytes copied now); null for a body that is no kernel field. Throws a
// TypeError when it cannot be made.
std::shared_ptr<const bro::dynamics::FieldSampler> recopyKernelField(int32_t worldId, std::uint32_t body,
                                                                     const char* what);
// The domain of the field `body` remembered (Plane when none is).
bro::dynamics::FieldDomain kernelFieldDomain(int32_t worldId, std::uint32_t body) noexcept;
void followKernelFields(int32_t worldId, bro::dynamics::World& w) noexcept;
void forgetKernelField(int32_t worldId, std::uint32_t body) noexcept;
void forgetKernelFields(int32_t worldId) noexcept;
void releaseKernelFields() noexcept;

// VoxelWorldNode per-region static trimesh colliders (native_dynamics_voxels.cpp).
void forgetVoxelColliders(int32_t worldId) noexcept;
void releaseVoxelColliders() noexcept;

bronze::embed::Value makeF32Array(const std::vector<float>& v);
bronze::embed::Value makeI32Array(const std::vector<int32_t>& v);
std::vector<float> readF32List(bronze::embed::Value v, const char* what);
std::vector<int32_t> readI32List(bronze::embed::Value v, const char* what);
double readNumProp(bronze::embed::Value obj, const char* key, double fallback);
int32_t readIntProp(bronze::embed::Value obj, const char* key, int32_t fallback);
bool readVec3(bronze::embed::Value v, float out[3]);
bool readVec3d(bronze::embed::Value v, double out[3]);
bool readQuat(bronze::embed::Value v, float out[4]);
uint32_t parseLayers(bronze::embed::Value obj);
uint32_t parseMask(bronze::embed::Value obj);
int32_t parseFlags(bronze::embed::Value obj);

struct HostDynamicsStructure {
    int32_t worldId = -1;
    int32_t structureId = -1;
    bronze::embed::Persistent* cachedCells = nullptr;
    // The cells writeMoved last wrote (their previous pose is caught up at the next call).
    std::vector<uint32_t> written;
    // Per cell, the call that last caught its previous pose up (so a cell written last time
    // and moved now is caught up once).
    std::vector<uint32_t> keptAt;
    uint32_t calls = 0;

    HostDynamicsStructure() = default;
    HostDynamicsStructure(int32_t w, int32_t s) : worldId(w), structureId(s) {}
    ~HostDynamicsStructure() { delete cachedCells; }

    void destroy() noexcept;
    double idGet() const noexcept { return structureId; }
    bronze::embed::Value cellsGet();
    bronze::embed::Value state();
    bronze::embed::Value moved();
    bronze::embed::Value writeMoved(bronze::embed::Value rows, bronze::embed::Value layout);
    bronze::embed::Value crushed();
    bronze::embed::Value bared();
    bronze::embed::Value raycast(bronze::embed::Value origin, bronze::embed::Value direction,
                                 std::optional<double> maxDistance);
    double press(bronze::embed::Value point, bronze::embed::Value force, std::optional<double> dt);
    double strike(bronze::embed::Value point, bronze::embed::Value velocity, double mass, std::optional<double> size,
                  std::optional<double> widest);
    bronze::embed::Value pieces();
    bronze::embed::Value pieceCells(int32_t body);
    bronze::embed::Value dents(std::optional<double> from);
    bool open(int32_t member, bronze::embed::Value center, bronze::embed::Value half);
    bronze::embed::Value openings(std::optional<double> from);
    void drop(int32_t body) noexcept;
    bronze::embed::Value countsGet();
};

// A rope or a sheet of cloth (native_dynamics_thin.cpp).
struct HostDynamicsThin {
    int32_t worldId = -1;
    int32_t thinId = -1;

    HostDynamicsThin() = default;
    HostDynamicsThin(int32_t w, int32_t t) : worldId(w), thinId(t) {}

    bro::dynamics::Thin* get() const noexcept;
    void destroy() noexcept;
    double idGet() const noexcept { return thinId; }
    double countGet() noexcept;
    bronze::embed::Value positions(std::optional<bronze::embed::Value> out);
    bronze::embed::Value velocities(std::optional<bronze::embed::Value> out);
    void place(bronze::embed::Value positions, std::optional<bronze::embed::Value> velocities);
    void hold(int32_t point, std::optional<bronze::embed::Value> where);
    void lead(bronze::embed::Value positions);
    void letGo(int32_t point) noexcept;
    void setWind(bronze::embed::Value wind);
    bronze::embed::Value pulls(std::optional<bronze::embed::Value> out);
    bool cut(int32_t edge) noexcept;
    void haul(double speed);
    [[nodiscard]] double lengthGet() const noexcept;
    bronze::embed::Value triangles();
    bronze::embed::Value sources();
    double tornGet() const noexcept;
};

// bro.dynamics.planStructure's: a structure being cut on a thread of its own, for
// World.addStructure to adopt.
struct HostStructurePlan {
    std::shared_future<std::shared_ptr<const bro::dynamics::StructurePlan>> plan;
    bronze::embed::Persistent* cachedCells = nullptr;

    ~HostStructurePlan() { delete cachedCells; }

    // The plan, waited for if it is not made yet.
    std::shared_ptr<const bro::dynamics::StructurePlan> get();
    bool readyGet() noexcept;
    bronze::embed::Value cellsGet();
};

std::unique_ptr<HostStructurePlan> planStructureFn(bronze::embed::Value desc,
                                                   std::optional<bronze::embed::Value> options);

struct HostDynamicsWorld {
    int32_t worldId = -1;

    explicit HostDynamicsWorld(std::optional<bronze::embed::Value> options);

    void destroy() noexcept;
    void setGravity(bronze::embed::Value g);
    void setWater(bronze::embed::Value o);
    double waterHeight(double x, double z);
    bronze::embed::Value waterHeights(bronze::embed::Value places);
    double waterIn(int32_t body);
    void setWaterIn(int32_t body, double volume);
    bronze::embed::Value waterMesh(bronze::embed::Value options);
    void setSkin(int32_t body, bronze::embed::Value mesh);
    int32_t addBox(bronze::embed::Value o);
    int32_t addSphere(bronze::embed::Value o);
    int32_t addCapsule(bronze::embed::Value o);
    int32_t addHull(bronze::embed::Value o);
    int32_t addCylinder(bronze::embed::Value o);
    int32_t addMesh(bronze::embed::Value o);
    int32_t addCompound(bronze::embed::Value o);
    int32_t addHeightField(bronze::embed::Value o);
    void removeBody(int32_t body) noexcept;
    bool hasBody(int32_t body) noexcept;
    bronze::embed::Value maxSpeedGet() noexcept { return bronze::embed::undefined(); }
    void maxSpeedSet(double speed) noexcept;
    bronze::embed::Value hitSpeedGet() noexcept { return bronze::embed::undefined(); }
    void hitSpeedSet(double speed) noexcept;
    bronze::embed::Value contactHertzGet() noexcept { return bronze::embed::undefined(); }
    void contactHertzSet(double hertz) noexcept;
    void setWorkers(bronze::embed::Value n) noexcept;
    int32_t addJoint(bronze::embed::Value o);
    void removeJoint(int32_t joint) noexcept;
    bool hasJoint(int32_t joint) noexcept;
    bronze::embed::Value jointLoad(int32_t joint);
    void setJointMotor(int32_t joint, double speed, std::optional<double> maxEffort,
                       std::optional<bool> enabled) noexcept;
    void setJointTarget(int32_t joint, double target, std::optional<double> hertz,
                        std::optional<double> damping, std::optional<double> maxEffort,
                        std::optional<bool> enabled) noexcept;
    void setJointRotation(int32_t joint, bronze::embed::Value rotation, std::optional<double> hertz,
                          std::optional<double> damping, std::optional<double> maxTorque,
                          std::optional<bool> enabled);
    void setJointLimits(int32_t joint, double lower, double upper, std::optional<bool> enabled) noexcept;
    bronze::embed::Value jointState(int32_t joint);
    void step(double dt, double substeps) noexcept;
    void stepAsync(double dt, double substeps) noexcept;
    void join() noexcept;
    bool steppingGet() noexcept;
    bronze::embed::Value pose(int32_t body);
    bronze::embed::Value poseD(int32_t body, std::optional<bronze::embed::Value> out);
    void setPose(int32_t body, bronze::embed::Value poseVal);
    bronze::embed::Value velocity(int32_t body);
    void setVelocity(int32_t body, bronze::embed::Value linear,
                     std::optional<bronze::embed::Value> angular);
    void applyImpulse(int32_t body, bronze::embed::Value impulse, std::optional<bronze::embed::Value> at);
    void applyForce(int32_t body, bronze::embed::Value force, std::optional<bronze::embed::Value> at);
    void applyTorque(int32_t body, bronze::embed::Value torque);
    double mass(int32_t body) noexcept;
    void moveTo(int32_t body, bronze::embed::Value poseVal, std::optional<double> dt);
    void wake(int32_t body) noexcept;
    void setFilter(int32_t body, double layers, double mask) noexcept;
    bronze::embed::Value moved();
    bronze::embed::Value broken();
    bronze::embed::Value touched();
    bronze::embed::Value hits();
    bronze::embed::Value raycast(bronze::embed::Value origin, bronze::embed::Value direction,
                                 std::optional<double> maxDistance, std::optional<int32_t> mask);
    bronze::embed::Value overlaps(int32_t body, std::optional<bronze::embed::Value> pose, std::optional<bronze::embed::Value> options);
    bronze::embed::Value raycastBatch(bronze::embed::Value origins, bronze::embed::Value directions,
                                      bronze::embed::Value maxDistance,
                                      std::optional<bronze::embed::Value> out,
                                      std::optional<int32_t> mask);
    bronze::embed::Value moveCapsule(bronze::embed::Value position, bronze::embed::Value capsule,
                                     bronze::embed::Value translation,
                                     std::optional<bronze::embed::Value> velocity, std::optional<int32_t> mask);
    bronze::embed::Value collideCapsule(bronze::embed::Value position, bronze::embed::Value capsule,
                                        std::optional<int32_t> mask);
    int32_t addKernelField(bronze::embed::Value o);
    void updateKernelField(int32_t body, bronze::embed::Value o);
    // (native_dynamics_field_queries.cpp)
    double sampleField(int32_t body, bronze::embed::Value a, std::optional<bronze::embed::Value> b,
                       std::optional<bronze::embed::Value> opts);
    bronze::embed::Value sampleFieldNormal(int32_t body, bronze::embed::Value at,
                                           std::optional<bronze::embed::Value> stepOrOpts);
    bronze::embed::Value sampleFieldBatch(int32_t body, bronze::embed::Value coords, bronze::embed::Value out,
                                          std::optional<bronze::embed::Value> opts);
    int32_t addInstanceTable(bronze::embed::Value o);
    void updateInstanceTable(int32_t body, bronze::embed::Value o);
    void setInstanceActive(int32_t body, int32_t index, bool active) noexcept;
    int32_t syncInstances(bronze::embed::Value bodies, bronze::embed::Value target,
                          std::optional<bronze::embed::Value> options);
    // Two-way GPU continuum coupling (native_dynamics_colliders.cpp).
    int32_t syncColliders(bronze::embed::Value bodies, bronze::embed::Value target,
                          std::optional<bronze::embed::Value> options);
    int32_t applyImpulsesBatch(bronze::embed::Value source,
                               std::optional<bronze::embed::Value> options);
    // Per-region VoxelWorldNode static trimesh colliders (native_dynamics_voxels.cpp).
    bronze::embed::Value syncVoxelWorld(bronze::embed::Value source,
                                        std::optional<bronze::embed::Value> options);
    int32_t removeVoxelWorld(std::optional<bronze::embed::Value> source);
    // Solid proxy mesh colliders for GaussianSplatNode (native_dynamics_splats.cpp).
    bronze::embed::Value syncGaussianSplat(bronze::embed::Value source,
                                           std::optional<bronze::embed::Value> options);
    int32_t removeGaussianSplat(std::optional<bronze::embed::Value> source);
    // Bidirectional bro.table & TableTimeline time-travel bridges (native_dynamics_table.cpp).
    int32_t syncToTable(bronze::embed::Value tableVal,
                        std::optional<bronze::embed::Value> options);
    int32_t syncFromTable(bronze::embed::Value tableOrSnapVal,
                          std::optional<bronze::embed::Value> options);
    int32_t scrubTimeline(bronze::embed::Value timelineVal, double tick,
                          std::optional<bronze::embed::Value> options);
    bool updateHeightField(int32_t body, bronze::embed::Value o);
    // 360 fps non-blocking snapshot queries & Tier-2/Tier-3 city-scale bridges (native_dynamics_scale.cpp).
    bronze::embed::Value snapshotStatsGet();
    bronze::embed::Value poseSnapshot(int32_t body, std::optional<double> alpha,
                                      std::optional<bronze::embed::Value> out);
    bronze::embed::Value raycastSnapshot(bronze::embed::Value origin, bronze::embed::Value direction,
                                         std::optional<double> maxDistance, std::optional<int32_t> mask);
    bronze::embed::Value raycastBatchSnapshot(bronze::embed::Value origins, bronze::embed::Value directions,
                                              bronze::embed::Value maxDistance,
                                              std::optional<bronze::embed::Value> out,
                                              std::optional<int32_t> mask);
    bronze::embed::Value queryInstanceTable(int32_t body, bronze::embed::Value boundsOrCenter,
                                            std::optional<bronze::embed::Value> radiusOrOut,
                                            std::optional<bronze::embed::Value> out);
    bronze::embed::Value awakeInstanceOverlaps(int32_t body, std::optional<bronze::embed::Value> options);
    bronze::embed::Value harvestDebris(bronze::embed::Value bodies, std::optional<bronze::embed::Value> options);
    void setFrame(bronze::embed::Value frameVal, std::optional<bronze::embed::Value> couplingVal);
    int32_t addGravityZone(bronze::embed::Value o);
    void updateGravityZone(int32_t zone, bronze::embed::Value o);
    void removeGravityZone(int32_t zone) noexcept;
    bronze::embed::Value sampleGravity(bronze::embed::Value point);
    int32_t transferBody(int32_t body, bronze::embed::Value targetWorld,
                         std::optional<bronze::embed::Value> options);
    bronze::embed::Value countsGet();
    std::unique_ptr<HostDynamicsStructure> addStructure(bronze::embed::Value o);
    std::unique_ptr<HostDynamicsThin> addThin(bronze::embed::Value o);
    bronze::embed::Value cordTubes(std::optional<bronze::embed::Value> cords);
    bronze::embed::Value thinRateGet() noexcept { return bronze::embed::undefined(); }
    void thinRateSet(double hertz) noexcept;
    // (native_dynamics_contacts.cpp)
    bronze::embed::Value warnings();
    bronze::embed::Value contacts(std::optional<bronze::embed::Value> of);
    bronze::embed::Value showContacts(bronze::embed::Value scene, std::optional<bronze::embed::Value> options);
    std::shared_ptr<bronze::embed::Persistent> shown, shownIn;   // the node, and the scene it is in
};

// HostClass stores per-realm slots internally in a thread_local table while
// rtRegisterHostBrand is process-wide, so HostClass instances must have static
// (not thread_local) storage duration across main thread and Workers.
inline bronze::embed::HostClass g_dynamicsWorldClass;
inline bronze::embed::HostClass g_dynamicsStructureClass;
inline bronze::embed::HostClass g_dynamicsThinClass;
inline bronze::embed::HostClass g_dynamicsPlanClass;
inline bronze::embed::HostClass g_dynamicsFrameClass;
struct HostDynamicsFrame;

void installDynamicsStructureClass();
void installDynamicsThinClass();
void installStructurePlanClass();
void installFrameClass(bronze::embed::Value dynamics);

}  // namespace dynamics_detail

}  // namespace bro::bronze_host

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostDynamicsWorld,
                            bro::bronze_host::dynamics_detail::g_dynamicsWorldClass,
                            "World");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostDynamicsStructure,
                            bro::bronze_host::dynamics_detail::g_dynamicsStructureClass,
                            "Structure");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostDynamicsThin,
                            bro::bronze_host::dynamics_detail::g_dynamicsThinClass,
                            "Thin");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostStructurePlan,
                            bro::bronze_host::dynamics_detail::g_dynamicsPlanClass,
                            "StructurePlan");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostDynamicsFrame,
                            bro::bronze_host::dynamics_detail::g_dynamicsFrameClass,
                            "Frame");
