#pragma once

// Small helpers the creature rig shares.

#include <bromath/quat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <cmath>

namespace bro::scene::creature {

using bromath::Quat;
using bromath::Vec3;
using bromath::qmul;

inline constexpr Vec3 kLeft{1, 0, 0}, kUp{0, 1, 0}, kFore{0, 0, 1};
inline constexpr float kPi = 3.14159265358979f;

inline Quat about(Vec3 axis, float a) { return bromath::qaxisAngle(axis, a); }

/// A bone's turn from its angles: about y, then x, then z (turn, nod, roll).
inline Quat eulerTurn(Vec3 r) { return qmul(about(kUp, r.y), qmul(about(kLeft, r.x), about(kFore, r.z))); }

inline Vec3 mulEach(Vec3 a, Vec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float mix(float a, float b, float t) { return a + (b - a) * t; }

/// 0 at a, 1 at b, smoothly between (either way round).
inline float smooth(float a, float b, float x) {
    if (a == b) return x < a ? 0.0f : 1.0f;
    float t = clamp01((x - a) / (b - a));
    return t * t * (3.0f - 2.0f * t);
}

inline float wrapPi(float a) {
    a = std::fmod(a + kPi, 2.0f * kPi);
    if (a < 0.0f) a += 2.0f * kPi;
    return a - kPi;
}

/// How far to go toward a target this step, easing at `rate` 1/s.
inline float easeBy(float rate, float dt) { return rate <= 0.0f ? 1.0f : 1.0f - std::exp(-rate * dt); }

} // namespace bro::scene::creature
