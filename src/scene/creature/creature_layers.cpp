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
        if (P.followGait >= 0) poseTo_[p] = gaitShare(P.followGait);
        else if (P.followSpeed > 0.0f) poseTo_[p] = clamp01(speed_ / P.followSpeed);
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
        // its pitch nods each about its own left.)
        gazeTurn_[L.bones[k]] += L.share[k] * gazeYaw_;
        localRot_[L.bones[k]].x -= L.share[k] * gazePitch_;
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
    if (!s.live || dt <= 0.0f || len < 1e-5f) {
        if (dt > 0.0f || !s.live) { s.p = T; s.v = {0, 0, 0}; s.live = true; }
        return;
    }
    const int steps = std::max(1, static_cast<int>(std::ceil(dt * 120.0f)));
    const float h = dt / static_cast<float>(steps);
    for (int i = 0; i < steps; ++i) {
        s.v += ((T - s.p) * S.stiffness + Vec3{0, -S.gravity, 0}) * h;
        s.v *= std::exp(-S.damping * h);
        s.p += s.v * h;
        const Vec3 r = s.p - base;
        const float l = bromath::vlen(r);
        if (l > 1e-6f) s.p = base + r * (len / l);
    }
    turn_[bone] = qmul(bromath::qfromTo(arm, s.p - base), turn_[bone]);
}

} // namespace bro::scene::creature
