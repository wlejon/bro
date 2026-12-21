#include "scene/creature/creature_motor.h"

#include <algorithm>
#include <cmath>

namespace bro::scene::creature::motor {

using bromath::Vec3;
using bromath::vlen;

LegSpringOut legSpring(const LegSpringIn& in) {
    LegSpringOut out;
    const Vec3 d = in.hip - in.foot;
    const float L = vlen(d);
    if (L < 1e-4f) return out;
    const Vec3 u = d * (1.0f / L);
    out.stretch = L - in.want;
    // (It holds straight up: along a leaning leg its push would lean with it and, the body drifting off its feet, push
    // it further off. Where it is pushed across is posture's.)
    out.force = std::max(0.0f, in.share - (in.k * out.stretch + in.c * in.rate) * std::max(0.33f, u.y));
    out.push = bromath::Vec3{0.0f, out.force, 0.0f};
    return out;
}

}  // namespace bro::scene::creature::motor
