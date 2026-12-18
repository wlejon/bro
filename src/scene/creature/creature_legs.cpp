// creature_legs.cpp — each leg bent to reach its foot. A two-segment leg is
// solved outright; a three-segment (hoofed) one first leans its cannon with
// the leg and folds it as the foot is lifted, then solves the two above. The
// knee bends the way it bends at rest: the pole is where the rest knee lies
// off the line from hip to ankle, carried by the body.

#include "scene/creature/creature_math.h"
#include "scene/creature/creature_rig.h"

#include <cmath>

namespace bro::scene::creature {

namespace {

Vec3 restPole(Vec3 r0, Vec3 r1, Vec3 r2) {
    const Vec3 line = r2 - r0;
    const float l2 = bromath::vlen2(line);
    Vec3 pole = r1 - r0;
    if (l2 > 1e-12f) pole = pole - line * (bromath::vdot(pole, line) / l2);
    return bromath::vlen2(pole) > 1e-10f ? bromath::vnorm(pole) : kFore;
}

// Signed angle from a to b about axis (both taken in the plane square to it).
float angleAbout(Vec3 a, Vec3 b, Vec3 axis) {
    a = a - axis * bromath::vdot(a, axis);
    b = b - axis * bromath::vdot(b, axis);
    return std::atan2(bromath::vdot(bromath::vcross(a, b), axis), bromath::vdot(a, b));
}

}  // namespace

void CreatureRig::solveLeg(int leg, float dt) {
    const LegDef& L = def_.legs[leg];
    const auto& B = L.bones;
    const size_t n = B.size();
    Foot& f = feet_[leg];
    if (f.grounded <= 0.001f) return;   // the poses have it

    const Quat body = bodyTurn();
    const Vec3 left = bromath::qrotate(body, kLeft);
    Vec3 rest[4];
    for (size_t k = 0; k < n; ++k) rest[k] = def_.bones[B[k]].rest;
    Vec3 hip = at_[B[0]];
    Vec3 T{f.at.x, f.at.y + rest[n - 1].y + f.lift + f.raise, f.at.z};
    if (drive == Drive::Free) T.y = high_ + rest[n - 1].y + f.raise;

    Vec3 T2 = T;
    if (n == 4) {
        const Vec3 cannon = rest[3] - rest[2];
        const float lean = angleAbout(bromath::qrotate(body, rest[3] - rest[0]), T - hip, left);
        const Vec3 dir = bromath::qrotate(about(left, lean * L.lean + f.fold * L.fold), bromath::qrotate(body, cannon));
        T2 = T - dir;
    }
    const float l1 = bromath::vlen(rest[1] - rest[0]), l2 = bromath::vlen(rest[2] - rest[1]);
    Vec3 v = T2 - hip;
    float d0 = std::max(1e-5f, bromath::vlen(v));
    const Vec3 dir = v / d0;
    const float over = d0 - (l1 + l2 - 1e-3f);
    f.stretch = over - L.slide;  // (less than 0: slack)
    if (over > 0.0f) {
        // Past its reach: the body is let down for it next step, and its root slides toward it now.
        // (A foot at the end of its stance, about to lift, does not pull its body down to it:
        // legs only push, and it is gone a moment later; nor one just set down. Its last 15% or
        // 25 ms, whichever is longer: a short stance's 15% is too little time for the dip to keep
        // out of. Walking as running: a walking foot's pull let go the moment it lifted, its
        // body's let-down sprang back, a jolt of 2 g twice a stride.)
        const float endFrom = 1.0f - std::max(0.15f, f.stanceDur > 0.0f ? 0.025f / f.stanceDur : 0.15f);
        const float leaving = std::max(smooth(endFrom, 1.0f, f.stanceU), smooth(0.12f, 0.0f, f.stanceU) * (f.stanceU > 0.0f ? 1.0f : 0.0f));
        if (!f.lifted) reachShort_ = std::max(reachShort_, over * f.grounded * (1.0f - leaving));
    }
    // (Its root slides as far as it is stretched past reach, at once; it slides back over a tenth
    // of a second, not the moment the foot lifts: given back all at once, a walking horse's
    // withers dropped 2 mm in a frame as each fore lifted, a notch twice a stride.)
    const float want = over > 0.0f ? std::min(L.slide, over) : 0.0f;
    f.slid = want >= f.slid || dt <= 0.0f ? want : f.slid + (want - f.slid) * std::min(1.0f, dt / 0.1f);
    if (f.slid > 0.0f) {
        hip = hip + dir * f.slid;
        at_[B[0]] = hip;
        d0 -= f.slid;
    }
    // (The last of its reach comes softly: near straight, the knee's place
    // swings far for a little more reach, so the reach eases toward full
    // and the ankle falls a few millimetres short rather than the knee snap.)
    const float full = l1 + l2 - 1e-3f, soft = 0.03f * (l1 + l2), from = full - soft;
    const float reach = d0 > from ? from + soft * (1.0f - std::exp(-(d0 - from) / soft)) : d0;
    const float d = std::clamp(reach, std::fabs(l1 - l2) + 1e-3f, full);
    if (d0 != d) {
        // Out of reach (or folded past itself): the ankle comes as near as it can.
        const Vec3 shift = dir * (d0 - d);
        T2 = T2 - shift;
        T = T - shift;
    }
    const Vec3 pole = bromath::qrotate(body, restPole(rest[0], rest[1], rest[2]));
    Vec3 bend = pole - dir * bromath::vdot(pole, dir);
    bend = bromath::vlen2(bend) > 1e-10f ? bromath::vnorm(bend) : bromath::vperpendicular(dir);
    const float a = (l1 * l1 - l2 * l2 + d * d) / (2.0f * d);
    const float h = std::sqrt(std::max(0.0f, l1 * l1 - a * a));
    const Vec3 knee = hip + dir * a + bend * h;

    Quat ik[4];
    ik[0] = qmul(bromath::qfromTo(bromath::qrotate(body, rest[1] - rest[0]), knee - hip), body);
    ik[1] = qmul(bromath::qfromTo(bromath::qrotate(body, rest[2] - rest[1]), T2 - knee), body);
    if (n == 4) ik[2] = qmul(bromath::qfromTo(bromath::qrotate(body, rest[3] - rest[2]), T - T2), body);
    // The foot: level with the ground more than with the body, and folding as it lifts.
    ik[n - 1] = qmul(about(left, -(pitch_ + lean_ + tilt) * L.footLevel + f.fold * L.footFold), body);

    const float g = f.grounded;
    for (size_t k = 0; k < n; ++k) {
        const int b = B[k];
        turn_[b] = g >= 0.999f ? ik[k] : bromath::qslerp(turn_[b], ik[k], g);
        if (k > 0) {
            const int p = B[k - 1];
            at_[b] = at_[p] + bromath::qrotate(turn_[p], mulEach(scale_[p], rest[k] - rest[k - 1]));
        }
    }
}

} // namespace bro::scene::creature
