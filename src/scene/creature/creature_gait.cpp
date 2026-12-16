// creature_gait.cpp — how a creature goes: its speed and its turn, its feet
// set down and lifted as its gait has them, and its body over them.

#include "scene/creature/creature_math.h"
#include "scene/creature/creature_rig.h"

#include <cmath>

namespace bro::scene::creature {

float CreatureRig::groundAt(float x, float z) const {
    float y = 0.0f;
    if (ground_ && ground_->heightAt(x, z, y)) return y;
    return 0.0f;
}

Vec3 CreatureRig::under(int leg, float ahead, float turnAhead) const {
    const Vec3 r = def_.bones[def_.legs[leg].bones.back()].rest;
    const float mid = yaw_ + 0.5f * turnAhead, yaw = yaw_ + turnAhead;
    const float ox = x_ + ahead * std::sin(mid), oz = z_ + ahead * std::cos(mid);
    const float s = std::sin(yaw), c = std::cos(yaw);
    const float x = ox + r.x * c + r.z * s, z = oz - r.x * s + r.z * c;
    return {x, groundAt(x, z), z};
}

void CreatureRig::move(float dt) {
    if (lastDrive_ == Drive::Free) {
        // Come down: each foot where it lands, under it.
        for (size_t l = 0; l < feet_.size(); ++l) {
            Foot& f = feet_[l];
            f.at = f.from = under(static_cast<int>(l), 0.0f, 0.0f);
            f.lifted = false;
            f.lift = 0.0f;
            footfalls_.push_back({static_cast<int>(l), 1, f.at, speed_});
        }
        lastDrive_ = Drive::Walk;
    }
    const float most = def_.accel * dt;
    speed_ += std::clamp(going - speed_, -most, most);
    yaw_ = wrapPi(yaw_ + turn * dt);
    x_ += speed_ * std::sin(yaw_) * dt;
    z_ += speed_ * std::cos(yaw_) * dt;
}

void CreatureRig::stepFeet(float dt) {
    if (def_.legs.empty()) return;
    const auto& G = def_.gaits;
    // Which two gaits it is between, and how far on.
    int lo = 0, hi = 0;
    float k = 0.0f;
    for (size_t i = 1; i < G.size(); ++i) {
        float w = smooth(G[i].from, G[i].speed, speed_);
        if (w <= 0.0f) break;
        if (w >= 1.0f) { lo = hi = static_cast<int>(i); k = 0.0f; continue; }
        lo = static_cast<int>(i) - 1; hi = static_cast<int>(i); k = w;
    }
    if (lo != gaitLo_ || hi != gaitHi_) {
        // Into another pair: carry how far it was into the faster one.
        if (hi == gaitLo_) gaitK_ = 1.0f - gaitK_;
        else if (lo == gaitHi_) gaitK_ = 0.0f;
        gaitLo_ = lo; gaitHi_ = hi;
    }
    gaitK_ += (k - gaitK_) * std::min(1.0f, 4.0f * dt);
    const GaitDef& a = G[gaitLo_];
    const GaitDef& b = G[gaitHi_];
    const float K = gaitK_;
    const float len = std::max(0.05f, mix(a.stride[0] + a.stride[1] * speed_, b.stride[0] + b.stride[1] * speed_, K));
    float astray = 0.0f;
    bool anyLifted = false;
    for (size_t l = 0; l < feet_.size(); ++l) {
        Vec3 u = under(static_cast<int>(l), 0.0f, 0.0f);
        astray = std::max(astray, std::hypot(u.x - feet_[l].at.x, u.z - feet_[l].at.z));
        anyLifted = anyLifted || feet_[l].lifted;
    }
    const float rate = speed_ > 0.08f ? std::max(0.5f, speed_ / len)
                     : (astray > 0.08f * a.stride[0] || anyLifted) ? 0.6f : 0.0f;
    const float duty = mix(a.duty, b.duty, K);
    const std::vector<float>& phases = K > 0.5f ? b.phases : a.phases;
    if (rate > 0.0f && wasStill_ && !anyLifted) {
        // Setting off: the foot left farthest behind lifts first.
        const float fx = std::sin(yaw_), fz = std::cos(yaw_);
        int first = 0;
        float most = -1e9f;
        for (size_t l = 0; l < feet_.size(); ++l) {
            const Vec3 u = under(static_cast<int>(l), 0.0f, 0.0f);
            const float behind = (u.x - feet_[l].at.x) * fx + (u.z - feet_[l].at.z) * fz - 1e-4f * static_cast<float>(l);
            if (behind > most) { most = behind; first = static_cast<int>(l); }
        }
        round_ = std::fmod(duty - phases[first] + 1.001f, 1.0f);
    }
    wasStill_ = rate == 0.0f;
    round_ = std::fmod(round_ + rate * dt, 1.0f);
    const float lift = mix(a.lift, b.lift, K), foldBy = mix(a.fold, b.fold, K);
    for (size_t l = 0; l < feet_.size(); ++l) {
        Foot& f = feet_[l];
        const float u = std::fmod(round_ + phases[l], 1.0f);
        if (u < duty || rate == 0.0f) {
            if (f.lifted) {
                f.lifted = false;
                f.at.y = groundAt(f.at.x, f.at.z);
                footfalls_.push_back({static_cast<int>(l), 1, f.at, speed_});
            }
            f.lift = 0.0f;
            f.fold *= std::max(0.0f, 1.0f - 14.0f * dt);
            continue;
        }
        const float t = (u - duty) / (1.0f - duty), togo = (1.0f - t) * (1.0f - duty) / rate;
        if (!f.lifted) {
            f.lifted = true;
            f.from = f.at;
            footfalls_.push_back({static_cast<int>(l), 0, f.at, speed_});
        }
        const float ahead = togo + 0.5f * duty / rate;
        const Vec3 to = under(static_cast<int>(l), speed_ * ahead, turn * ahead);
        const float s = smooth(0.05f, 0.95f, t);
        f.at = bromath::vlerp(f.from, to, s);
        f.lift = std::sin(kPi * t) * lift;
        f.fold = std::sin(kPi * std::min(1.0f, t * 1.25f)) * foldBy;
    }
    bob_ = mix(a.bob, b.bob, K) * std::min(1.0f, speed_) * std::cos(4.0f * kPi * round_);
}

void CreatureRig::fitBody(float dt) {
    // The ground under where its feet stand at rest, as a plane: its height,
    // and how it rises forward and to its left.
    float h = groundAt(x_, z_), slopeF = 0.0f, slopeL = 0.0f;
    if (!def_.legs.empty()) {
        const float s = std::sin(yaw_), c = std::cos(yaw_), lam = 0.02f;
        double S[3][3] = {{0}}, r[3] = {0};
        for (const LegDef& leg : def_.legs) {
            const Vec3 p = def_.bones[leg.bones.back()].rest;
            const float x = x_ + p.x * c + p.z * s, z = z_ - p.x * s + p.z * c, y = groundAt(x, z);
            const double v[3] = {1.0, p.z, p.x};
            for (int i = 0; i < 3; ++i) { r[i] += v[i] * y; for (int j = 0; j < 3; ++j) S[i][j] += v[i] * v[j]; }
        }
        S[1][1] += lam; S[2][2] += lam;
        auto det3 = [](double m[3][3]) {
            return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                   m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        };
        const double D = det3(S);
        if (std::fabs(D) > 1e-12) {
            double sol[3];
            for (int col = 0; col < 3; ++col) {
                double M[3][3];
                for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) M[i][j] = j == col ? r[i] : S[i][j];
                sol[col] = det3(M) / D;
            }
            h = static_cast<float>(sol[0]); slopeF = static_cast<float>(sol[1]); slopeL = static_cast<float>(sol[2]);
        }
    }
    const float pitchTo = -std::atan(slopeF) * def_.pitchFollow, rollTo = std::atan(slopeL) * def_.rollFollow;
    const float e = dt > 0.0f ? std::min(1.0f, def_.bodyEase * dt) : 1.0f;
    pitch_ += (pitchTo - pitch_) * e;
    groundRoll_ += (rollTo - groundRoll_) * e;
    high_ += (h - def_.sink - high_) * e;
    // Let down as far as its standing feet were past reach, and up again as they are not.
    const float dipTo = reachShort_ > 0.0f ? std::min(def_.dip, dipped_ + reachShort_) : std::max(0.0f, dipped_ - 0.01f);
    dipped_ += (dipTo - dipped_) * (dt > 0.0f ? std::min(1.0f, 10.0f * dt) : 1.0f);
}

} // namespace bro::scene::creature
