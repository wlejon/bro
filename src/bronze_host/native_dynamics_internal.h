#pragma once

#include "dynamics/structure.h"
#include "dynamics/world.h"
#include "embed/embed_bind.h"

#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <vector>

namespace bro::bronze_host {

namespace dynamics_detail {

inline std::uint32_t rawId(int32_t v) {
    return v < 0 ? bro::dynamics::kWorld : static_cast<std::uint32_t>(v);
}

inline int32_t namedId(std::uint32_t id) {
    return id == bro::dynamics::kWorld ? -1 : static_cast<int32_t>(id);
}

// The world named `id` on this thread, its step in flight (World::stepAsync) waited for:
// every use of a world from script goes through here, so none races its step.
bro::dynamics::World* worldOf(int32_t id);
// The same without waiting: only for asking whether it is stepping.
bro::dynamics::World* worldInFlightOf(int32_t id);
bro::dynamics::Structure* structureOf(int32_t worldId, int32_t structureId);

bronze::embed::Value makeF32Array(const std::vector<float>& v);
bronze::embed::Value makeI32Array(const std::vector<int32_t>& v);
std::vector<float> readF32List(bronze::embed::Value v, const char* what);
std::vector<int32_t> readI32List(bronze::embed::Value v, const char* what);
bool readVec3(bronze::embed::Value v, float out[3]);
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

    HostDynamicsStructure() = default;
    HostDynamicsStructure(int32_t w, int32_t s) : worldId(w), structureId(s) {}
    ~HostDynamicsStructure() { delete cachedCells; }

    void destroy();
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
    void drop(int32_t body);
    bronze::embed::Value countsGet();
};

// bro.dynamics.planStructure's: a structure being cut on a thread of its own, for
// World.addStructure to adopt.
struct HostStructurePlan {
    std::shared_future<std::shared_ptr<const bro::dynamics::StructurePlan>> plan;
    bronze::embed::Persistent* cachedCells = nullptr;

    ~HostStructurePlan() { delete cachedCells; }

    // The plan, waited for if it is not made yet.
    std::shared_ptr<const bro::dynamics::StructurePlan> get();
    bool readyGet();
    bronze::embed::Value cellsGet();
};

std::unique_ptr<HostStructurePlan> planStructureFn(bronze::embed::Value desc,
                                                   std::optional<bronze::embed::Value> options);

struct HostDynamicsWorld {
    int32_t worldId = -1;

    explicit HostDynamicsWorld(std::optional<bronze::embed::Value> options);

    void destroy();
    void setGravity(bronze::embed::Value g);
    int32_t addBox(bronze::embed::Value o);
    int32_t addSphere(bronze::embed::Value o);
    int32_t addCapsule(bronze::embed::Value o);
    int32_t addHull(bronze::embed::Value o);
    int32_t addCylinder(bronze::embed::Value o);
    int32_t addMesh(bronze::embed::Value o);
    int32_t addCompound(bronze::embed::Value o);
    int32_t addHeightField(bronze::embed::Value o);
    void removeBody(int32_t body);
    bool hasBody(int32_t body);
    bronze::embed::Value maxSpeedGet() { return bronze::embed::undefined(); }
    void maxSpeedSet(double speed);
    bronze::embed::Value hitSpeedGet() { return bronze::embed::undefined(); }
    void hitSpeedSet(double speed);
    void setWorkers(int32_t n);
    int32_t addJoint(bronze::embed::Value o);
    void removeJoint(int32_t joint);
    bool hasJoint(int32_t joint);
    bronze::embed::Value jointLoad(int32_t joint);
    void setJointMotor(int32_t joint, double speed, std::optional<double> maxEffort,
                       std::optional<bool> enabled);
    void setJointTarget(int32_t joint, double target, std::optional<double> hertz,
                        std::optional<double> damping, std::optional<double> maxEffort,
                        std::optional<bool> enabled);
    void setJointRotation(int32_t joint, bronze::embed::Value rotation, std::optional<double> hertz,
                          std::optional<double> damping, std::optional<double> maxTorque,
                          std::optional<bool> enabled);
    void setJointLimits(int32_t joint, double lower, double upper, std::optional<bool> enabled);
    bronze::embed::Value jointState(int32_t joint);
    void step(std::optional<double> dt, std::optional<int32_t> substeps);
    void stepAsync(std::optional<double> dt, std::optional<int32_t> substeps);
    void join();
    bool steppingGet();
    bronze::embed::Value pose(int32_t body);
    void setPose(int32_t body, bronze::embed::Value poseVal);
    bronze::embed::Value velocity(int32_t body);
    void setVelocity(int32_t body, bronze::embed::Value linear,
                     std::optional<bronze::embed::Value> angular);
    void applyImpulse(int32_t body, bronze::embed::Value impulse, bronze::embed::Value at);
    void applyForce(int32_t body, bronze::embed::Value force, bronze::embed::Value at);
    void applyTorque(int32_t body, bronze::embed::Value torque);
    double mass(int32_t body);
    void moveTo(int32_t body, bronze::embed::Value poseVal, std::optional<double> dt);
    void wake(int32_t body);
    void setFilter(int32_t body, double layers, double mask);
    bronze::embed::Value moved();
    bronze::embed::Value broken();
    bronze::embed::Value touched();
    bronze::embed::Value hits();
    bronze::embed::Value raycast(bronze::embed::Value origin, bronze::embed::Value direction,
                                 std::optional<double> maxDistance, std::optional<int32_t> mask);
    bronze::embed::Value moveCapsule(bronze::embed::Value position, bronze::embed::Value capsule,
                                     bronze::embed::Value translation,
                                     std::optional<bronze::embed::Value> velocity, std::optional<int32_t> mask);
    bronze::embed::Value collideCapsule(bronze::embed::Value position, bronze::embed::Value capsule,
                                        std::optional<int32_t> mask);
    bronze::embed::Value countsGet();
    std::unique_ptr<HostDynamicsStructure> addStructure(bronze::embed::Value o);
};

inline thread_local bronze::embed::HostClass g_dynamicsWorldClass;
inline thread_local bronze::embed::HostClass g_dynamicsStructureClass;
inline thread_local bronze::embed::HostClass g_dynamicsPlanClass;
inline thread_local bronze::embed::HostClass g_dynamicsSolidClass;
struct HostSolid;

void installDynamicsStructureClass();
void installStructurePlanClass();
// bro.dynamics.Solid and createSolid, on the namespace object.
void installSolidClass(bronze::embed::Value dynamics);

}  // namespace dynamics_detail

}  // namespace bro::bronze_host

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostDynamicsWorld,
                            bro::bronze_host::dynamics_detail::g_dynamicsWorldClass,
                            "World");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostDynamicsStructure,
                            bro::bronze_host::dynamics_detail::g_dynamicsStructureClass,
                            "Structure");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostStructurePlan,
                            bro::bronze_host::dynamics_detail::g_dynamicsPlanClass,
                            "StructurePlan");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::dynamics_detail::HostSolid,
                            bro::bronze_host::dynamics_detail::g_dynamicsSolidClass,
                            "Solid");
