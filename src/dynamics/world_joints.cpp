#include "world_internal.h"

#include <limits>

namespace bro::dynamics {

using namespace world_detail;

namespace {

// A revolute joint's spring cap of 0 is no torque at all in Box3D; bro's 0 is no cap.
float revoluteSpringCap(float maxEffort) {
    return maxEffort > 0.0f ? maxEffort : std::numeric_limits<float>::max();
}

}  // namespace

std::uint32_t World::addJoint(const JointDesc& d) {
    const bool wa = d.a == kWorld, wb = d.b == kWorld;
    if ((!wa && !impl_->hasValidBody(d.a)) || (!wb && !impl_->hasValidBody(d.b)) || d.a == d.b) return kWorld;
    const bool anchorAOk = d.hasAnchorD ? finite3d(d.anchorD) : finite3f(d.anchor);
    const bool anchorBOk = d.hasAnchorBD ? finite3d(d.anchorBD) : (!d.hasAnchorB || finite3f(d.anchorB));
    const bool axisBOk = !d.hasAxisB || finite3f(d.axisB);
    if (!anchorAOk || !anchorBOk || !finite3f(d.axis) || !axisBOk ||
        !std::isfinite(d.lower) || !std::isfinite(d.upper) ||
        !std::isfinite(d.motorSpeed) || !std::isfinite(d.maxMotorEffort) ||
        !std::isfinite(d.target) || !std::isfinite(d.hertz) || !std::isfinite(d.damping) ||
        !std::isfinite(d.maxSpringEffort) || !std::isfinite(d.maxSpringPush) ||
        !std::isfinite(d.breakForce) || !std::isfinite(d.breakTorque) ||
        !std::isfinite(d.holdHertz) || !std::isfinite(d.holdDamping)) {
        return kWorld;
    }
    const b3BodyId ida = wa ? impl_->ground : impl_->bodies[d.a].id;
    const b3BodyId idb = wb ? impl_->ground : impl_->bodies[d.b].id;
    // Joint reference orientation depends on Box3D convention:
    //   Revolute (Hinge): rotates about local Z
    //   Prismatic (Slider): slides along local X
    //   Wheel: suspends/steers along frameA local X, spins about frameB local Z
    const b3Vec3 axis = normalizeOr(v3(d.axis), b3Vec3{0, 1, 0});
    b3Quat frame = b3Quat_identity;
    if (d.kind == JointKind::Slider) {
        frame = b3ComputeQuatBetweenUnitVectors(b3Vec3{1, 0, 0}, axis);
    } else if (d.kind == JointKind::Wheel) {
        b3Vec3 spin = d.hasAxisB ? v3(d.axisB) : b3Vec3{1, 0, 0};
        // Orthogonalize spin axis against suspension axis.
        const float proj = spin.x * axis.x + spin.y * axis.y + spin.z * axis.z;
        spin = b3Vec3{spin.x - proj * axis.x, spin.y - proj * axis.y, spin.z - proj * axis.z};
        const float slen = std::sqrt(spin.x * spin.x + spin.y * spin.y + spin.z * spin.z);
        if (slen < 1e-4f) {
            const b3Vec3 alt = std::fabs(axis.x) < 0.8f ? b3Vec3{1, 0, 0} : b3Vec3{0, 0, 1};
            spin = b3Cross(axis, alt);
        }
        const b3Vec3 cz = normalizeOr(spin, b3Vec3{0, 0, 1});
        const b3Vec3 cy = normalizeOr(b3Cross(cz, axis), b3Vec3{0, 1, 0});
        frame = quatFromBasis(axis, cy, cz);
    } else {
        frame = b3ComputeQuatBetweenUnitVectors(b3Vec3{0, 0, 1}, axis);
    }
    const b3Pos atA = d.hasAnchorD ? b3Pos{d.anchorD[0], d.anchorD[1], d.anchorD[2]}
                                   : b3Pos{d.anchor[0], d.anchor[1], d.anchor[2]};
    const b3Pos atB = d.hasAnchorBD ? b3Pos{d.anchorBD[0], d.anchorBD[1], d.anchorBD[2]}
                                    : (d.hasAnchorB ? b3Pos{d.anchorB[0], d.anchorB[1], d.anchorB[2]} : atA);
    b3Transform fa, fb;
    fa.p = b3Body_GetLocalPoint(ida, atA);
    fa.q = b3InvMulQuat(b3Body_GetRotation(ida), frame);
    fb.p = b3Body_GetLocalPoint(idb, atB);
    fb.q = b3InvMulQuat(b3Body_GetRotation(idb), frame);

    std::uint32_t slot;
    if (!impl_->freeJoints.empty()) {
        slot = impl_->freeJoints.back();
        impl_->freeJoints.pop_back();
    } else {
        slot = static_cast<std::uint32_t>(impl_->joints.size());
        impl_->joints.emplace_back();
    }
    const auto base = [&](b3JointDef& j) {
        j.bodyIdA = ida;
        j.bodyIdB = idb;
        j.localFrameA = fa;
        j.localFrameB = fb;
        j.collideConnected = d.collide;
        j.userData = tag(slot);
        if (d.breakForce > 0.0f) j.forceThreshold = d.breakForce;
        if (d.breakTorque > 0.0f) j.torqueThreshold = d.breakTorque;
        // (Box3D lowers this to a quarter of the substep rate.)
        if (d.holdHertz > 0.0f) j.constraintHertz = d.holdHertz;
        if (d.holdDamping >= 0.0f) j.constraintDampingRatio = d.holdDamping;
    };
    b3JointId id = b3_nullJointId;
    switch (d.kind) {
        case JointKind::Weld: {
            b3WeldJointDef jd = b3DefaultWeldJointDef();
            base(jd.base);
            id = b3CreateWeldJoint(impl_->world, &jd);
            break;
        }
        case JointKind::Hinge: {
            b3RevoluteJointDef jd = b3DefaultRevoluteJointDef();
            base(jd.base);
            jd.enableLimit = d.enableLimit;
            jd.lowerAngle = std::min(d.lower, d.upper);
            jd.upperAngle = std::max(d.lower, d.upper);
            jd.enableMotor = d.enableMotor;
            jd.motorSpeed = d.motorSpeed;
            jd.maxMotorTorque = std::max(0.0f, d.maxMotorEffort);
            jd.enableSpring = d.enableSpring;
            jd.targetAngle = d.target;
            jd.hertz = std::max(0.0f, d.hertz);
            jd.dampingRatio = std::max(0.0f, d.damping);
            jd.maxSpringTorque = revoluteSpringCap(d.maxSpringEffort);
            id = b3CreateRevoluteJoint(impl_->world, &jd);
            break;
        }
        case JointKind::Ball: {
            b3SphericalJointDef jd = b3DefaultSphericalJointDef();
            base(jd.base);
            if (d.enableLimit) {
                jd.enableConeLimit = true;
                jd.coneAngle = std::clamp(d.upper, 0.0f, 3.10f);
            }
            jd.enableMotor = d.enableMotor;
            jd.motorVelocity = b3Vec3{0, 0, d.motorSpeed};
            jd.maxMotorTorque = std::max(0.0f, d.maxMotorEffort);
            jd.enableSpring = d.enableSpring;
            jd.hertz = std::max(0.0f, d.hertz);
            jd.dampingRatio = std::max(0.0f, d.damping);
            id = b3CreateSphericalJoint(impl_->world, &jd);
            break;
        }
        case JointKind::Slider: {
            b3PrismaticJointDef jd = b3DefaultPrismaticJointDef();
            base(jd.base);
            jd.enableLimit = d.enableLimit;
            jd.lowerTranslation = std::min(d.lower, d.upper);
            jd.upperTranslation = std::max(d.lower, d.upper);
            jd.enableMotor = d.enableMotor;
            jd.motorSpeed = d.motorSpeed;
            jd.maxMotorForce = std::max(0.0f, d.maxMotorEffort);
            jd.enableSpring = d.enableSpring;
            jd.targetTranslation = d.target;
            jd.hertz = std::max(0.0f, d.hertz);
            jd.dampingRatio = std::max(0.0f, d.damping);
            jd.maxSpringForce = std::max(0.0f, d.maxSpringEffort);
            id = b3CreatePrismaticJoint(impl_->world, &jd);
            break;
        }
        case JointKind::Wheel: {
            b3WheelJointDef jd = b3DefaultWheelJointDef();
            base(jd.base);
            jd.enableSuspensionSpring = d.enableSpring || !(d.hertz == 0.0f && d.enableLimit);
            jd.suspensionHertz = d.hertz > 0.0f ? d.hertz : 6.0f;
            jd.suspensionDampingRatio = d.damping > 0.0f ? d.damping : 0.8f;
            jd.enableSuspensionLimit = d.enableLimit;
            jd.lowerSuspensionLimit = std::min(d.lower, d.upper);
            jd.upperSuspensionLimit = std::max(d.lower, d.upper);
            jd.enableSpinMotor = d.enableMotor;
            jd.spinSpeed = d.motorSpeed;
            jd.maxSpinTorque = std::max(0.0f, d.maxMotorEffort);
            jd.enableSteering = false;
            id = b3CreateWheelJoint(impl_->world, &jd);
            break;
        }
        case JointKind::Distance: {
            b3DistanceJointDef jd = b3DefaultDistanceJointDef();
            base(jd.base);
            const float dx = static_cast<float>(atB.x - atA.x);
            const float dy = static_cast<float>(atB.y - atA.y);
            const float dz = static_cast<float>(atB.z - atA.z);
            const float initialLen = std::sqrt(dx * dx + dy * dy + dz * dz);
            jd.length = std::max(0.01f, d.target > 0.0f ? d.target : initialLen);
            jd.enableLimit = d.enableLimit;
            jd.minLength = std::max(0.01f, std::min(d.lower, d.upper));
            jd.maxLength = std::max(jd.minLength, std::max(d.lower, d.upper));
            jd.enableSpring = d.enableSpring;
            jd.hertz = std::max(0.0f, d.hertz);
            jd.dampingRatio = std::max(0.0f, d.damping);
            // Box3D's lower bound is the most tension the spring holds, its upper the most
            // compression: a rope pulls and never pushes (maxSpringPush 0).
            if (d.maxSpringEffort > 0.0f) {
                jd.lowerSpringForce = -d.maxSpringEffort;
                jd.upperSpringForce = d.maxSpringEffort;
            }
            if (d.maxSpringPush >= 0.0f) jd.upperSpringForce = d.maxSpringPush;
            jd.enableMotor = d.enableMotor;
            jd.motorSpeed = d.motorSpeed;
            jd.maxMotorForce = std::max(0.0f, d.maxMotorEffort);
            id = b3CreateDistanceJoint(impl_->world, &jd);
            break;
        }
        case JointKind::Filter: {
            b3FilterJointDef jd = b3DefaultFilterJointDef();
            base(jd.base);
            id = b3CreateFilterJoint(impl_->world, &jd);
            break;
        }
    }
    if (!b3Joint_IsValid(id)) {
        impl_->freeJoints.push_back(slot);
        return kWorld;
    }
    JointRec& r = impl_->joints[slot];
    r.id = id;
    r.kind = d.kind;
    r.a = d.a;
    r.b = d.b;
    r.alive = true;
    if (!wa) impl_->bodies[d.a].joints.push_back(slot);
    if (!wb) impl_->bodies[d.b].joints.push_back(slot);
    impl_->jointCount++;
    return slot;
}

bool World::hasJoint(std::uint32_t joint) const { return joint < impl_->joints.size() && impl_->joints[joint].alive; }

void World::removeJoint(std::uint32_t joint) {
    if (hasJoint(joint)) impl_->dropJoint(joint, true);
}

void World::jointLoad(std::uint32_t joint, float force[3], float torque[3]) const {
    b3Vec3 f{0, 0, 0}, t{0, 0, 0};
    if (hasJoint(joint)) {
        f = b3Joint_GetConstraintForce(impl_->joints[joint].id);
        t = b3Joint_GetConstraintTorque(impl_->joints[joint].id);
    }
    force[0] = f.x; force[1] = f.y; force[2] = f.z;
    torque[0] = t.x; torque[1] = t.y; torque[2] = t.z;
}

void World::setJointMotor(std::uint32_t joint, float speed, float maxEffort, bool enabled) {
    if (!hasJoint(joint) || !std::isfinite(speed) || !std::isfinite(maxEffort)) return;
    const JointRec& r = impl_->joints[joint];
    const float effort = std::max(0.0f, maxEffort);
    bool changed = false;
    switch (r.kind) {
        case JointKind::Hinge:
            changed = b3RevoluteJoint_IsMotorEnabled(r.id) != enabled ||
                      b3RevoluteJoint_GetMotorSpeed(r.id) != speed ||
                      b3RevoluteJoint_GetMaxMotorTorque(r.id) != effort;
            b3RevoluteJoint_EnableMotor(r.id, enabled);
            b3RevoluteJoint_SetMotorSpeed(r.id, speed);
            b3RevoluteJoint_SetMaxMotorTorque(r.id, effort);
            break;
        case JointKind::Slider:
            changed = b3PrismaticJoint_IsMotorEnabled(r.id) != enabled ||
                      b3PrismaticJoint_GetMotorSpeed(r.id) != speed ||
                      b3PrismaticJoint_GetMaxMotorForce(r.id) != effort;
            b3PrismaticJoint_EnableMotor(r.id, enabled);
            b3PrismaticJoint_SetMotorSpeed(r.id, speed);
            b3PrismaticJoint_SetMaxMotorForce(r.id, effort);
            break;
        case JointKind::Wheel:
            changed = b3WheelJoint_IsSpinMotorEnabled(r.id) != enabled ||
                      b3WheelJoint_GetSpinMotorSpeed(r.id) != speed ||
                      b3WheelJoint_GetMaxSpinTorque(r.id) != effort;
            b3WheelJoint_EnableSpinMotor(r.id, enabled);
            b3WheelJoint_SetSpinMotorSpeed(r.id, speed);
            b3WheelJoint_SetMaxSpinTorque(r.id, effort);
            break;
        case JointKind::Distance:
            changed = b3DistanceJoint_IsMotorEnabled(r.id) != enabled ||
                      b3DistanceJoint_GetMotorSpeed(r.id) != speed ||
                      b3DistanceJoint_GetMaxMotorForce(r.id) != effort;
            b3DistanceJoint_EnableMotor(r.id, enabled);
            b3DistanceJoint_SetMotorSpeed(r.id, speed);
            b3DistanceJoint_SetMaxMotorForce(r.id, effort);
            break;
        default: break;
    }
    if (changed) { wake(r.a); wake(r.b); }
}

void World::setJointTarget(std::uint32_t joint, float target, float hertz, float damping, float maxEffort, bool enabled) {
    if (!hasJoint(joint) || !std::isfinite(target) || !std::isfinite(hertz) ||
        !std::isfinite(damping) || !std::isfinite(maxEffort)) {
        return;
    }
    const JointRec& r = impl_->joints[joint];
    const float hz = std::max(0.0f, hertz);
    const float dr = std::max(0.0f, damping);
    const float eff = std::max(0.0f, maxEffort);
    bool changed = false;
    switch (r.kind) {
        case JointKind::Hinge: {
            const float tgt = std::clamp(target, -3.14159f, 3.14159f);
            const float cap = revoluteSpringCap(maxEffort);
            changed = b3RevoluteJoint_IsSpringEnabled(r.id) != enabled ||
                      b3RevoluteJoint_GetTargetAngle(r.id) != tgt ||
                      b3RevoluteJoint_GetSpringHertz(r.id) != hz ||
                      b3RevoluteJoint_GetSpringDampingRatio(r.id) != dr ||
                      b3RevoluteJoint_GetMaxSpringTorque(r.id) != cap;
            b3RevoluteJoint_EnableSpring(r.id, enabled);
            b3RevoluteJoint_SetTargetAngle(r.id, tgt);
            b3RevoluteJoint_SetSpringHertz(r.id, hz);
            b3RevoluteJoint_SetSpringDampingRatio(r.id, dr);
            b3RevoluteJoint_SetMaxSpringTorque(r.id, cap);
            break;
        }
        case JointKind::Slider:
            changed = b3PrismaticJoint_IsSpringEnabled(r.id) != enabled ||
                      b3PrismaticJoint_GetTargetTranslation(r.id) != target ||
                      b3PrismaticJoint_GetSpringHertz(r.id) != hz ||
                      b3PrismaticJoint_GetSpringDampingRatio(r.id) != dr ||
                      b3PrismaticJoint_GetMaxSpringForce(r.id) != eff;
            b3PrismaticJoint_EnableSpring(r.id, enabled);
            b3PrismaticJoint_SetTargetTranslation(r.id, target);
            b3PrismaticJoint_SetSpringHertz(r.id, hz);
            b3PrismaticJoint_SetSpringDampingRatio(r.id, dr);
            b3PrismaticJoint_SetMaxSpringForce(r.id, eff);
            break;
        case JointKind::Wheel: {
            const float shz = hz > 0.0f ? hz : 8.0f;
            changed = b3WheelJoint_IsSteeringEnabled(r.id) != enabled ||
                      b3WheelJoint_GetTargetSteeringAngle(r.id) != target ||
                      b3WheelJoint_GetSteeringHertz(r.id) != shz ||
                      b3WheelJoint_GetSteeringDampingRatio(r.id) != dr;
            b3WheelJoint_EnableSteering(r.id, enabled);
            b3WheelJoint_SetTargetSteeringAngle(r.id, target);
            b3WheelJoint_SetSteeringHertz(r.id, shz);
            b3WheelJoint_SetSteeringDampingRatio(r.id, dr);
            if (eff > 0.0f) b3WheelJoint_SetMaxSteeringTorque(r.id, eff);
            break;
        }
        case JointKind::Distance: {
            const float len = std::max(0.01f, target);
            changed = b3DistanceJoint_IsSpringEnabled(r.id) != enabled ||
                      b3DistanceJoint_GetLength(r.id) != len ||
                      b3DistanceJoint_GetSpringHertz(r.id) != hz ||
                      b3DistanceJoint_GetSpringDampingRatio(r.id) != dr;
            b3DistanceJoint_EnableSpring(r.id, enabled);
            if (b3DistanceJoint_GetLength(r.id) != len) b3DistanceJoint_SetLength(r.id, len);
            b3DistanceJoint_SetSpringHertz(r.id, hz);
            b3DistanceJoint_SetSpringDampingRatio(r.id, dr);
            if (eff > 0.0f) b3DistanceJoint_SetSpringForceRange(r.id, -eff, eff);
            break;
        }
        default: break;
    }
    if (changed) { wake(r.a); wake(r.b); }
}

void World::setJointRotation(std::uint32_t joint, const float rotation[4], float hertz, float damping, float maxTorque, bool enabled) {
    if (!hasJoint(joint) || !finiteQuat4f(rotation) ||
        !std::isfinite(hertz) || !std::isfinite(damping) || !std::isfinite(maxTorque)) {
        return;
    }
    const JointRec& r = impl_->joints[joint];
    if (r.kind != JointKind::Ball) return;
    const b3Quat d = normalizedQuat(rotation);
    // b turned by d in a's frame is the joint frame turned by fa^-1 d fa (the frames matched
    // at the making).
    const b3Quat fa = b3Joint_GetLocalFrameA(r.id).q;
    const b3Quat target = b3MulQuat(b3InvMulQuat(fa, d), fa);
    b3SphericalJoint_EnableSpring(r.id, enabled);
    b3SphericalJoint_SetTargetRotation(r.id, target);
    b3SphericalJoint_SetSpringHertz(r.id, std::max(0.0f, hertz));
    b3SphericalJoint_SetSpringDampingRatio(r.id, std::max(0.0f, damping));
    b3SphericalJoint_SetMaxSpringTorque(r.id, std::max(0.0f, maxTorque));
    wake(r.a);
    wake(r.b);
}

void World::setJointLimits(std::uint32_t joint, float lower, float upper, bool enabled) {
    if (!hasJoint(joint) || !std::isfinite(lower) || !std::isfinite(upper)) return;
    const JointRec& r = impl_->joints[joint];
    const float lo = std::min(lower, upper);
    const float hi = std::max(lower, upper);
    bool changed = false;
    switch (r.kind) {
        case JointKind::Hinge:
            changed = b3RevoluteJoint_IsLimitEnabled(r.id) != enabled ||
                      b3RevoluteJoint_GetLowerLimit(r.id) != lo ||
                      b3RevoluteJoint_GetUpperLimit(r.id) != hi;
            b3RevoluteJoint_EnableLimit(r.id, enabled);
            b3RevoluteJoint_SetLimits(r.id, lo, hi);
            break;
        case JointKind::Slider:
            changed = b3PrismaticJoint_IsLimitEnabled(r.id) != enabled ||
                      b3PrismaticJoint_GetLowerLimit(r.id) != lo ||
                      b3PrismaticJoint_GetUpperLimit(r.id) != hi;
            b3PrismaticJoint_EnableLimit(r.id, enabled);
            b3PrismaticJoint_SetLimits(r.id, lo, hi);
            break;
        case JointKind::Wheel:
            changed = b3WheelJoint_IsSuspensionLimitEnabled(r.id) != enabled ||
                      b3WheelJoint_GetLowerSuspensionLimit(r.id) != lo ||
                      b3WheelJoint_GetUpperSuspensionLimit(r.id) != hi;
            b3WheelJoint_EnableSuspensionLimit(r.id, enabled);
            b3WheelJoint_SetSuspensionLimits(r.id, lo, hi);
            break;
        case JointKind::Distance: {
            const float dlo = std::max(0.01f, lo), dhi = std::max(0.01f, hi);
            changed = b3DistanceJoint_IsLimitEnabled(r.id) != enabled ||
                      b3DistanceJoint_GetMinLength(r.id) != dlo ||
                      b3DistanceJoint_GetMaxLength(r.id) != dhi;
            b3DistanceJoint_EnableLimit(r.id, enabled);
            b3DistanceJoint_SetLengthRange(r.id, dlo, dhi);
            break;
        }
        default: break;
    }
    if (changed) { wake(r.a); wake(r.b); }
}

void World::jointState(std::uint32_t joint, float out[4]) const {
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    if (!hasJoint(joint)) return;
    const JointRec& r = impl_->joints[joint];
    switch (r.kind) {
        case JointKind::Hinge: {
            out[0] = b3RevoluteJoint_GetAngle(r.id);
            const b3BodyId ida = r.a == kWorld ? impl_->ground : impl_->bodies[r.a].id;
            const b3BodyId idb = r.b == kWorld ? impl_->ground : impl_->bodies[r.b].id;
            const b3Quat qa = b3MulQuat(b3Body_GetRotation(ida), b3Joint_GetLocalFrameA(r.id).q);
            const b3Vec3 worldAxis = b3RotateVector(qa, b3Vec3{0, 0, 1});
            const b3Vec3 wRel = b3Sub(b3Body_GetAngularVelocity(idb), b3Body_GetAngularVelocity(ida));
            out[1] = b3Dot(wRel, worldAxis);
            out[2] = b3RevoluteJoint_GetMotorTorque(r.id);
            break;
        }
        case JointKind::Slider:
            out[0] = b3PrismaticJoint_GetTranslation(r.id);
            out[1] = b3PrismaticJoint_GetSpeed(r.id);
            out[2] = b3PrismaticJoint_GetMotorForce(r.id);
            break;
        case JointKind::Wheel:
            out[0] = b3WheelJoint_GetSteeringAngle(r.id);
            out[1] = b3WheelJoint_GetSpinSpeed(r.id);
            out[2] = b3WheelJoint_GetSpinTorque(r.id);
            out[3] = b3WheelJoint_GetSteeringTorque(r.id);
            break;
        case JointKind::Distance:
            out[0] = b3DistanceJoint_GetCurrentLength(r.id);
            out[2] = b3DistanceJoint_GetMotorForce(r.id);
            break;
        default: break;
    }
}

}  // namespace bro::dynamics
