#pragma once

#include "dynamics/world.h"

#include <cstdint>
#include <memory>

namespace bro::dynamics {

// 6-DOF state of a reference frame relative to its parent (or inertial root) in f64.
struct FrameStateD {
    double p[3] = {0.0, 0.0, 0.0};           // position in parent space (m)
    double q[4] = {0.0, 0.0, 0.0, 1.0};      // unit quaternion [x, y, z, w] (local -> parent)
    double v[3] = {0.0, 0.0, 0.0};           // linear velocity in parent space (m/s)
    double w[3] = {0.0, 0.0, 0.0};           // angular velocity in parent space (rad/s)
    double a[3] = {0.0, 0.0, 0.0};           // linear acceleration in parent space (m/s^2)
    double alpha[3] = {0.0, 0.0, 0.0};       // angular acceleration in parent space (rad/s^2)
    double extGravity[3] = {0.0, 0.0, 0.0};  // ambient parent gravity at p (proper acc = a - extGravity)
};

// Non-inertial coupling knobs for a World attached to a moving ReferenceFrame.
struct FrameCoupling {
    float linearScale = 1.0f;         // 0 = full inertial dampers, 1 = Newtonian
    float angularScale = 1.0f;        // scales Euler + centrifugal terms
    float coriolisScale = 1.0f;       // scales -2 * omega x v_local
    float maxLinearAcc = 40.0f;       // m/s^2 clamp on fictitious linear accel
    float maxAngularAcc = 20.0f;      // rad/s^2 clamp on Euler angular accel
    float maxCentrifugalAcc = 40.0f;  // m/s^2 clamp on centrifugal accel
    float wakeAccThreshold = 0.25f;   // m/s^2 non-steady jolt required to wake sleeping bodies
};

enum class GravityZoneKind : std::uint8_t {
    Directional = 0,  // constant local gravity[3] (decks, hangars)
    Radial = 1,       // -surfaceGravity * (surfaceRadius / max(r, innerRadius))^2 * rHat
    Spin = 2,         // centrifugal -omega x (omega x r_perp) around (center, unit(gravity))
    Zero = 3,         // explicit zero-G volume overriding ambient / lower-priority zones
};

enum class GravityZoneBounds : std::uint8_t {
    Infinite = 0,
    Box = 1,       // OBB: center[3], rotation[4], half[3]
    Sphere = 2,    // center[3], outerRadius
    Cylinder = 3,  // center[3], rotation[4] (local Y = cylinder axis), outerRadius, halfHeight
};

struct GravityZoneDesc {
    GravityZoneKind kind = GravityZoneKind::Directional;
    GravityZoneBounds bounds = GravityZoneBounds::Box;
    double center[3] = {0.0, 0.0, 0.0};
    float rotation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float half[3] = {10.0f, 10.0f, 10.0f};
    double outerRadius = 100.0;
    double innerRadius = 1.0;
    float halfHeight = 10.0f;
    float falloff = 0.0f;
    float gravity[3] = {0.0f, -9.81f, 0.0f};
    double surfaceGravity = 9.81;
    double surfaceRadius = 1000.0;
    float omega = 0.0f;
    int priority = 0;
    float inertialScale = -1.0f;  // >= 0 overrides World FrameCoupling::linearScale inside zone
};

// Hierarchical 6-DOF reference frame in double precision (e.g. Planet -> Carrier -> Centrifuge).
class ReferenceFrame {
public:
    ReferenceFrame() = default;

    bool setParent(std::shared_ptr<ReferenceFrame> parent);
    std::shared_ptr<ReferenceFrame> parent() const { return parent_; }

    const FrameStateD& state() const noexcept { return state_; }
    void setState(const FrameStateD& s) noexcept;
    void advanceState(const FrameStateD& next, double dt, bool deriveAcc = true) noexcept;

    // Composed state in the inertial root frame, accumulated in f64.
    FrameStateD rootState() const noexcept;

    void localToParentPoint(const double local[3], double outParent[3]) const noexcept;
    void parentToLocalPoint(const double parent[3], double outLocal[3]) const noexcept;
    void localToRootPoint(const double local[3], double outRoot[3]) const noexcept;
    void rootToLocalPoint(const double root[3], double outLocal[3]) const noexcept;

    void localToParentVector(const double local[3], double outParent[3]) const noexcept;
    void parentToLocalVector(const double parent[3], double outLocal[3]) const noexcept;
    void localToRootVector(const double local[3], double outRoot[3]) const noexcept;
    void rootToLocalVector(const double root[3], double outLocal[3]) const noexcept;

    PoseD localToParentPose(const PoseD& local) const noexcept;
    PoseD parentToLocalPose(const PoseD& parent) const noexcept;
    PoseD localToRootPose(const PoseD& local) const noexcept;
    PoseD rootToLocalPose(const PoseD& root) const noexcept;

    void localToParentVelocity(const double localPos[3], const float localLin[3], const float localAng[3],
                               float outLin[3], float outAng[3]) const noexcept;
    void parentToLocalVelocity(const double parentPos[3], const float parentLin[3], const float parentAng[3],
                               float outLin[3], float outAng[3]) const noexcept;
    void localToRootVelocity(const double localPos[3], const float localLin[3], const float localAng[3],
                             float outLin[3], float outAng[3]) const noexcept;
    void rootToLocalVelocity(const double rootPos[3], const float rootLin[3], const float rootAng[3],
                             float outLin[3], float outAng[3]) const noexcept;

    static PoseD transformPose(const ReferenceFrame* from, const ReferenceFrame* to, const PoseD& pose) noexcept;
    static void transformVelocity(const ReferenceFrame* from, const ReferenceFrame* to,
                                  const double posInFrom[3], const float linInFrom[3], const float angInFrom[3],
                                  float outLin[3], float outAng[3]) noexcept;
    static void transformRay(const ReferenceFrame* from, const ReferenceFrame* to,
                             const double originInFrom[3], const double dirInFrom[3],
                             double outOrigin[3], double outDir[3]) noexcept;

private:
    std::shared_ptr<ReferenceFrame> parent_;
    FrameStateD state_;
};

}  // namespace bro::dynamics
