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
    // (A foot points where it was set down to point while its body turns over it, as far as an ankle
    // twists: turned with its body, every foot span where it stood, a horse's toes 7 cm round a walked bend.)
    const Quat twist = about(kUp, drive == Drive::Free ? 0.0f : std::clamp(wrapPi(f.yaw - yaw_), -0.6f, 0.6f));
    const Vec3 across = bromath::qrotate(twist, left);
    Vec3 rest[4];
    for (size_t k = 0; k < n; ++k) rest[k] = def_.bones[B[k]].rest;
    Vec3 hip = at_[B[0]];
    Vec3 T{f.at.x, f.at.y + rest[n - 1].y + f.lift + f.raise, f.at.z};
    if (drive == Drive::Free) T.y = high_ + rest[n - 1].y + f.raise;

    const float l1 = bromath::vlen(rest[1] - rest[0]), l2 = bromath::vlen(rest[2] - rest[1]);
    // Its ankle's place for a foot's joint at `at`: a hoofed leg's cannon leaned with the leg and
    // folded as it lifts.
    auto ankleFor = [&](Vec3 at) {
        if (n != 4) return at;
        const Vec3 cannon = rest[3] - rest[2];
        const float lean = angleAbout(bromath::qrotate(body, rest[3] - rest[0]), at - hip, left);
        return at - bromath::qrotate(about(left, lean * L.lean + f.fold * L.fold), bromath::qrotate(body, cannon));
    };
    // A standing foot behind its root and past reach rolls over its toe: its heel lifts, its
    // ankle rising and coming forward about its toe, which stays where it stands, as a hoof
    // breaks over or a paw's heel comes up; rolled as far as it goes and still past reach, its
    // gait lifts it (creature_gait.cpp). (Without it, a trotting horse's legs reached the ends
    // of their stances only as its body was let down for them: it trotted 8 cm crouched.)
    // (As far as the leg as solved is past reach, its cannon leaned, not its bones laid
    // straight. Lifted, it rolls back over some 80 ms of its swing: let go at once, its ankle
    // dropped 9 cm in a step. Rising, a radian for each of its ankle's heights past reach, over
    // 40 ms: twice that over 20 ms, a trotting hind's ankle jumped 4.5 cm in a 60th of a second.)
    if (drive != Drive::Free && n >= 3) {
        const float h = rest[n - 1].y;
        // (Lifted, held through the first quarter of its swing, its heel up as its toe leaves the
        // ground: let go as it lifted, a trotting fore's ankle fell back behind its swing, past
        // reach, and its knee snapped 1 cm.)
        float rollTo = f.lifted && f.swingS < 0.25f ? f.roll : 0.0f;
        if (!f.lifted && h > 1e-3f && bromath::vdot(T - hip, bromath::qrotate(body, kFore)) < 0.0f)
            rollTo = std::clamp((bromath::vlen(ankleFor(T) - hip) - (l1 + l2)) / h, 0.0f, kMaxRoll);
        f.roll = dt <= 0.0f ? rollTo : f.roll + (rollTo - f.roll) * std::min(1.0f, dt / (rollTo > f.roll ? 0.04f : 0.15f));
        if (f.roll > 1e-4f) {
            // (Its toe as its foot is turned before it rolls, so its foot's bone, rolled, has it there.)
            const Quat foot = qmul(twist, qmul(about(left, -(pitch_ + lean_ + tilt) * L.footLevel + f.fold * L.footFold), body));
            const Vec3 toe = T + bromath::qrotate(foot, toeOf(leg));
            T = toe + bromath::qrotate(about(across, f.roll), T - toe);
        }
    }
    const float roll = f.roll;
    Vec3 T2 = ankleFor(T);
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
        // (For what its root's slide does not reach, less 40% of that kept for the let-down's
        // lag: let down for all of it, a fore stood upright under its shoulder pulled its body
        // down every stride, a horse trotting crouched; for no more than the slide's reach, a
        // foot set down stretched floated 2 cm as the body came down to it.)
        if (!f.lifted) reachShort_ = std::max(reachShort_, std::max(0.0f, over - 0.6f * L.slide) * f.grounded * (1.0f - leaving));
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
    ik[n - 1] = qmul(twist, qmul(about(left, -(pitch_ + lean_ + tilt) * L.footLevel + f.fold * L.footFold + roll), body));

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
