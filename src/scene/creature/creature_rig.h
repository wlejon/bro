#pragma once

// CreatureRig: a living pose for a SkinnedMeshNode, made afresh every step
// from what the creature is (CreatureDef) and what it is told to do. Whoever
// drives it sets how fast it should go and turn, where it looks, which poses
// it takes; the rig moves it over the ground, sets each foot down where it
// steps and keeps it there till it lifts again, bends each leg to reach its
// foot, leans the body with the land, shares the gaze along the neck, and
// lets the tail and ears swing after it. Then it stages the node's palette.
//
// Model space is the node's: the node stands at (x, height, z) and the rig
// turns the bones by its yaw, pitch and roll, so the node itself is never
// rotated. Each bone's skinning matrix is [D | P - D b], D its world turn
// (scaled), P where it is, b where it rests.
//
// Steps: creature_rig.cpp (setup, the step, FK, the palette),
// creature_gait.cpp (going, the feet), creature_legs.cpp (leg IK),
// creature_layers.cpp (poses, look, springs, twitches).

#include "scene/creature/creature_def.h"
#include "scene/creature/creature_ground.h"

#include <bromath/quat.h>

#include <cstdint>
#include <string>
#include <vector>

namespace bro::scene {
class SkinnedMeshNode;
}

namespace bro::scene::creature {

using bromath::Quat;

class CreatureRig {
public:
    enum class Drive { Walk, Free };

    /// What became of a foot: lifted (0) or set down (1), at where.
    struct Footfall {
        int leg = 0;
        int kind = 0;
        Vec3 at{0, 0, 0};
        float speed = 0.0f;   // the body's speed then
        float hit = 0.0f;     // m/s the foot came down at (with a body: from its contact; 0 from the rig's gait)
    };

    struct Foot {
        Vec3 at{0, 0, 0};     // where it stands (on the ground), or is in its swing
        Vec3 from{0, 0, 0};   // where its swing began
        float yaw = 0.0f;     // which way it points: kept as it stands, brought round to its body's in its swing
        bool lifted = false;
        float lift = 0.0f;   // m over the ground, in its swing
        float fold = 0.0f;
        float grounded = 1.0f, groundedTo = 1.0f;   // 1: set on the ground; 0: posed
        float raise = 0.0f;   // m the app holds it up by
        float stretch = 0.0f; // m past its leg's reach, as last solved
        float slid = 0.0f;    // m its leg's root has slid toward it (taken at once, given back over ~0.1 s)
        float roll = 0.0f;    // radians its heel has rolled up over its toe (standing behind its root, past reach)
        float stanceU = 0.0f; // how far through its stance its gait has it, 0..1 (0 out of turn or stopped)
        float downFor = 0.0f; // s it has stood since it was last set down
        float stanceDur = 0.0f; // s its gait has it stand (0 stopped)
        bool forced = false;  // stepping out of its gait's turn (it was stretched too far)
        bool hold = false;    // set down out of turn: stays till its gait has it down
        float swingT = 0.0f, swingDur = 0.0f;
        float swingS = 0.0f;  // how much of its way it has come in its swing, 0..1 (only ever on)
        float swingV = 0.0f;  // and how fast it is coming on, per second
        Vec3 to{0, 0, 0};     // where it will be set down, eased after where its gait would have it
    };

    /// False (with *err) when the definition does not hold together.
    static bool validate(const CreatureDef& def, int boneCount, std::string* err);

    CreatureRig(SkinnedMeshNode& node, CreatureDef def);

    const CreatureDef& def() const { return def_; }
    CreatureDef& defMut() { return def_; }
    void setGround(GroundRef g) { ground_ = std::move(g); }
    /// What it walks on (null: y = 0).
    const GroundRef& ground() const { return ground_; }

    // --- What it is told ---
    float going = 0.0f;   // m/s it should go at
    float paceAdd = 0.0f; // m/s more its body asks of it, to keep its pace (CreatureBody); its gait goes by both
    bool held = false;    // its body is down or getting up (CreatureBody): it neither goes, turns nor steps, whatever it is told
    float turn = 0.0f;    // rad/s it turns at
    float lookYaw = 0.0f, lookPitch = 0.0f;   // radians, its left and up
    float tilt = 0.0f, roll = 0.0f;           // radians on top of the ground's lean
    float height = 0.0f;                       // m on top of where it stands
    float stepX = 0.0f, stepZ = 0.0f;          // m (world) each foot in its swing is set down past where its gait aims it
    float stanceOut = 0.0f;                    // m each foot stands further out to its side than its rest
    bool stillFeet = false;                   // a body with weight stands it: stopped, its feet stay down out of their
                                              // turn, and it does not lean after its feet's stretch
    Drive drive = Drive::Walk;

    /// Stand it at (x, z) facing yaw, at once: its feet under it, still.
    void place(float x, float z, float yaw);
    /// Its feet stand `out` m further out to each side (stanceOut); stopped, those down are set there at once, posed.
    void widen(float out);
    /// Free drive: where it is (its feet's height is its own business).
    void setFree(Vec3 at, float yaw);

    bool setPose(const std::string& name, float weight, float ease = -1.0f);
    bool setPoseRate(const std::string& name, float hz);
    float poseWeight(const std::string& name) const;
    /// Every leg (leg < 0) or one: 1 set on the ground, 0 taken by the poses.
    void setGrounded(int leg, float w, bool now = false);
    void setFootRaise(int leg, float m);

    // --- What it does ---
    float x() const { return x_; }
    float z() const { return z_; }
    float y() const { return high_; }
    float yaw() const { return yaw_; }
    float speed() const { return speed_; }
    float pitch() const { return pitch_ + lean_; }
    float cycle() const { return round_; }
    /// m its gait's rise and fall carries its body above its standing height (- below).
    float bob() const { return bob_; }
    /// radians its gait's pushes pitch it by, nose down + (CreatureDef::pitchGyration).
    float gaitPitch() const { return gaitPitch_; }
    /// m it is let down by so its standing feet reach.
    float dipped() const { return dipped_; }
    /// Which gait it is in: 0 the first, 1 the second, 0.5 halfway between.
    float gaitLevel() const { return static_cast<float>(gaitLo_) + gaitK_ * static_cast<float>(gaitHi_ - gaitLo_); }
    /// How much gait `g` is in use, 0..1.
    float gaitShare(int g) const {
        if (gaitLo_ == gaitHi_) return g == gaitLo_ ? 1.0f : 0.0f;
        return g == gaitLo_ ? 1.0f - gaitK_ : g == gaitHi_ ? gaitK_ : 0.0f;
    }
    /// Move it by (dx, dz) at once, its feet staying where they stand.
    void shift(float dx, float dz) { x_ += dx; z_ += dz; }
    const std::vector<Foot>& feet() const { return feet_; }
    /// How far (radians) a heel rolls up over its toe at most.
    static constexpr float kMaxRoll = 0.9f;
    /// Where a leg's toe is from its foot's bone, as built: as far below it as that is high, and
    /// ahead of it by 0.45 of that. A heel rolls up over it; it is what stays on the ground.
    Vec3 toeOf(int leg) const {
        const float h = def_.bones[def_.legs[leg].bones.back()].rest.y;
        return Vec3{0.0f, -h, 0.45f * h};
    }
    std::vector<Footfall> takeFootfalls() { std::vector<Footfall> out; out.swap(footfalls_); return out; }
    /// With a body, its feet's contacts say when they are lifted and set down, not the gait (CreatureBody).
    void dropFootfalls() { footfalls_.clear(); }
    void addFootfall(const Footfall& f) { footfalls_.push_back(f); }
    /// World matrix (column-major, scaled) of a bone as last posed.
    bool boneWorld(int bone, float out[16]) const;
    const std::vector<float>& palette() const { return palette_; }
    /// Each bone's world turn and place as last posed.
    const std::vector<Quat>& turns() const { return turn_; }
    const std::vector<Vec3>& places() const { return at_; }
    /// Pose the skin from bones posed elsewhere (a body that has weight): world turns and places, one a bone.
    void poseFrom(const std::vector<Quat>& turn, const std::vector<Vec3>& at);

    /// Go on dt s and pose it. `eye` (world) lets a far, still one be posed
    /// less often; pass null to pose every step.
    /// glide: seconds its bones take from the pose shown to this one (SkinnedMeshNode::setSkinningMatrices).
    void step(float dt, const Vec3* eye = nullptr, float glide = 0.0f);

private:
    // creature_gait.cpp
    void move(float dt);
    void fitBody(float dt);
    void stepFeet(float dt);
    /// How high (m) gait `g`, each foot down `duty` of its cycle, stepped `rate` times a second, carries its body now.
    // (`at`: where in its cycle that gait is, its own phase offset on the clock.)
    float gaitBob(const GaitDef& g, float duty, float rate, float at, float* pitch = nullptr, float* nod = nullptr) const;
    /// Its weight's middle, model space: over its feet as their shares of its weight have it, at the height of its hips and shoulders.
    Vec3 trunkMiddle() const;
    /// The share of its weight foot `leg` bears (CreatureDef::foreLoad); its feet's shares sum to 1.
    float footShare(int leg) const;
    /// Where its foot rests, `ahead` m on and turned by `turnAhead`, set `wide` m further out from its middle on its own side.
    Vec3 under(int leg, float ahead, float turnAhead, float wide = 0.0f) const;
    Vec3 footing(int leg, Vec3 to) const;
    float groundAt(float x, float z) const;

    // creature_layers.cpp
    void easeLayers(float dt);
    void layerLocals();
    void applySprings(int bone, float dt);
    float twitchAt(const TwitchDef& t) const;

    // creature_legs.cpp
    void solveLeg(int leg, float dt);

    // creature_rig.cpp
    void forward(bool legsPinned, float dt);
    void composePalette();
    Quat bodyTurn() const;

    SkinnedMeshNode& node_;
    CreatureDef def_;
    GroundRef ground_;

    // Where it is and how it goes.
    float x_ = 0, z_ = 0, high_ = 0, yaw_ = 0, speed_ = 0;
    float told_ = 0;   // m/s as it is told only (its pace kept aside): its gait goes by this
    float pitch_ = 0, groundRoll_ = 0, bob_ = 0, gaitPitch_ = 0, gaitNod_ = 0;
    float lean_ = 0, leanRate_ = 0;  // more pitch, toward the end whose standing feet were past reach; how fast it leans
    float bank_ = 0;  // roll into a turn, as its speed and turn swing it out
    // Per gait, how far on the cycle its phases are shifted: set as its feet take up that gait's
    // phases, so they change as little as can be; and which gait's phases the feet go by.
    std::vector<float> gaitOff_, phaseNow_;
    int phaseSet_ = -1;
    float planeH_ = 0, planeF_ = 0, planeL_ = 0;  // the ground's plane under it: height, rise forward and to its left
    std::vector<float> footDrop_;                 // per leg, m below that plane a foot may be set down
    float standH_ = 0;                            // m its legs stand, hip over foot, on the mean
    float reachShort_ = 0, dipped_ = 0, dipV_ = 0, dipPull_ = 0, hurry_ = 0;   // how far its standing feet were past reach; how far it is let down
    bool wasStill_ = true;
    Drive lastDrive_ = Drive::Walk;
    float round_ = 0, gaitK_ = 0, t_ = 0;
    int gaitLo_ = 0, gaitHi_ = 0;
    std::vector<Foot> feet_;
    std::vector<Footfall> footfalls_;

    // Layers.
    std::vector<float> poseW_, poseTo_, poseEase_, poseClock_, poseRate_;
    float gazeYaw_ = 0, gazePitch_ = 0;
    struct Spring { Vec3 p{0, 0, 0}, v{0, 0, 0}, t{0, 0, 0}; bool live = false; };   // t: where its target was last step
    std::vector<Spring> springs_;
    std::vector<int> springOf_;   // per bone: index into def_.springs, or -1

    // Per bone, every step.
    std::vector<Vec3> localRot_, localOff_, localScale_;
    std::vector<float> gazeTurn_;   // each bone's share of the gaze's yaw, about the body's up
    std::vector<Quat> turn_;      // world turn
    std::vector<Vec3> at_;        // world place
    std::vector<Vec3> scale_;     // accumulated scale
    std::vector<uint8_t> inLeg_;
    std::vector<float> palette_;
    std::vector<float> worldMats_;
    Vec3 nodeAt_{0, 0, 0};
    int farSkip_ = 0;
    bool posed_ = false;
};

} // namespace bro::scene::creature
