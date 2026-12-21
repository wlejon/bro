#pragma once

// The motor blocks of a creature with weight (CreatureBody with `motor` on): small automatic systems, each with one job,
// as an animal has them. Each block here is a pure function of what it senses; CreatureBody wires them to its bones.
//
// Leg spring: a standing leg is a strut from its hip to its foot. It carries its share of the weight and springs toward
// the length its rig's shape gives it now (so the body bobs as the shape says, and gives under a load), damped.

#include <bromath/vec.h>

namespace bro::scene::creature::motor {

struct LegSpringIn {
    bromath::Vec3 hip{0, 0, 0};     // where the leg hangs from the body, now
    bromath::Vec3 foot{0, 0, 0};    // its foot's bone, now
    float want = 0.0f;              // m, the length the rig's shape gives it now
    float rate = 0.0f;              // m/s its length changes at (lengthening +)
    float share = 0.0f;             // N of the weight it carries (straight up)
    float k = 0.0f;                 // N/m
    float c = 0.0f;                 // N s/m
};

struct LegSpringOut {
    bromath::Vec3 push{0, 0, 0};    // N, the ground's push on the foot (along the leg; never a pull)
    float stretch = 0.0f;           // m it is longer than it wants to be (- when compressed)
    float force = 0.0f;             // N along it
};

LegSpringOut legSpring(const LegSpringIn& in);

}  // namespace bro::scene::creature::motor
