// dynamics::World: rigid bodies, the joints between them and what goes through those joints,
// over Box3D (wlejon/box3d, the fork of Erin Catto's). Box3D's headers stay behind this one.
//
// Bodies and joints are named by small indices that are reused once removed. A joint made with
// a force or torque it can take is broken (removed) by the step in which more went through it,
// and named in broken() until the next step.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::dynamics {

inline constexpr std::uint32_t kWorld = 0xffffffffu;

enum class JointKind : std::uint8_t {
    Weld,      // nothing moves
    Hinge,     // turns about the axis
    Ball,      // turns any way about the anchor
    Slider,    // translates along the axis (prismatic)
    Wheel,     // suspension along axis, spin around axisB (default orthogonal)
    Distance,  // distance rod / cable / spring between anchor and anchorB
    Filter,    // disables collision between a and b while keeping island link
};

struct Pose {
    float p[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};  // x y z w
};

struct PoseD {
    double p[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};  // x y z w
};

enum class BodyShape : std::uint8_t {
    Box = 0,
    Slab = 1,
    Rod = 2,
    Sphere = 3,
    Capsule = 4,
    Mesh = 5,
};

struct BodyShapeInfo {
    BodyShape shape = BodyShape::Box;
    float extentSize = 1.0f;   // characteristic size (metres) for modal scaling
    float mass = 0.0f;         // kg (0 = fixed)
};

// Active contact pair state for continuous sliding / rolling audio excitations.
struct ContactState {
    std::uint32_t a = 0, b = 0;
    float point[3] = {0, 0, 0};
    float normal[3] = {0, 0, 0};   // from a to b
    float normalForce = 0.0f;      // N
    float slideSpeed = 0.0f;       // m/s tangential slip speed
    float rollSpeed = 0.0f;        // m/s rolling surface speed
};

struct BodyDesc {
    Pose pose;
    double posD[3] = {0, 0, 0};
    bool hasPosD = false;      // when true, double-precision posD overrides pose.p
    float mass = 1.0f;         // 0: fixed in place
    float friction = 0.6f;
    float restitution = 0.0f;
    float velocity[3] = {0, 0, 0};
    float angular[3] = {0, 0, 0};
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    float gravityScale = 1.0f;
    bool kinematic = false;    // moved by its velocity or moveTo, pushed by nothing
    bool bullet = false;       // swept against what moves, for the small and fast
    bool planar = false;       // held to the plane z = its z, turning about z only
    std::uint32_t layers = 1;            // the layers it is on
    std::uint32_t mask = 0xffffffffu;    // the layers it touches
    float sleepThreshold = 0.0f;         // m/s: >0 overrides Box3D's default
    bool events = true;                  // whether contacts and hits are reported
    // The structure whose body this is (set by the structure): it is shown what meets the
    // body before the step solves it.
    std::uint32_t structure = kWorld;
    std::string material;                // optional acoustic material tag (e.g. "steel", "concrete")
};

// Two bodies that began to touch in a step.
struct Touch {
    std::uint32_t a = 0, b = 0;
};

// Two bodies that met faster than the world's hit speed.
struct Hit {
    std::uint32_t a = 0, b = 0;
    float point[3] = {0, 0, 0};
    float normal[3] = {0, 0, 0};  // from a to b
    float speed = 0;
};

struct RayHit {
    bool hit = false;
    std::uint32_t body = 0;
    std::int32_t instance = -1;  // instance index for InstanceTable hits, else -1
    float point[3] = {0, 0, 0};
    float normal[3] = {0, 0, 0};
    float distance = 0;
    std::int32_t structure = -1;  // the structure hit (a standing cell, or a body of it), else -1
    std::int32_t cell = -1;       // the standing cell hit, else -1 (`body` is then kWorld)
};

struct RayHitD {
    bool hit = false;
    std::uint32_t body = 0;
    std::int32_t instance = -1;
    std::int32_t structure = -1;
    std::int32_t cell = -1;
    double point[3] = {0, 0, 0};
    float normal[3] = {0, 0, 0};
    double distance = 0;
};

// A surface a capsule mover touches: its outward normal, the nearest point of it, and whose.
struct MoverPlane {
    float normal[3] = {0, 0, 0};
    float point[3] = {0, 0, 0};
    std::uint32_t body = 0;
};

struct MoverPlaneD {
    float normal[3] = {0, 0, 0};
    double point[3] = {0, 0, 0};
    std::uint32_t body = 0;
};

// A capsule mover: segment a..b (relative to its position) of radius r, at any tilt.
struct Capsule {
    float a[3] = {0, 0, 0};
    float b[3] = {0, 1, 0};
    float radius = 0.5f;
};

struct MoveResult {
    float position[3] = {0, 0, 0};
    float velocity[3] = {0, 0, 0};       // the velocity given, less what goes into what it touches
    std::vector<MoverPlane> planes;      // what it touches where it ends (within 2 cm)
};

struct MoveResultD {
    double position[3] = {0, 0, 0};
    float velocity[3] = {0, 0, 0};
    std::vector<MoverPlaneD> planes;
};

enum class FieldDomain : std::uint8_t {
    Plane = 0,   // y = origin[1] + f(x - origin[0], z - origin[2])
    Sphere = 1,  // r = radius + f(dx, dy, dz) for unit direction (dx, dy, dz)
    Sdf = 2,     // signed distance d = f(x - origin[0], y - origin[1], z - origin[2]) - iso (< 0 solid, > 0 air)
};

class FieldSampler {
public:
    virtual ~FieldSampler() = default;
    virtual double eval2(double x, double z) const noexcept = 0;
    virtual double eval3(double x, double y, double z) const noexcept = 0;
    virtual void evalBatch2(const double* xz, std::size_t count, double* out) const noexcept = 0;
    virtual void evalBatch3(const double* xyz, std::size_t count, double* out) const noexcept = 0;
};

struct FieldDesc {
    BodyDesc body;
    FieldDomain domain = FieldDomain::Plane;
    double radius = 0.0;
    float cell = 2.0f;
    int patchCells = 16;
    int maxPatches = 192;
    float minHeight = -1000.0f;
    float maxHeight = 20000.0f;
    double origin[3] = {0.0, 0.0, 0.0};
    double iso = 0.0;
    bool hasBounds = false;
    double boundsMin[3] = {-1e9, -1e9, -1e9};
    double boundsMax[3] = {1e9, 1e9, 1e9};
};

enum class InstanceShape : std::uint8_t {
    Box = 0,     // 10 values: px, py, pz, qx, qy, qz, qw, hx, hy, hz
    YawBox = 1,  // 7 values:  px, py, pz, yaw, hx, hy, hz
    Sphere = 2,  // 4 values:  px, py, pz, radius
    Capsule = 3, // 7 values:  ax, ay, az, bx, by, bz, radius
};

enum class InstanceFormat : std::uint8_t {
    Instance16 = 0,  // 3x4 row-major affine + RGBA tint (InstancedMeshNode canonical)
    Pose8 = 1,       // px, py, pz, awake(1/0), qx, qy, qz, qw
    Pose7 = 2,       // px, py, pz, qx, qy, qz, qw
    DualPose16 = 3,  // currP(3), awake, prevP(3), extentSize, currQ(4), prevQ(4)
};

// Tier-2 InstanceTable overlap with an awake dynamic striker body (promotion candidate).
struct InstanceOverlap {
    std::uint32_t instance = 0;
    std::uint32_t strikerBody = 0;
    float point[3] = {0, 0, 0};
    float velocity[3] = {0, 0, 0};
};

// Tier-1 dynamic body demoted to Tier-3 GPU debris (packed 16 floats: 4 x vec4).
struct DemotedBody {
    std::uint32_t body = 0;
    Pose pose;
    float linVel[3] = {0, 0, 0};
    float angVel[3] = {0, 0, 0};
    float extentSize = 1.0f;
    float mass = 1.0f;
};

struct DebrisHarvestDesc {
    std::size_t maxActive = 0;
    float sleepSpeed = 0.15f;
    float maxMass = 1.0e30f;
    std::uint32_t layersMask = 0xFFFFFFFFu;
    bool hasEye = false;
    float eye[3] = {0, 0, 0};
    float keepRadius = 0.0f;
};

struct Bounds {
    std::uint32_t body = 0;
    float min[3] = {0, 0, 0};
    float max[3] = {0, 0, 0};
};

struct JointDesc {
    JointKind kind = JointKind::Weld;
    std::uint32_t a = kWorld;
    std::uint32_t b = kWorld;         // kWorld: the world itself
    float anchor[3] = {0, 0, 0};      // world, at the bodies' poses now
    float axis[3] = {0, 1, 0};        // world hinge/slider/suspension axis
    float anchorB[3] = {0, 0, 0};     // world anchor on b (Distance), when hasAnchorB
    float axisB[3] = {0, 0, 1};       // world spin axis (Wheel), when hasAxisB
    float breakForce = 0;             // N; 0: any
    float breakTorque = 0;            // N m; 0: any
    float holdHertz = 0;              // how stiffly the joint holds its bodies together (Hz); 0: Box3D's 60
    float holdDamping = -1;           // its damping ratio; < 0: Box3D's 2
    bool collide = false;            // whether the two bodies touch each other
    bool hasAnchorB = false;
    bool hasAxisB = false;
    double anchorD[3] = {0, 0, 0};
    double anchorBD[3] = {0, 0, 0};
    bool hasAnchorD = false;
    bool hasAnchorBD = false;
    bool enableLimit = false;
    float lower = 0.0f;               // rad (Hinge) or m (Slider/Wheel/Distance)
    float upper = 0.0f;
    bool enableMotor = false;
    float motorSpeed = 0.0f;          // rad/s or m/s
    float maxMotorEffort = 0.0f;      // N*m or N
    bool enableSpring = false;
    float target = 0.0f;              // target angle, translation, or rest length
    float hertz = 0.0f;
    float damping = 1.0f;
    float maxSpringEffort = 0.0f;     // N*m or N (0: unclamped)
    float maxSpringPush = -1.0f;      // N a Distance spring pushes at most (0: a rope); < 0: as maxSpringEffort
};

// One box of a body made of several: its centre, turn and half extents in the body's space,
// and its share of the mass.
struct Part {
    float c[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};
    float h[3] = {0.5f, 0.5f, 0.5f};
    float mass = 0;
};

// A body that is moving: where it is, how fast, how heavy.
struct Awake {
    std::uint32_t body = 0;
    float min[3] = {0, 0, 0};
    float max[3] = {0, 0, 0};
    float velocity[3] = {0, 0, 0};
    float mass = 0;
};

// What another body pressed on a body with over the last step.
struct Press {
    std::uint32_t other = 0;
    float point[3] = {0, 0, 0};
    float impulse[3] = {0, 0, 0};  // N s, on the body
    // N s, on the body: its contact's grip across it (friction), over the step as its last substep had it. On the first
    // point of each contact only.
    float friction[3] = {0, 0, 0};
};

// Where one thing presses on another as the last step left them: a body, or a rope or cloth.
struct ContactPoint {
    struct Side {
        std::uint32_t body = kWorld;   // kWorld with no thin: what stands of a structure
        std::uint32_t thin = kWorld;
        std::int32_t points[3] = {0, 0, 0};   // of the thin thing: the point, edge or triangle there
        int count = 0;
    };
    Side a, b;
    double at[3] = {0, 0, 0};
    float normal[3] = {0, 0, 0};    // from b to a
    float press = 0;                // N along it
    float friction[3] = {0, 0, 0};  // N, on a
    float grip = 0;                 // that as a share of the most there can be: 1 slips
    float slide = 0;                // m/s, of one over the other
    float gap = 0;                  // m between their surfaces, less than 0 within each other
};

// Something asked of a world that it cannot do, or that will not come out as it was meant.
struct Warning {
    std::string kind, text;
    std::uint32_t body = kWorld, thin = kWorld;  // what it is of
    int times = 1;
    double how = 0;                              // how bad: the text tells of the worst
};

class Structure;
class Thin;
struct ThinDesc;
class ReferenceFrame;
struct FrameCoupling;
struct GravityZoneDesc;
struct WorldEvents;
struct StructureDesc;
struct StructurePlan;

struct Moved {
    std::uint32_t body = 0;
    Pose pose;
    bool asleep = false;  // it came to rest in this step
};

struct Counts {
    int bodies = 0;
    int joints = 0;
    int awake = 0;
    int workers = 1;
    double stepMs = 0;    // the last step's wall time, of it:
    double beforeMs = 0;  //   the structures' work ahead of the solve (Structure::before)
    double solveMs = 0;   //   Box3D's step and the events read from it
    double afterMs = 0;   //   the structures' work after it (Structure::after)
    double thinMs = 0;    //   the ropes' and cloths' step
    double publishMs = 0; // and after the step, its snapshot made for the queries that never join it
};

class World {
public:
    World();
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void setGravity(float x, float y, float z);
    // Water everywhere below `height`, still or running, with waves on it or none. What is in it, bodies and
    // thin things, it bears, drags on and carries along.
    struct Wave {
        double length = 10, height = 0.5;  // m, from crest to crest and from trough to crest
        double toward[2] = {1, 0};         // x and z
        double phase = 0;                  // rad: where in it the world's origin is as time begins
    };
    struct Water {
        double height = 0;
        double density = 0;           // kg/m^3; 0: there is none
        double flow[3] = {0, 0, 0};   // m/s
        std::vector<Wave> waves;
        // Those that bodies make, on a square of it: 0 wide, none. It goes along with `follow` when that is a body.
        struct Wakes { double size = 0, cell = 0.25, at[2] = {0, 0}; std::uint32_t follow = kWorld; } wakes;
    };
    void setWater(const Water& water);
    // How high the water stands over a place now; -infinity: there is none.
    double waterHeight(double x, double z) const;
    // How much water an open skin holds (m^3); and to put so much in it: false when it is not open.
    double waterIn(std::uint32_t body) const;
    bool setWaterIn(std::uint32_t body, double volume);
    // Its surface to draw, `size` wide about a place: edges `cell` long there and at hulls, longer farther off,
    // with holes where the insides of bodies are whose skins are open.
    struct WaterMesh { std::vector<float> positions, normals; std::vector<std::uint32_t> indices; };
    WaterMesh waterMesh(double atX, double atZ, double size, double cell);
    // What of a body meets the water, when that is not its shapes: faces in its space, closed, or open to
    // the sky as a boat is. None of them: its shapes again. False when they make no skin.
    bool setSkin(std::uint32_t body, const float* xyz, std::size_t points, const std::int32_t* indices, std::size_t count);
    void setWarmStarting(bool enable);
    void setContactRecycleDistance(float distance);

    // The fastest a body moves, and the closing speed past which a meeting is a hit.
    void setMaxSpeed(float speed);
    void setHitSpeed(float speed);
    // How stiff contacts are (Hz, Box3D's 30; a step allows up to an eighth of its substep rate).
    void setContactHertz(float hertz);
    // <= 0 auto-selects hardware workers (World::autoWorkerCount()); deterministic across worker counts.
    void setWorkers(int workers);
    static int autoWorkerCount() noexcept;

    std::uint32_t addBox(const BodyDesc& d, const float half[3]);
    std::uint32_t addSphere(const BodyDesc& d, float radius);
    // Along the body's y.
    std::uint32_t addCapsule(const BodyDesc& d, float radius, float halfHeight);
    // The convex hull of the points (body space); kWorld when they make none.
    std::uint32_t addHull(const BodyDesc& d, const float* xyz, int points);
    // Triangles (body space), fixed in place whatever the mass; kWorld when they make none.
    std::uint32_t addMesh(const BodyDesc& d, const float* xyz, int vertices, const std::int32_t* indices,
                          int triangles);
    // Height grid (row * countX + col), fixed in place; kWorld on invalid inputs.
    std::uint32_t addHeightField(const BodyDesc& d, const float* heights, int countX, int countZ,
                                 const float scale[3], float minH, float maxH);
    // One body of several boxes, each with its own mass (d.mass is not read); fixed in
    // place when no part has any.
    std::uint32_t addBoxes(const BodyDesc& d, const Part* parts, int count);
    void removeBody(std::uint32_t body);  // and the joints on it
    bool hasBody(std::uint32_t body) const;

    std::uint32_t addJoint(const JointDesc& d);
    void removeJoint(std::uint32_t joint);
    bool hasJoint(std::uint32_t joint) const;
    // What goes through a joint: on body b, world axes.
    void jointLoad(std::uint32_t joint, float force[3], float torque[3]) const;
    void setJointMotor(std::uint32_t joint, float speed, float maxEffort, bool enabled);
    void setJointTarget(std::uint32_t joint, float target, float hertz, float damping, float maxEffort, bool enabled);
    // A ball joint's spring: toward b turned by `rotation` (x, y, z, w; in a's frame) from how
    // the two were at the joint's making, with at most `maxTorque` (0: any).
    void setJointRotation(std::uint32_t joint, const float rotation[4], float hertz, float damping, float maxTorque, bool enabled);
    void setJointLimits(std::uint32_t joint, float lower, float upper, bool enabled);
    // Out[4]: position/angle (rad or m), speed (rad/s or m/s), motor effort (N*m or N), extra (steeringTorque/0).
    void jointState(std::uint32_t joint, float out[4]) const;

    void step(float dt, int substeps);
    // The same step on a thread of this world's own: it returns at once, and the world is
    // the step's until it is done, the caller drawing a frame or two meanwhile. join() waits
    // for it (returning at once with none in flight); a caller joins before anything else it
    // asks of the world (bro.dynamics's binding joins on every call). step() joins first, and
    // a step taken here is the same, bit for bit, as one taken by step().
    void stepAsync(float dt, int substeps);
    void join();
    bool stepping() const;

    Pose pose(std::uint32_t body) const;
    PoseD poseD(std::uint32_t body) const;
    void setPose(std::uint32_t body, const Pose& pose);
    void setPoseD(std::uint32_t body, const PoseD& pose);
    void velocity(std::uint32_t body, float linear[3], float angular[3]) const;
    void setVelocity(std::uint32_t body, const float linear[3], const float angular[3]);
    void applyImpulse(std::uint32_t body, const float impulse[3], const float at[3]);
    void applyImpulseD(std::uint32_t body, const float impulse[3], const double at[3]);
    void applyForce(std::uint32_t body, const float force[3], const float at[3]);
    void applyForceD(std::uint32_t body, const float force[3], const double at[3]);
    void applyTorque(std::uint32_t body, const float torque[3]);
    float mass(std::uint32_t body) const;
    // A kinematic body, given the velocity that has it at the pose a step of dt from now.
    void moveTo(std::uint32_t body, const Pose& pose, float dt);
    void moveToD(std::uint32_t body, const PoseD& pose, float dt);
    void wake(std::uint32_t body);
    // The layers a body is on and the layers it touches, from now (every shape of it).
    void setFilter(std::uint32_t body, std::uint32_t layers, std::uint32_t mask);
    // A body's centre of mass, and the velocity of the point of it at `at` (world).
    void center(std::uint32_t body, float out[3]) const;
    void centerD(std::uint32_t body, double out[3]) const;
    void velocityAt(std::uint32_t body, const float at[3], float out[3]) const;
    void velocityAtD(std::uint32_t body, const double at[3], float out[3]) const;
    // How many contacts a body has, and the box about it.
    int touching(std::uint32_t body) const;
    bool isAwake(std::uint32_t body) const;
    void bounds(std::uint32_t body, float min[3], float max[3]) const;
    // What the bodies touching a body pressed on it with in the last step, a row a contact
    // point.
    void pressing(std::uint32_t body, std::vector<Press>& out) const;
    void gravity(float out[3]) const;
    // The bodies that are not at rest: those the last step moved and left awake, and those
    // made since.
    void awake(std::vector<Awake>& out) const;

    // A structure standing in this world (dynamics/structure.h), stepped with it. Named by
    // a small index, reused once removed. From a description it is planned here and now
    // (planStructure, under this world's gravity); a plan made ahead is only adopted.
    std::uint32_t addStructure(const StructureDesc& d);
    std::uint32_t addStructure(const StructurePlan& plan);
    void removeStructure(std::uint32_t structure);
    Structure* structure(std::uint32_t structure) const;

    // A rope, a cord, a lock of hair or a sheet of cloth in this world (dynamics/thin.h), stepped
    // with it. Named by a small index, reused once removed; kWorld for a description that is not sound.
    std::uint32_t addThin(ThinDesc d);
    void removeThin(std::uint32_t thin);
    Thin* thin(std::uint32_t thin) const;
    std::uint32_t thinCount() const;   // (removed ones among them: thin() has none for those)
    // The substeps a second they are solved in (960).
    void setThinRate(float hertz);

    // The bodies the last step moved, the joints it broke, the pairs that began to touch in
    // it and the pairs that hit.
    const std::vector<Moved>& moved() const;
    const std::vector<std::uint32_t>& broken() const;
    const std::vector<Touch>& touched() const;
    const std::vector<Hit>& hits() const;
    // What presses on what: all of it, each once (a thin thing before a body); or of one body or
    // thin thing, which is `a` in each. The thin things' are the last step's own: none after a restore.
    void contacts(std::vector<ContactPoint>& out) const;
    void contactsOf(std::uint32_t body, std::vector<ContactPoint>& out) const;
    void contactsOfThin(std::uint32_t thin, std::vector<ContactPoint>& out) const;
    // What it was asked that does not work out, each kind once a body or thin thing.
    const std::vector<Warning>& warnings() const;
    // Active contact pairs for awake bodies (normal force, tangential slide and rolling speed).
    void activeContacts(std::vector<ContactState>& out) const;
    // Per-body acoustic material tag and geometric shape info.
    void setBodyMaterial(std::uint32_t body, std::string material);
    const std::string& bodyMaterial(std::uint32_t body) const;
    BodyShapeInfo bodyShapeInfo(std::uint32_t body) const;
    std::uint64_t stepCount() const;
    float lastStepDt() const;
    // The sum of every step's dt.
    double simTime() const;
    // Keep every step's hits and structure fractures, each with the simTime() its step ended
    // at, until takeEvents (dynamics/event_tap.h). Off until turned on; off drops what is kept.
    void setEventTap(bool on);
    // Moves what the tap kept into out (out's old contents go). Call between steps.
    void takeEvents(WorldEvents& out);
    std::uint32_t structureCount() const;
    // A structure's side of it: a blow one of its members took (and spent as a dent), a hit
    // of this step like any other.
    void reportHit(const Hit& hit);

    // What `body` would meet standing at `pose`, its shapes grown by `gap` m (under 0: shrunk): the bodies, each once and
    // in order, last kWorld for what is none (a structure's standing part). Only what it collides with, on the layers of
    // mask. False if it has a shape that is not convex.
    bool overlaps(std::uint32_t body, const PoseD& pose, double gap, std::uint32_t mask, std::vector<std::uint32_t>& out) const;

    // The nearest body on the layers of mask along a ray; dir need not be unit.
    RayHit raycast(const float origin[3], const float dir[3], float maxDistance, std::uint32_t mask) const;
    RayHitD raycastD(const double origin[3], const double dir[3], double maxDistance, std::uint32_t mask) const;
    // Casts `count` rays in one native pass. Writes 9 doubles per ray into `outHits`:
    //   [distance (-1 if miss), px, py, pz, nx, ny, nz, body, instance]
    // Returns the number of rays that hit.
    std::size_t raycastBatchD(const double* origins, const double* dirs,
                              const double* maxDistances, std::size_t maxDistStride,
                              std::size_t count, std::uint32_t mask, double* outHits) const;

    // A kinematic capsule moved by `translation` from `position` among the bodies on the layers
    // of mask: it slides along what it meets rather than entering it, and is pushed out of
    // what it starts in (Box3D's mover: collide, solve the planes, cast, up to `iterations`).
    // `velocity` comes back clipped against what it touches, so speed does not build up into
    // a wall. No up is assumed: the capsule may lie at any tilt.
    MoveResult moveCapsule(const float position[3], const Capsule& c, const float translation[3],
                           const float velocity[3], std::uint32_t mask, int iterations = 5) const;
    MoveResultD moveCapsuleD(const double position[3], const Capsule& c, const double translation[3],
                             const float velocity[3], std::uint32_t mask, int iterations = 5) const;
    // What a capsule at `position` touches (the surfaces within 2 cm of it), without moving it.
    std::vector<MoverPlane> collideCapsule(const float position[3], const Capsule& c, std::uint32_t mask) const;
    std::vector<MoverPlaneD> collideCapsuleD(const double position[3], const Capsule& c, std::uint32_t mask) const;

    // Procedural @cpu field collider (Plane heightfield, Sphere radial elevation, or 3D Sdf).
    std::uint32_t addField(const FieldDesc& d, std::shared_ptr<const FieldSampler> sampler);
    void updateField(std::uint32_t body, std::shared_ptr<const FieldSampler> sampler,
                     const double* invalidateCenter = nullptr, double invalidateRadius = -1.0,
                     const double* newOrigin = nullptr);
    double sampleField(std::uint32_t body, const double coords[3]) const;
    void sampleFieldNormal(std::uint32_t body, const double coords[3], double step, float outNormal[3]) const;
    void sampleFieldBatch(std::uint32_t body, const double* coords, std::size_t count, double* out) const;
    // The surface the field's bodies collide with (a plane's or sphere's patches: flat triangles
    // between samples `cell` apart), not the function: its height (as sampleField's) and normal
    // at coords (a plane's [x, _, z], a sphere's any point along the direction). Read from the
    // patch there when one is built (no kernel evaluation), else from the cell's corner samples,
    // the same values (a plane's heights to its patches' 16-bit height steps). An 'sdf' field
    // answers as sampleField / sampleFieldNormal do.
    double sampleFieldContact(std::uint32_t body, const double coords[3], float outNormal[3]) const;
    // The same for `count` points (a plane's x, z pairs, a sphere's x, y, z), the normals into
    // outNormals (3 a point) when it is not null.
    void sampleFieldContactBatch(std::uint32_t body, const double* coords, std::size_t count, double* out,
                                 float* outNormals) const;

    // Bulk static instance collider table backed by a native double-precision BVH and LRU Box3D cache.
    std::uint32_t addInstanceTable(const BodyDesc& d, InstanceShape shape, const double* rows,
                                   std::size_t count, int maxCachedBodies = 512);
    void updateInstanceTable(std::uint32_t body, InstanceShape shape, const double* rows, std::size_t count);
    void setInstanceActive(std::uint32_t body, std::uint32_t index, bool active);
    std::size_t queryInstanceTableAabb(std::uint32_t body, const double min[3], const double max[3],
                                       std::vector<std::uint32_t>& out) const;
    std::size_t queryInstanceTableSphere(std::uint32_t body, const double center[3], double radius,
                                         std::vector<std::uint32_t>& out) const;
    void awakeInstanceOverlaps(std::uint32_t body, float margin, float minEnergy,
                               std::uint32_t strikerMask, bool deactivate,
                               std::vector<InstanceOverlap>& out);
    void harvestDebris(const std::uint32_t* candidateBodies, std::size_t candidateCount,
                       const DebrisHarvestDesc& desc, std::vector<DemotedBody>& out);

    // Bulk pose exporter into InstancedMesh / KernelBuffer / Float32Array staging memory.
    std::size_t writeInstances(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                               const double origin[3], const float* scales, std::size_t scaleStride,
                               const float* colors, std::size_t colorStride, float* out) const;
    std::size_t writeInstancesFramed(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                                     const ReferenceFrame* frame, const double origin[3],
                                     const float* scales, std::size_t scaleStride,
                                     const float* colors, std::size_t colorStride, float* out) const;
    // Interpolated & optionally non-blocking snapshot pose exporter (safe during stepAsync when useSnapshot=true).
    std::size_t writeInstancesInterpolated(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                                           const ReferenceFrame* frame, const double origin[3],
                                           float alpha, bool useSnapshot,
                                           const float* scales, std::size_t scaleStride,
                                           const float* colors, std::size_t colorStride, float* out) const;

    // Lock-free 360 fps snapshot queries (never join stepAsync; safe while stepping() == true).
    Counts snapshotCounts() const noexcept;
    std::uint64_t snapshotStepCount() const noexcept;
    double snapshotSimTime() const noexcept;
    float snapshotLastDt() const noexcept;
    Pose poseSnapshot(std::uint32_t body, float alpha = 1.0f) const noexcept;
    PoseD poseDSnapshot(std::uint32_t body, float alpha = 1.0f) const noexcept;
    RayHit raycastSnapshot(const float origin[3], const float dir[3], float maxDistance,
                           std::uint32_t mask) const noexcept;
    RayHitD raycastDSnapshot(const double origin[3], const double dir[3], double maxDistance,
                             std::uint32_t mask) const noexcept;
    std::size_t raycastBatchDSnapshot(const double* origins, const double* dirs,
                                      const double* maxDistances, std::size_t maxDistStride,
                                      std::size_t count, std::uint32_t mask, double* outHits) const noexcept;

    // Reference frame & non-inertial coupling (dynamics/frame.h, world_frames.cpp).
    void setFrame(std::shared_ptr<ReferenceFrame> frame);
    void setFrame(std::shared_ptr<ReferenceFrame> frame, const FrameCoupling& coupling);
    std::shared_ptr<ReferenceFrame> frame() const;
    void setFrameCoupling(const FrameCoupling& coupling);
    FrameCoupling frameCoupling() const;

    // Spatial gravity zones (directional, radial, spin, zero) with priority & falloff.
    std::uint32_t addGravityZone(const GravityZoneDesc& d);
    void updateGravityZone(std::uint32_t zone, const GravityZoneDesc& d);
    void removeGravityZone(std::uint32_t zone);
    void sampleGravity(const double point[3], float outGravity[3], float* outInertialScale = nullptr) const;

    // Seamless body handoff across worlds & reference frames (clones shapes/mass/filter/material).
    std::uint32_t transferBody(std::uint32_t body, World& targetWorld,
                               const ReferenceFrame* fromFrame = nullptr,
                               const ReferenceFrame* toFrame = nullptr);

    // The fixed bodies on the layers of mask: their boxes, hulls and meshes as triangles
    // in the world (appended; indices into xyz / 3), and each one's bounds.
    void fixedTriangles(std::uint32_t mask, std::vector<float>& xyz, std::vector<std::uint32_t>& indices) const;
    std::vector<Bounds> fixedBounds(std::uint32_t mask) const;

    // Two-way GPU continuum coupling: export active body colliders (16 floats/row),
    // ingest batched linear/angular/point impulses (8 floats/row), and mutate heightfields in-place.
    std::size_t writeColliders(const std::uint32_t* bodies, std::size_t bodyCount,
                               std::uint32_t layersMask, bool includeStatic,
                               const ReferenceFrame* frame, const double* origin,
                               float* outRows, std::size_t maxRows) const;
    std::size_t applyImpulsesBatch(const float* rows, std::size_t rowCount,
                                   const double* origin, float minImpulse = 1e-6f);
    bool updateHeightField(std::uint32_t body, const float* heights, int countX, int countZ,
                           const float scale[3], float minH, float maxH);

    Counts counts() const;

    // Gradients through real Box3D steps (box3d/diff.h describes the model and what it
    // holds fixed): diffCaptureStep steps the world and records it, diffBackwardStep runs
    // the reverse pass of one recorded step.
    struct DiffStepRecord;
    struct DiffStepRecordDeleter { void operator()(DiffStepRecord* p) const; };
    using DiffStepPtr = std::unique_ptr<DiffStepRecord, DiffStepRecordDeleter>;

    struct DiffBodyGrad {
        float dPos[3] = {0, 0, 0};
        float dQuat[4] = {0, 0, 0, 0};
        float dLinVel[3] = {0, 0, 0};
        float dAngVel[3] = {0, 0, 0};
    };

    struct DiffStepStats {
        int contactPoints = 0;     // contact points carrying normal impulse
        int stickingManifolds = 0;
        int slidingManifolds = 0;
        int joints = 0;            // joints with a rigid model
        int unmodeledJoints = 0;   // joints on traced bodies the gradient leaves out
    };

    DiffStepPtr diffCaptureStep(const std::uint32_t* bodies, std::size_t bodyCount,
                                float dt, int substeps,
                                const float* forcesOpt, const float* torquesOpt,
                                float* outPos, float* outQuat, float* outLinVel, float* outAngVel,
                                DiffStepStats* statsOut = nullptr);

    static void diffBackwardStep(const DiffStepRecord& rec, float reg,
                                 DiffBodyGrad* gradsInOut,
                                 float* dForcesOut, float* dTorquesOut);

    static void diffBackwardRollout(const DiffStepRecord* const* recs, std::size_t stepCount, float reg,
                                    DiffBodyGrad* gradsInOut,
                                    float* dForcesOut, float* dTorquesOut);

    static void diffStepJacobian(const DiffStepRecord& rec, float reg,
                                 double* AOut, double* BForceOut, double* BTorqueOut);

    // Every body's motion (b3DiffSaveWorldState: pose, velocities, the force and torque
    // waiting for the next step, sleep) and the poses kept here for interpolation, saved so
    // trial steps through diffCaptureStep can be undone. Contact warm-starting is not kept.
    struct MotionState;
    struct MotionStateDeleter { void operator()(MotionState* p) const; };
    using MotionStatePtr = std::unique_ptr<MotionState, MotionStateDeleter>;
    MotionStatePtr saveMotionState();
    void restoreMotionState(const MotionState& state);

    // Self-contained full Box3D world snapshot/restore (contacts, manifolds, warm-start
    // impulses, broad-phase trees/pairs, constraint graph, islands, sleep state, joints).
    bool takeWorldSnapshot(std::vector<std::uint8_t>& out);
    bool restoreWorldSnapshot(const std::uint8_t* data, std::size_t size);

    // Names what differs between two of them, in the order it is stored: "body 3
    // sim.center" (a body by its id here), "contact 14 manifold 0 point 2.normalImpulse",
    // "contact 15.setIndex (only in b)". At most `limit` names; `count` is all of them.
    // False if either cannot be read. Slow: each is restored into a world of its own.
    struct SnapshotDiff {
        std::vector<std::string> names;
        std::size_t count = 0;
    };
    static bool diffWorldSnapshots(const std::uint8_t* a, std::size_t sizeA, const std::uint8_t* b,
                                   std::size_t sizeB, std::size_t limit, SnapshotDiff& out);

private:
    // The bodies' contacts of one, which is `a`; `once` leaves those the other body tells of.
    void contactsOfBody(std::uint32_t body, bool once, std::vector<ContactPoint>& out) const;
    friend struct ThinSolve;  // thin_solver.cpp
    void stepNow(float dt, int substeps);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace bro::dynamics
