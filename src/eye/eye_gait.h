#pragma once

// bro.eye.gait: how well a creature's rig keeps its feet. Fed the rig once a
// step, as posed, it judges what the pose is, not what the rig meant: each
// leg's foot bone (its sole its rest height below it) against the rig's
// ground. A standing foot that slides, sinks into the ground or stands off
// it, a swinging one that scuffs through it, a leg left stretched past its
// reach, and any bone that jumps off the path its last two steps set.

#include <string>
#include <vector>

namespace bro::scene::creature {
class CreatureRig;
}

namespace bro::eye {

struct GaitOptions {
    float slipTol = 0.01f;    // m a standing foot may slide over one stance
    float sinkTol = 0.01f;    // m a sole may sink into the ground
    float floatTol = 0.015f;  // m a standing sole may stand off it
    // m: a pop is a step off the path a bone's last two set by more than
    // this that turns straight back, three steps running (jitter), or a move of more
    // than three times this, three times the moves either side of it (a jump).
    float popTol = 0.006f;
};

struct GaitLeg {
    int leg = 0;
    int stances = 0;         // stances begun and ended while watched
    float slipMax = 0.0f;    // m, the most a foot slid in one stance
    float slipMean = 0.0f;   // m, the mean over its stances
    float sinkMax = 0.0f;    // m, the deepest its sole went into the ground
    float floatMax = 0.0f;   // m, the farthest a standing sole stood off it
    float scuffMin = 0.0f;   // m, the lowest a swinging sole went (below 0: through the ground)
    float stretchedFrac = 0.0f;  // share of steps it stood stretched past its reach
};

struct GaitIssue {
    std::string kind;   // "slip", "sink", "float", "scuff", "stretch", "pop"
    int leg = -1;
    int bone = -1;
    int step = 0;
    float value = 0.0f;
    float at[3] = {0, 0, 0};
};

struct GaitReport {
    bool ok = true;
    int steps = 0;
    std::vector<GaitLeg> legs;
    int popCount = 0;
    int worstBone = -1;
    float worstPop = 0.0f;   // m off its path
    std::vector<GaitIssue> issues;   // the worst of each kind, per leg or bone
};

class GaitWatch {
public:
    explicit GaitWatch(GaitOptions opts = {}) : opts_(opts) {}
    /// After each step: the rig as posed.
    void sample(const scene::creature::CreatureRig& rig);
    GaitReport report() const;

private:
    struct LegState {
        bool standing = false;
        float startX = 0, startZ = 0, slid = 0;
        float lastAt[3] = {0, 0, 0};
        float slipSum = 0;
        int stretched = 0;
    };
    void note(const std::string& kind, int leg, int bone, float value, const float at[3]);

    GaitOptions opts_;
    int steps_ = 0;
    std::vector<LegState> state_;
    std::vector<GaitLeg> legs_;
    std::vector<float> prev_, prev2_;   // every bone's place, the last two steps
    std::vector<float> lastOff_;        // and how far it left its path the last step
    std::vector<float> moved_, moved2_; // how far it moved the last step, and the one before
    std::vector<int> shakes_;           // how many steps running it has turned straight back
    int popCount_ = 0, worstBone_ = -1;
    float worstPop_ = 0.0f;
    std::vector<GaitIssue> issues_;
};

}  // namespace bro::eye
