#include "eye/eye_gait.h"

#include "scene/creature/creature_rig.h"

#include <algorithm>
#include <cmath>

namespace bro::eye {

namespace cr = scene::creature;

void GaitWatch::note(const std::string& kind, int leg, int bone, float value, const float at[3]) {
    for (GaitIssue& i : issues_) {
        if (i.kind != kind || i.leg != leg || i.bone != bone) continue;
        if (std::fabs(value) > std::fabs(i.value)) {
            i.value = value;
            i.step = steps_;
            std::copy(at, at + 3, i.at);
        }
        return;
    }
    GaitIssue i;
    i.kind = kind;
    i.leg = leg;
    i.bone = bone;
    i.step = steps_;
    i.value = value;
    std::copy(at, at + 3, i.at);
    issues_.push_back(i);
}

void GaitWatch::sample(const cr::CreatureRig& rig) {
    const cr::CreatureDef& def = rig.def();
    const auto& feet = rig.feet();
    const size_t nLegs = def.legs.size(), nBones = def.bones.size();
    if (state_.size() != nLegs) {
        state_.assign(nLegs, {});
        legs_.assign(nLegs, {});
        for (size_t l = 0; l < nLegs; ++l) {
            legs_[l].leg = static_cast<int>(l);
            legs_[l].scuffMin = 1e9f;
        }
    }
    const cr::GroundRef& ground = rig.ground();
    auto groundAt = [&](float x, float z) {
        float y = 0.0f;
        if (ground && !ground->heightAt(x, z, y)) y = 0.0f;
        return y;
    };

    float m[16];
    for (size_t l = 0; l < nLegs && l < feet.size(); ++l) {
        const auto& bones = def.legs[l].bones;
        if (bones.empty() || !rig.boneWorld(bones.back(), m)) continue;
        const cr::CreatureRig::Foot& f = feet[l];
        // (At its toe, which stays on the ground as its heel rolls up over it: its foot's bone
        // moves as it rolls.)
        const cr::Vec3 o = rig.toeOf(static_cast<int>(l));
        const float o3[3] = {o.x, o.y, o.z};
        float at[3] = {m[12], m[13], m[14]};
        for (int c = 0; c < 3; ++c) {
            const float len = std::max(1e-6f, std::hypot(m[4 * c], m[4 * c + 1], m[4 * c + 2]));
            for (int r = 0; r < 3; ++r) at[r] += m[4 * c + r] / len * o3[c];
        }
        const float sole = at[1];
        const float gap = sole - groundAt(at[0], at[2]);
        GaitLeg& g = legs_[l];
        LegState& s = state_[l];
        const bool standing = !f.lifted && f.grounded > 0.99f && f.raise <= 0.0f;
        if (gap < -opts_.sinkTol * 0.25f) {
            g.sinkMax = std::max(g.sinkMax, -gap);
            if (-gap > opts_.sinkTol) note("sink", static_cast<int>(l), -1, -gap, at);
        }
        if (standing) {
            if (!s.standing) {
                s.standing = true;
                s.startX = at[0];
                s.startZ = at[2];
                s.slid = 0.0f;
            } else {
                s.slid = std::max(s.slid, std::hypot(at[0] - s.startX, at[2] - s.startZ));
            }
            std::copy(at, at + 3, s.lastAt);
            if (gap > 0.0f) {
                g.floatMax = std::max(g.floatMax, gap);
                if (gap > opts_.floatTol) note("float", static_cast<int>(l), -1, gap, at);
            }
            if (f.stretch > 0.005f) {
                ++s.stretched;
                note("stretch", static_cast<int>(l), -1, f.stretch, at);
            }
        } else {
            if (s.standing) {
                s.standing = false;
                ++g.stances;
                s.slipSum += s.slid;
                g.slipMax = std::max(g.slipMax, s.slid);
                if (s.slid > opts_.slipTol) note("slip", static_cast<int>(l), -1, s.slid, at);
            }
            if (f.lifted && f.grounded > 0.99f) {
                g.scuffMin = std::min(g.scuffMin, gap);
                if (gap < -opts_.sinkTol && f.swingDur > 0.0f && f.swingT > 0.15f * f.swingDur && f.swingT < 0.85f * f.swingDur)
                    note("scuff", static_cast<int>(l), -1, gap, at);
            }
        }
    }

    // Every bone against the path its last two steps set.
    std::vector<float> now(nBones * 3, 0.0f);
    for (size_t b = 0; b < nBones; ++b)
        if (rig.boneWorld(static_cast<int>(b), m)) std::copy(m + 12, m + 15, now.begin() + 3 * b);
    auto pop = [&](size_t b, float len, const float* at) {
        ++popCount_;
        if (len > worstPop_) {
            worstPop_ = len;
            worstBone_ = static_cast<int>(b);
        }
        note("pop", -1, static_cast<int>(b), len, at);
    };
    if (prev_.size() == now.size()) {
        if (lastOff_.size() != now.size()) {
            lastOff_.assign(now.size(), 0.0f);
            moved_.assign(nBones, 0.0f);
            moved2_.assign(nBones, 0.0f);
            shakes_.assign(nBones, 0);
        }
        for (size_t b = 0; b < nBones; ++b) {
            // A jump: the last step's move far past the moves either side of it.
            float d2 = 0.0f;
            for (int k = 0; k < 3; ++k) d2 += (now[3 * b + k] - prev_[3 * b + k]) * (now[3 * b + k] - prev_[3 * b + k]);
            const float d = std::sqrt(d2), mid = moved_[b];
            if (steps_ >= 3 && mid > 3.0f * opts_.popTol && mid > 3.0f * std::max(moved2_[b], d)) pop(b, mid, &prev_[3 * b]);
            moved2_[b] = mid;
            moved_[b] = d;
            if (prev2_.size() != now.size()) continue;
            // Jitter: off the path its last two steps set, and straight back,
            // and again, and again (once is only a quick move begun and ended).
            float off[3], len2 = 0.0f, turn = 0.0f, last2 = 0.0f;
            for (int k = 0; k < 3; ++k) {
                off[k] = now[3 * b + k] - (2.0f * prev_[3 * b + k] - prev2_[3 * b + k]);
                len2 += off[k] * off[k];
                turn += off[k] * lastOff_[3 * b + k];
                last2 += lastOff_[3 * b + k] * lastOff_[3 * b + k];
            }
            const float len = std::sqrt(len2), last = std::sqrt(last2);
            const bool back = len > opts_.popTol && last > opts_.popTol && turn < -0.5f * len * last;
            shakes_[b] = back ? shakes_[b] + 1 : 0;
            if (shakes_[b] >= 3) pop(b, len, &now[3 * b]);
            std::copy(off, off + 3, lastOff_.begin() + 3 * b);
        }
    }
    prev2_.swap(prev_);
    prev_.swap(now);
    ++steps_;
}

GaitReport GaitWatch::report() const {
    GaitReport r;
    r.steps = steps_;
    r.legs = legs_;
    r.issues = issues_;
    auto noteInto = [&](const std::string& kind, int leg, int bone, float value, const float at[3]) {
        for (GaitIssue& i : r.issues) {
            if (i.kind == kind && i.leg == leg && i.bone == bone) {
                if (std::abs(value) > std::abs(i.value)) {
                    i.step = steps_;
                    i.value = value;
                    std::copy(at, at + 3, i.at);
                }
                return;
            }
        }
        GaitIssue i;
        i.kind = kind;
        i.leg = leg;
        i.bone = bone;
        i.step = steps_;
        i.value = value;
        std::copy(at, at + 3, i.at);
        r.issues.push_back(std::move(i));
    };
    for (size_t l = 0; l < r.legs.size(); ++l) {
        GaitLeg& g = r.legs[l];
        const LegState& s = state_[l];
        float slipSum = s.slipSum;
        if (s.standing) {
            ++g.stances;
            slipSum += s.slid;
            g.slipMax = std::max(g.slipMax, s.slid);
            if (s.slid > opts_.slipTol) noteInto("slip", static_cast<int>(l), -1, s.slid, s.lastAt);
        }
        g.slipMean = g.stances > 0 ? slipSum / static_cast<float>(g.stances) : 0.0f;
        g.stretchedFrac = steps_ > 0 ? static_cast<float>(s.stretched) / static_cast<float>(steps_) : 0.0f;
        if (g.scuffMin > 1e8f) g.scuffMin = 0.0f;
    }
    r.popCount = popCount_;
    r.worstBone = worstBone_;
    r.worstPop = worstPop_;
    std::sort(r.issues.begin(), r.issues.end(), [](const GaitIssue& a, const GaitIssue& b) { return a.kind != b.kind ? a.kind < b.kind : a.value > b.value; });
    // Stretched legs are worth knowing, not a fault of the pose.
    r.ok = std::none_of(r.issues.begin(), r.issues.end(), [](const GaitIssue& i) { return i.kind != "stretch"; });
    return r;
}

}  // namespace bro::eye
