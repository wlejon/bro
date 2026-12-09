#pragma once

// A world of solid boxes joined by joints that bend, stay bent and break: what a building is
// made of, struck hard. Its own solver (XPBD, small steps), not Box3D's.
//
// A body is a box. A joint welds two bodies at a point: it holds them as they were up to its
// strength (a force) and its stiffness against turning (a torque); loaded past either it gives,
// and what it gave stays (its rest moves), so a struck building is left bent where it was hit;
// once it has given `give` metres or turned `bend` radians it breaks. A body is asleep until
// something comes at it (a body moving into it, a joint to it giving, or what it is joined to
// moving fast): asleep, it holds still and is held as fixed by what touches it, which is what
// keeps a standing building standing at no cost. Bodies that are no longer joined to the
// ground, through joints, wake and fall. Body 0 is the ground: fixed, a plane at `groundY`
// with patches of heights laid over it (addGround), that every body collides with, and what a
// building's lowest bodies are joined to. The awake
// bodies are solved in islands (those joined or touching), the islands at once on `workers`
// threads.

#include "dynamics/world.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::dynamics {

struct SolidDesc {
    float gravity[3] = {0.0f, -9.81f, 0.0f};
    float groundY = 0.0f;
    bool hasGround = true;
    int substeps = 12;
    int workers = 0;              // threads islands are solved on; 0: as many as suit the machine
};

struct SolidBoxDesc {
    float p[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};
    float half[3] = {0.5f, 0.5f, 0.5f};
    float mass = 1.0f;            // 0: fixed
    float v[3] = {0, 0, 0};
    float w[3] = {0, 0, 0};
    float friction = 0.6f;
    bool asleep = false;
    std::string material;
};

struct SolidContactEvent {
    std::uint32_t a = 0, b = 0;
    float point[3] = {0, 0, 0};
    float normal[3] = {0, 0, 0};
    float approachSpeed = 0.0f;
    float normalForce = 0.0f;
    float slideSpeed = 0.0f;
};

struct SolidBreakEvent {
    std::uint32_t a = 0, b = 0;
    float point[3] = {0, 0, 0};
    float energy = 0.0f;
    float force = 0.0f;
};

// A joint's axis runs from a's centre through the joint, along whichever of a's own axes is
// nearest (the face of a the joint is on): along it, the two are pushed together
// (compression) or pulled apart (tension); across it, sheared. Each has its own strength, so a
// column carries its storeys and still shears off when struck from the side.
struct SolidJointDesc {
    std::uint32_t a = 0, b = 0;
    float at[3] = {0, 0, 0};      // where, in the world, the two are joined
    float compression = 1e30f;    // N it holds, pushed together, before it gives
    float tension = 1e30f;        // N, pulled apart
    float shear = 1e30f;          // N, sheared across its axis
    float torque = 1e30f;         // N m it holds against turning before it gives
    float give = 0.5f;            // m it gives before it breaks
    float bend = 0.5f;            // rad it turns before it breaks
};

struct SolidJointState {
    bool broken = false;
    float slip = 0;    // m it has given
    float turn = 0;    // rad it has turned
    float force = 0;   // N it carried in the last step's last substep
    float moment = 0;  // N m
};

struct SolidCounts {
    int bodies = 0, awake = 0, joints = 0, broken = 0, contacts = 0;
    int islands = 0, largest = 0, workers = 0;  // the last step's islands, the most bodies in one, threads
    // The last step: all of it, finding the contacts, the islands, solving them, and what
    // follows (what broke, what wakes and sleeps).
    double stepMs = 0, collideMs = 0, islandsMs = 0, solveMs = 0, afterMs = 0;
};

// A patch of ground heights: `heights` (nx * nz, row by row along x) every `cell` m from
// (x0, z0). Where there are none, the ground is the plane at groundY.
struct SolidGroundDesc {
    float x0 = 0, z0 = 0, cell = 1;
    int nx = 0, nz = 0;
    const float* heights = nullptr;
};

struct SolidEvents;

class Solid {
public:
    explicit Solid(const SolidDesc& desc);
    ~Solid();
    Solid(const Solid&) = delete;
    Solid& operator=(const Solid&) = delete;

    static constexpr std::uint32_t kGround = 0;

    std::uint32_t addBox(const SolidBoxDesc& d);
    std::uint32_t addJoint(const SolidJointDesc& d);
    // Lays a patch of ground (over any laid before where they overlap).
    void addGround(const SolidGroundDesc& d);
    // The ground's height at (x, z), and its normal.
    float groundAt(float x, float z, float n[3]) const;
    std::size_t bodyCount() const;
    std::size_t jointCount() const;

    void step(float dt);

    // p[3] q[4] of bodies [first, first + count), 7 floats a body, into out.
    void poses(float* out, std::uint32_t first, std::uint32_t count) const;
    // The bodies awake now.
    const std::vector<std::uint32_t>& awakeBodies() const;
    void pose(std::uint32_t body, float p[3], float q[4]) const;
    void velocity(std::uint32_t body, float v[3], float w[3]) const;
    void setVelocity(std::uint32_t body, const float v[3], const float w[3]);
    bool awake(std::uint32_t body) const;
    void wake(std::uint32_t body);
    SolidJointState joint(std::uint32_t joint) const;
    // The joints the last step broke.
    const std::vector<std::uint32_t>& broken() const;
    const std::vector<SolidContactEvent>& contactEvents() const;
    const std::vector<SolidBreakEvent>& breakEvents() const;
    void setBodyMaterial(std::uint32_t body, std::string material);
    const std::string& bodyMaterial(std::uint32_t body) const;
    BodyShapeInfo bodyShapeInfo(std::uint32_t body) const;
    std::uint64_t stepCount() const;
    // The sum of every step's dt.
    double simTime() const;
    // Keep every step's contact and break events, each with the simTime() its step ended at,
    // until takeEvents (dynamics/event_tap.h). Off until turned on; off drops what is kept.
    void setEventTap(bool on);
    void takeEvents(SolidEvents& out);
    SolidCounts counts() const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace bro::dynamics
