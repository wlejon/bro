#pragma once

// What a creature is made of, as its rig reads it: its bones where they stand
// at rest, its legs and the gaits it goes in, the poses it can take, what it
// looks with, and what swings or twitches of itself. Parsed once from JS
// (bronze_host/native_creature_def.cpp) and kept by CreatureRig.
//
// Conventions: model space has +Z the creature's way, +Y up, +X its left, and
// its feet on y = 0. A bone rests where `rest` says and turns about there; its
// rest orientation is the model's, so a pose's angles are about the model's
// axes carried down the hierarchy (x: nod, y: turn, z: roll).

#include <bromath/vec.h>

#include <string>
#include <vector>

namespace bro::scene::creature {

using bromath::Vec3;

struct BoneDef {
    std::string name;
    Vec3 rest{0, 0, 0};
    int parent = -1;   // parent before child; -1 at the root
};

/// A leg: its bones from where it hangs to its foot. With three bones it has
/// two segments (hip, knee, foot), with four three (a hoofed leg's upper,
/// lower and cannon, then its hoof). The last bone is the foot: its rest point
/// is set down on the ground, at its rest height, wherever the leg steps.
/// The knee bends the way it bends at rest.
struct LegDef {
    std::vector<int> bones;
    float lean = 0.0f;   // three segments: how far the cannon leans with the leg
    float fold = 0.0f;   // how far the cannon folds as the foot is lifted (+: hoof back)
    float footFold = 0.9f;  // how far the foot follows that fold
    float footLevel = 0.9f; // how much of the body's pitch the foot undoes
    float slide = 0.0f;     // m its root may slide toward a foot past its reach (a shoulder blade's travel)
    float out = 0.0f;       // m wider its foot is set down at a gait whose feet are down 40% of the time or less (none at 60%): a hind beside its fore's print
};

/// A way of going: full at `speed` (m/s), coming in from `from`. Each leg
/// lifts at its own `phases[i]` of the cycle and stays down for `duty` of it.
struct GaitDef {
    std::string name;
    float speed = 0.0f;
    float from = 0.0f;
    float duty = 0.6f;
    std::vector<float> phases;
    float lift = 0.08f;      // m the foot rises at the top of its swing
    float fold = 1.0f;       // scales each leg's fold
    float bob = 0.0f;        // m the body rises and falls, twice a cycle
    float stride[2] = {0.8f, 0.2f};  // a stride's length: a + b * speed (m)
};

/// One bone's share of a pose: turned by `rot` (radians about x, y, z), and
/// swung by `swing` at the pose's rate (each axis sin(2 pi phase + swingPhase)).
/// `offset` moves it (m, in its parent's frame); `scale` sizes it.
struct PoseBone {
    int bone = 0;
    Vec3 rot{0, 0, 0};
    Vec3 swing{0, 0, 0};
    Vec3 swingPhase{0, 0, 0};
    Vec3 offset{0, 0, 0};
    Vec3 scale{1, 1, 1};
    bool scaled = false;
};

struct PoseDef {
    std::string name;
    std::vector<PoseBone> bones;
    float rate = 0.0f;     // Hz its swing goes at (swings a gait cycle, with clockCycle)
    float ease = 3.0f;     // 1/s its weight comes to what it is set to
    float weight = 0.0f;   // weight to begin with
    int followGait = -1;   // >= 0: its weight is how much that gait is in use
    float followSpeed = 0; // > 0: its weight is speed / followSpeed (to 1); with followGait, times that
    bool clockCycle = false;  // its swing keeps time with the gait's cycle
};

/// What it looks with: the bones the turn of its gaze is shared out among.
struct LookDef {
    std::vector<int> bones;
    std::vector<float> share;   // per bone; of yaw and of pitch alike
    float maxYaw = 1.4f, maxPitch = 0.8f;
    float ease = 3.0f;
};

/// A bone that swings after the body: its tip lags where the bone would put
/// it, pulled back by `stiffness` (1/s^2), slowed by `damping` (1/s), and let
/// down by `gravity` (m/s^2); `drag` (1/s) is the air's hold on it, so that
/// going on it trails behind (hair streams out the faster it goes). `most`
/// (radians, 0: no stop) is as far as it swings from where the bone would put
/// it; with `toward` (model space) only that way: a tail stops at the rump
/// and still flies up behind.
struct SpringDef {
    int bone = 0;
    Vec3 tip{0, 0, 0};   // model-space rest point it swings by
    float stiffness = 120.0f;
    float damping = 9.0f;
    float gravity = 0.0f;
    float drag = 0.0f;
    float most = 0.0f;
    Vec3 toward{0, 0, 0};
};

/// A bone that twitches of itself now and then: an ear's flick, a tail's.
struct TwitchDef {
    int bone = 0;
    Vec3 amp{0, 0, 0};   // radians about x, y, z at the height of a twitch
    float rate = 1.0f;
    float seed = 0.0f;
};

struct CreatureDef {
    std::vector<BoneDef> bones;
    int root = 0;
    std::vector<LegDef> legs;
    std::vector<GaitDef> gaits;     // sorted by speed
    std::vector<PoseDef> poses;
    LookDef look;
    std::vector<SpringDef> springs;
    std::vector<TwitchDef> twitches;
    float accel = 3.5f;        // m/s^2 its speed changes by
    float pitchFollow = 0.9f;  // how much of the ground's slope it leans with
    float rollFollow = 0.4f;
    float bodyEase = 7.0f;     // 1/s its height and lean follow the ground
    float sink = 0.012f;       // m it stands into the ground
    float dip = 0.05f;         // m at most it lowers itself by for its legs to reach
    float pitchGyration = 0.0f; // running, its trunk's radius of gyration for the span of its feet; 0, its pushes do not pitch it
    float foreLoad = 0.5f;      // the share of its weight its feet ahead of their middle bear (a horse's 0.58)
    float headSteady = 0.0f;    // how much of its gait's pitch its neck (its look's bones) takes back, its head kept level
    float headNod = 0.0f;       // walking, how far (radians) its neck nods down as its withers sink between its fores' strides
    float farDistance = 90.0f; // m past which, standing, it is posed every farEvery steps
    int farEvery = 4;
};

/// Index of a bone by name, or -1.
inline int findBone(const CreatureDef& d, const std::string& name) {
    for (size_t i = 0; i < d.bones.size(); ++i)
        if (d.bones[i].name == name) return static_cast<int>(i);
    return -1;
}

} // namespace bro::scene::creature
