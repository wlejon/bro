#pragma once

// CreatureBody: a creature with weight. Its rig (CreatureRig) still says what it means to do each step: where its feet go,
// how its legs bend, how it leans. The body is a capsule a bone in a dynamics::World, sized and weighed from the creature's
// flesh, jointed where its bones hang, and it does it: each joint a soft servo toward the rig's turn of its bone, carrying
// its load (what hangs below it, and the ground's push at the feet that stand), the feet that stand pushing so the whole is
// held up and drawn on as the rig goes. What is seen is the body: after the world steps, the rig follows it across the
// ground and the skin is posed from where the bodies are.
//
// Balance: a creature on four feet a hand apart cannot hold itself by the ground's push alone once two of them are up. Its
// swinging feet are set down where its centre of mass, going as it goes, would come to rest (the rig's stepBias), and a
// capped hand (`assist`, a share of its weight times its height) keeps its trunk upright (and, with what is left of it, on
// its heading); what that hand gives is reported.
// Its gains go by its own size (its centre of mass's height at rest), so a fox and a deer take the same options.
//
// Each step, for every creature in a world: drive(dt) (JS `move`), then the world's step, then follow(). Bodies of
// creatures sharing a world step together.

#include "dynamics/world.h"
#include "scene/creature/flesh.h"

#include <bromath/quat.h>
#include <bromath/vec.h>

#include <cstdint>
#include <string>
#include <vector>

namespace bro::scene::creature {

class CreatureRig;

struct BodyOptions {
    float mass = 6.0f;            // kg, all of it
    float stiffness = 12.0f;      // N m a radian of a leg joint, per kg of body (the spine 6x, neck and tail 0.3x); with
                                  // its motor, per kg of a creature 0.30 m high, as tall again as stiff again
    // With its motor, its joints held less hard by default: they hold its shape, its feet's pushes stand it, and held
    // at 12 they fought those pushes. Stopped from a walk, of 24 foxes 7 stayed up, its weight still drifting across
    // 15 cm/s on four feet and the ground pushing it on; at 6, 16. Fitted with the motor's own, 9.8 (at 6, over rough
    // land at 0.5 m/s 7-9 of 24 where 17-21).
    static constexpr float kMotorStiffness = 9.8f;
    float hold = 240.0f;          // Hz its joints hold together at (dynamics JointDesc::holdHertz)
    // (0.3: a fox trotting over rough land, 12% up, 5% across and 3 cm bumps, asks ~3 N m on the mean with peaks past its
    // 0.2 cap of 3.9: at 0.2 all of 8 fell in 3 s, at 0.3 none in 20 s.)
    float assist = 0.3f;          // the hand that keeps its trunk upright, at most: of its weight times its height (0: none)
    float stepGain = 1.0f;        // how far past their aim its feet are set down, of where it would come to rest
    // (With its motor, fitted with the rest: 0.82. Of 24 foxes walking 30 s on the flat at 0.7 m/s 22 stayed up, at 1 16.)
    static constexpr float kMotorStepGain = 0.82f;
    float friction = 1.0f;
    std::uint32_t layers = 2;     // the layers its bodies are on (they do not touch each other)
    std::uint32_t mask = 1;       // and touch
    std::vector<int> ride;        // bones with no body of their own: carried by their parent's (an ear)
    // Its motor blocks (creature_motor.h) in place of the balance above (no upright hand; assist is not used):
    bool motor = false;
    // (Its defaults were fitted together, on foxes walking with no hand over rough land, turning, and straight on the
    // flat: see creature_body.cpp, follow().)
    float legStiffness = 40.0f;   // a standing leg's spring, of its weight over its length (k L / (m g); running mammals ~10-20)
    float legDamping = 0.4f;      // of critical, for its share of the weight
    float pad = 2.82f;            // a paw's pad, each way fore and aft, of its thickness (0: its foot a point)
    float swingHz = 57.0f;        // swing: how quickly a swinging foot is drawn to its aim in the world (0: its joints only)
    float swingMost = 3.26f;      // swing: its pull at most this many times its leg's weight
    float follow = 0.985f;        // its rig follows its body across this much of the way each step, by its pace (v^2/(g h))
    float stance = 0.141f;        // its feet set this much further out to each side, of its height
    float runStiffness = 8.0f;    // running (trot on), its legs' spring instead: springs it bounces on, not struts
    float runSwingMost = 5.5f;    // running, its swing's pull at most this many times its leg's weight
    float righting = 0.54f;       // how quickly its trunk is turned back through its feet, of 9 rad/s, damped 0.78
    float stanceHip = 0.42f;      // walking, a standing leg's hip held this much as hard as its joints are (its pushes stand it)
    float steadyHead = 0.6f;     // walking, its neck and head held this much of the way in the world as its rig has them
    float hand = 0.0f;            // an upright hand, as `assist`: a measure only, of how far its blocks fall short
    float pace = 0.0f;            // its rig asked for its shortfall in pace, summed at this much of it a second (0: none; ~0.5)
    // A creature with no legs goes by its chain (a snake): a wave of side-to-side bends down it, tailward, as quick as
    // its speed asks, and the scales of its belly gripping across it and sliding along it.
    float wave = 0.5f;            // its bends' amplitude, radians each way at each joint
    float waves = 1.5f;           // how many waves along it at once
    float scales = 3.0f;          // its belly's grip across it, of each part's weight (its friction along it is `friction`)
};

class CreatureBody {
public:
    /// Built at the rig's pose as last posed. Bones with no flesh ride their parent's body.
    CreatureBody(CreatureRig& rig, dynamics::World& world, const std::vector<FleshPart>& parts, BodyOptions opts);

    /// Step the rig by dt and set the servos, the load and the balance for the world's coming step.
    void drive(CreatureRig& rig, dynamics::World& world, float dt);
    /// After the world's step: the rig follows the body, and the skin is posed from it. Its footfalls are its feet's
    /// contacts beginning and ending (a foot down when it presses the ground; lifted once it has not for 0.06 s).
    void follow(CreatureRig& rig, dynamics::World& world);
    /// Take its bodies out of the world.
    void remove(dynamics::World& world);

    /// Per bone, its body in the world (dynamics::kWorld: it rides its parent's).
    const std::vector<std::uint32_t>& bodies() const { return body_; }
    float mass() const { return total_; }
    /// m its centre of mass stands over its feet at rest: its size, which its gains are scaled by.
    float height() const { return h0_; }
    /// N m the upright hand gave last step, and on the mean since it was made.
    float assistNow() const { return assistNow_; }
    /// What its feet were asked for last step (force N, moment about its centre N m) and what the ground gave them.
    bromath::Vec3 askedForce() const { return askF_; }
    bromath::Vec3 askedMoment() const { return askM_; }
    /// With its motor: it is down (its trunk over 1 rad from upright as its rig has it), and limp.
    bool fallen() const { return fallen_; }
    bromath::Vec3 groundForce() const { return gotF_; }
    bromath::Vec3 groundMoment() const { return gotM_; }
    float assistMean() const { return assistN_ ? assistSum_ / static_cast<float>(assistN_) : 0.0f; }
    /// radians (world axis x angle) its trunk is turned from where its rig has it, last step.
    bromath::Vec3 trunkError() const { return trunkErr_; }
    /// N, the largest push it asked of the ground at one foot, last step (its weight is total x 9.81).
    float pushMost() const { return pushMost_; }
    /// How many times a swinging foot has pressed the ground before the middle of its swing was past (stumbles).
    int stumbles() const { return stumbles_; }
    /// With its motor: m/s its body goes along its heading (over 1 s), and what more than it is told its rig is asked.
    float pace() const { return paceV_; }
    float paceAdded() const { return paceI_; }
    /// With its motor: per leg, its spring's force along it (N; 0 lifted) and how much longer than it wants it is (m).
    const std::vector<float>& legForce() const { return legForce_; }
    const std::vector<float>& legStretch() const { return legStretch_; }
    /// With its motor: N m its righting gave through its standing legs last step, and on the mean.
    float rightingNow() const { return rightingNow_; }
    float rightingMean() const { return assistN_ ? rightingSum_ / static_cast<float>(assistN_) : 0.0f; }

private:
    struct Joint {
        std::uint32_t id = 0;
        int a = 0, b = 0;      // parent bone, bone
        int leg = -1;          // the leg it is in, or -1
        bool hinge = false;
        bool head = false;     // in its neck or head: ahead of its trunk, in no leg
        float hertz = 0.0f;
    };
    struct BoneTurn { bromath::Vec3 at{0, 0, 0}; bromath::Quat q{0, 0, 0, 1}; };

    /// The bone's turn and place as its body has it now (riders from their parent's), in the rig's terms.
    void bodyBones(dynamics::World& world, std::vector<BoneTurn>& out) const;
    bromath::Vec3 comOf(const std::vector<bromath::Vec3>& centres) const;
    void solvePushes(const std::vector<bromath::Vec3>& at, bromath::Vec3 c, bromath::Vec3 F, bromath::Vec3 M,
                     std::vector<bromath::Vec3>& out, const std::vector<bromath::Vec3>* base = nullptr) const;

    BodyOptions opts_;
    int bones_ = 0;
    std::vector<int> parent_;
    std::vector<std::uint32_t> body_;          // per bone, or kWorld
    std::vector<float> mass_, radius_, half_;   // per bone with a body
    std::vector<bromath::Vec3> centre0_;        // its body's centre, as built (world)
    std::vector<bromath::Quat> rot0_;           // its body's turn, as built
    std::vector<bromath::Vec3> at0_;            // its bone's place, as built
    std::vector<bromath::Quat> tg0_;            // its bone's turn, as built
    std::vector<std::vector<int>> below_;       // per bone: the bodied bones it carries, itself among them
    std::vector<int> foot_;                     // per leg: its last bone
    std::vector<int> legTop_;                   // per leg: its first bone (where it hangs from the trunk)
    std::vector<float> legLen_, legRest_;       // per leg: hip to foot bone last step, and at rest (m)
    std::vector<float> legForce_, legStretch_;  // per leg: its spring's readout, last step
    float rightingNow_ = 0.0f, rightingSum_ = 0.0f;
    std::vector<int> trunk_;                    // the root and the bones between it and the legs' roots
    std::vector<Joint> joints_;
    float total_ = 0.0f;
    float h0_ = 0.3f;     // m its centre of mass stands over the ground, at rest: its size
    float cap_ = 0.0f;    // N m the upright hand gives at most (assist x weight x h0)
    float jointMost_ = 400.0f;  // N m its servos turn with at most
    float rate_ = 1.0f;         // its rates (1/s), of the fitted fox's: sqrt(fitted height / its height)
    float sized_ = 1.0f;        // its height over the fitted fox's
    float inertia_[3][3] = {};   // kg m^2 about its centre of mass at rest, in its trunk bone's frame (diagonal, floored)
    bool started_ = false;
    bromath::Vec3 lastCom_{0, 0, 0}, lastWant_{0, 0, 0}, want_{0, 0, 0};
    bool haveWant_ = false;
    bromath::Quat lastQ_{0, 0, 0, 1};
    float assistNow_ = 0.0f, assistSum_ = 0.0f;
    bromath::Vec3 trunkErr_{0, 0, 0};
    bool fallen_ = false;  // with its motor: down (its trunk over 1 rad off upright); its legs push nothing
    std::vector<bromath::Vec3> footV_, footWant_;   // per leg, its foot's velocity and where its rig had it last step
    bromath::Vec3 askF_{0, 0, 0}, askM_{0, 0, 0}, gotF_{0, 0, 0}, gotM_{0, 0, 0};
    float pushMost_ = 0.0f;
    int stumbles_ = 0;
    float paceV_ = 0.0f, paceI_ = 0.0f;   // its pace along its heading (over 1 s), and what more its rig is asked (m/s)
    // Legless, its chain: per bone how far back along it (0 its front, 1 its back), its length (m), its wave's phase
    // (rad) and amplitude now (radians), and the ground's height where it was made.
    std::vector<float> chainAt_;
    float chainLong_ = 0.0f, wavePhase_ = 0.0f, waveNow_ = 0.0f, groundY_ = 0.0f;
    float lastDt_ = 0.0f;
    // Per leg, its foot on the ground as its contacts have it, the seconds since they last pressed, and how it went down
    // (m/s, up) before the last step: its footfalls.
    std::vector<char> footDown_;
    std::vector<float> footOff_;
    std::vector<float> footVy_;
    bool feetKnown_ = false;
    int trunkBone_ = 0;   // the trunk bone its turn is judged by: the one nearest its middle
    std::uint64_t assistN_ = 0;
};

} // namespace bro::scene::creature
