// creature_layers.cpp — what turns each bone before the legs are bent: the
// poses it is told to take (each eased to its weight, some swinging at their
// own rate), its gaze shared along the neck, the twitches it makes of itself,
// and (after the bones are placed) the springs that swing after the body.

#include "scene/creature/creature_math.h"
#include "scene/creature/creature_rig.h"

#include <cmath>

namespace bro::scene::creature {

void CreatureRig::easeLayers(float dt) {
    for (size_t p = 0; p < poseW_.size(); ++p) {
        const PoseDef& P = def_.poses[p];
        if (P.followGait >= 0 || P.followSpeed > 0.0f)
            poseTo_[p] = (P.followGait >= 0 ? gaitShare(P.followGait) : 1.0f)
                       * (P.followSpeed > 0.0f ? clamp01(speed_ / P.followSpeed) : 1.0f);
        poseW_[p] += (poseTo_[p] - poseW_[p]) * easeBy(poseEase_[p], dt);
        poseClock_[p] = P.clockCycle ? std::fmod(round_ * poseRate_[p], 1.0f)
                                     : std::fmod(poseClock_[p] + poseRate_[p] * dt, 1.0f);
    }
    const LookDef& L = def_.look;
    const float yawTo = std::clamp(lookYaw, -L.maxYaw, L.maxYaw), pitchTo = std::clamp(lookPitch, -L.maxPitch, L.maxPitch);
    const float e = easeBy(L.ease, dt);
    gazeYaw_ += (yawTo - gazeYaw_) * e;
    gazePitch_ += (pitchTo - gazePitch_) * e;
    const float g = easeBy(4.0f, dt);
    for (Foot& f : feet_) f.grounded += (f.groundedTo - f.grounded) * g;
}

float CreatureRig::twitchAt(const TwitchDef& tw) const {
    const float o = tw.seed, r = tw.rate, t = t_;
    return std::max(0.0f, std::sin(t * 0.9f * r + o) * std::sin(t * 2.3f * r + 2.0f * o) - 0.55f) * std::sin(t * 21.0f);
}

void CreatureRig::layerLocals() {
    const size_t n = def_.bones.size();
    for (size_t i = 0; i < n; ++i) {
        localRot_[i] = {0, 0, 0};
        gazeTurn_[i] = 0.0f;
        localOff_[i] = {0, 0, 0};
        localScale_[i] = {1, 1, 1};
    }
    for (size_t p = 0; p < def_.poses.size(); ++p) {
        const float w = poseW_[p];
        if (std::fabs(w) < 1e-4f) continue;
        const PoseDef& P = def_.poses[p];
        const float phase = 2.0f * kPi * poseClock_[p];
        for (const PoseBone& pb : P.bones) {
            const Vec3 s{std::sin(phase + pb.swingPhase.x), std::sin(phase + pb.swingPhase.y), std::sin(phase + pb.swingPhase.z)};
            localRot_[pb.bone] += (pb.rot + mulEach(pb.swing, s)) * w;
            localOff_[pb.bone] += pb.offset * w;
            if (pb.scaled) {
                const float k = clamp01(w);
                localScale_[pb.bone] = mulEach(localScale_[pb.bone], Vec3{mix(1.0f, pb.scale.x, k), mix(1.0f, pb.scale.y, k), mix(1.0f, pb.scale.z, k)});
            }
        }
    }
    const LookDef& L = def_.look;
    for (size_t k = 0; k < L.bones.size(); ++k) {
        // (Its yaw turns each joint about the body's up, however the neck is bent;
        // its pitch nods each about its own left. Running, its neck takes back
        // `headSteady` of its gait's pitch, its head carried level through it. Walking, it nods,
        // `headNod` down as its withers sink.)
        gazeTurn_[L.bones[k]] += L.share[k] * gazeYaw_;
        localRot_[L.bones[k]].x -= L.share[k] * (gazePitch_ + def_.headSteady * gaitPitch_ - def_.headNod * gaitNod_);
    }
    for (const TwitchDef& tw : def_.twitches) localRot_[tw.bone] += tw.amp * twitchAt(tw);
}

void CreatureRig::applySprings(int bone, float dt) {
    const SpringDef& S = def_.springs[springOf_[bone]];
    Spring& s = springs_[springOf_[bone]];
    const Vec3 base = at_[bone];
    const Vec3 arm = bromath::qrotate(turn_[bone], mulEach(scale_[bone], S.tip - def_.bones[bone].rest));
    const Vec3 T = base + arm;
    const float len = bromath::vlen(arm);
    // (A jump of its target further than a few arms' lengths, and faster than any
    // creature goes, is the creature put somewhere new, not moving: it starts over
    // there.)
    const bool moved = s.live && bromath::vlen(T - s.t) > std::max(4.0f * len, 40.0f * dt);
    if (!s.live || dt <= 0.0f || len < 1e-5f || moved) {
        if (dt > 0.0f || !s.live || moved) { s.p = T; s.v = {0, 0, 0}; s.t = T; s.live = true; }
        return;
    }
    // Its damping is of how it moves against its target, not through the air:
    // going steadily, a tail hangs as it does standing, and swings only as the
    // body starts, stops, turns and bounces. The air's drag is of how it moves
    // through the air: going steadily at v, it trails drag·v/stiffness behind.
    const int steps = std::max(1, static_cast<int>(std::ceil(dt * 120.0f)));
    const float h = dt / static_cast<float>(steps);
    const Vec3 from = s.t, vT = (T - from) * (1.0f / dt);
    for (int i = 0; i < steps; ++i) {
        // (Pulled to where its target is now, not to where it will be at the step's
        // end: that is a pull forward of stiffness·v·h, which grows with speed.)
        const Vec3 now = from + vT * (h * static_cast<float>(i)), Ti = from + vT * (h * static_cast<float>(i + 1));
        s.v += ((now - s.p) * S.stiffness + Vec3{0, -S.gravity, 0} - s.v * S.drag) * h;
        s.v = vT + (s.v - vT) * std::exp(-S.damping * h);
        s.p += s.v * h;
        // (Its root goes along with its target: held about where the root ends up,
        // a body going further in a frame than the bone is long would throw it.)
        const Vec3 root = Ti - arm;
        const Vec3 r = s.p - root;
        const float l = bromath::vlen(r);
        if (l > 1e-6f) s.p = root + r * (len / l);
        if (S.most > 0.0f) {
            // Its stop: what it swings past `most` is taken off, and its way on with it.
            const Vec3 a = arm * (1.0f / len), u = (s.p - root) * (1.0f / len);
            const bool oneWay = bromath::vlen(S.toward) > 1e-6f;
            Vec3 n = oneWay ? bromath::qrotate(turn_[bone], S.toward) : u;
            n = n - a * bromath::vdot(n, a);
            const float nl = bromath::vlen(n);
            if (nl > 1e-6f) {
                n = n * (1.0f / nl);
                const float along = bromath::vdot(u, a), c = bromath::vdot(u, n), stop = std::sin(std::min(S.most, 1.5707f));
                if (c > stop || (along < 0.0f && c > 0.0f)) {
                    const Vec3 side = u - a * along - n * c;
                    Vec3 to = a * std::sqrt(std::max(0.0f, 1.0f - stop * stop - bromath::vdot(side, side))) + n * stop + side;
                    s.p = root + to * (len / bromath::vlen(to));
                    const float on = bromath::vdot(s.v - vT, n);
                    if (on > 0.0f) s.v = s.v - n * on;
                }
            }
        }
    }
    s.t = T;
    turn_[bone] = qmul(bromath::qfromTo(arm, s.p - base), turn_[bone]);
}

} // namespace bro::scene::creature
