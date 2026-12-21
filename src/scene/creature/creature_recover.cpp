// creature_recover.cpp — Recover, a CreatureBody's block for when its others could not keep it up. Down (its trunk over
// 1 rad from upright as its rig has it), it goes limp and lies; once still, it folds its legs under it, rolls itself
// onto its belly, and rises on its legs as its tone comes back. Its rig is held where it is till it is up.
// (Not righting through its feet with its legs stood out stiff: those legs were struts against the ground, and 53 N m
// on a fox's trunk did not stir it; snapped back to its tone at once it was thrown 20 m.)

#include "scene/creature/creature_body.h"

#include "dynamics/world.h"
#include "scene/creature/creature_math.h"
#include "scene/creature/creature_rig.h"

#include <algorithm>
#include <cmath>

namespace bro::scene::creature {

using bromath::qinverse;
using bromath::qrotate;
using bromath::vdot;
using bromath::vlen;

namespace {
constexpr float kG = 9.81f;
float toward(float now, float to, float rate, float dt) {
    return now + std::clamp(to - now, -rate * dt, rate * dt);
}
}  // namespace

// Its rig set again where its body is and as it heads, its feet under it: as it starts to rise, and again once its legs
// are straight. (Stopped, its rig does not follow it across: risen with its feet set where it stood before it was
// knocked down, it tipped over again; set only as it began to rise, a deer stood 0.13 rad off and rolled over.)
// (As it heads: its rig's way forward carried as its trunk is turned from its rig's now.)
void CreatureBody::placeUnder(CreatureRig& rig, Quat qErr) {
    const float going = rig.going, turn = rig.turn;
    const Vec3 fwd = qrotate(qinverse(qErr), Vec3{std::sin(rig.yaw()), 0.0f, std::cos(rig.yaw())});
    rig.place(rig.x() + lastCom_.x - want_.x, rig.z() + lastCom_.z - want_.z, std::atan2(fwd.x, fwd.z));
    rig.going = going;
    rig.turn = turn;
}

void CreatureBody::recover(dynamics::World& world, CreatureRig& rig, Quat qErr, Vec3 vel, Vec3 spin, float dt) {
    // How far its trunk is tipped from upright as its rig has it, whichever way it faces: its up (what its rig's turn
    // takes to straight up) against straight up. (Taken from the turn's parts across instead, a deer down and turned
    // 1.8 rad from its rig's heading was rolled about the wrong way, reared, and never got up.)
    const Vec3 upB = qrotate(qinverse(qErr), kUp);
    const float off = std::acos(std::clamp(upB.y, -1.0f, 1.0f));
    getUpNow_ = 0.0f;
    // (With no legs it lies on its length whichever way it turns: nothing to get up on.)
    if (foot_.empty()) { fallen_ = off > 1.0f; return; }
    const float sway = std::sqrt(kG * h0_);
    const bool still = vlen(vel) < 0.15f * sway && vlen(spin) < 1.0f;
    phaseFor_ += dt;
    auto go = [&](Phase p) { phaseFor_ = 0.0f; stillFor_ = 0.0f; phase_ = p; };
    switch (phase_) {
    case Phase::Up:
        if (off > 1.0f) { ++falls_; go(Phase::Down); }
        break;
    case Phase::Down:
        // Limp (a fifth of its tone: what holds its shape, no more), and its legs drawn in as it lies.
        tone_ = toward(tone_, 0.2f, 4.0f, dt);
        tuck_ = toward(tuck_, 1.0f, 1.5f, dt);
        stillFor_ = still ? stillFor_ + dt : 0.0f;
        // (Still for 0.5 s, or down 2.5 s: lying on its back with its legs drawn in, a deer rocked on its round trunk
        // and never lay still.)
        if (opts_.getUp > 0.0f && tuck_ > 0.95f && (stillFor_ > 0.5f || phaseFor_ > 2.5f)) go(Phase::Roll);
        break;
    case Phase::Roll:
        tone_ = toward(tone_, 0.5f, 1.0f, dt);
        // (On its belly: lying so, a deer's folded legs prop it 0.29 rad off how it stands.)
        stillFor_ = (off < 0.5f && still) ? stillFor_ + dt : 0.0f;
        if (stillFor_ > 0.3f) {
            placeUnder(rig, qErr);
            go(Phase::Rise);
        }
        // (Rolled over and over for 4 s, it lies again and tries afresh.)
        else if (phaseFor_ > 4.0f) go(Phase::Down);
        break;
    case Phase::Rise:
        tone_ = toward(tone_, 1.0f, 1.0f, dt);
        // (Its legs straighten while it is level, and wait while it leans: straightened on regardless, of 8 foxes 1
        // stood, the rest tipping over as they came up.)
        if (off < 0.4f && tuck_ > 0.0f) {
            tuck_ = toward(tuck_, 0.0f, 1.0f, dt);
            if (tuck_ <= 0.0f) placeUnder(rig, qErr);
        }
        // (Up once it has stood level and still for half a second: let go leaning 0.2 rad, a deer rolled over again.
        // Or after 6 s, as it is.)
        stillFor_ = (tuck_ <= 0.0f && tone_ >= 1.0f && off < 0.15f && still) ? stillFor_ + dt : 0.0f;
        if (off > 1.0f) { ++falls_; go(Phase::Down); }
        else if (stillFor_ > 0.5f || phaseFor_ > 6.0f) { ++getUps_; go(Phase::Up); }
        break;
    }
    fallen_ = phase_ == Phase::Down || phase_ == Phase::Roll;
    rig.held = phase_ != Phase::Up;
    if (phase_ != Phase::Up || tuck_ > 0.0f)
        for (size_t l = 0; l < legRest_.size(); ++l) rig.setFootRaise(static_cast<int>(l), tuck_ * 0.7f * legRest_[l]);

    // Rolling: its trunk turned toward upright by the shortest way (roll on its side, pitch on its back), at most
    // `getUp` of half its weight times its height, against how fast it already turns that way.
    // Rising, it holds itself so as its legs come out under it, less as they straighten. (Let go once on its belly, of
    // 8 foxes rising 1 stood: it tipped back over before its legs stood under it.)
    if ((phase_ != Phase::Roll && phase_ != Phase::Rise) || trunk_.empty()) return;
    const float hold = 1.0f;
    const Vec3 n = bromath::vcross(upB, kUp);
    const float nl = vlen(n);
    if (nl < 1e-4f) return;
    const Vec3 dir = n * (1.0f / nl);
    const float cap = hold * opts_.getUp * 0.5f * total_ * kG * h0_;
    const float rate = std::sqrt(kG / h0_);
    const float t = std::clamp(cap * std::min(1.0f, off / 0.5f) - cap * vdot(spin, dir) / rate, -cap, cap);
    float tt[3] = {dir.x * t / static_cast<float>(trunk_.size()), dir.y * t / static_cast<float>(trunk_.size()),
                   dir.z * t / static_cast<float>(trunk_.size())};
    for (int b : trunk_) world.applyTorque(body_[b], tt);
    getUpNow_ = t;
}

}  // namespace bro::scene::creature
