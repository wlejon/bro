#include "scene/creature/creature_rig.h"

#include "scene/creature/creature_math.h"
#include "scene/nodes/skinned_mesh_node.h"

#include <cmath>
#include <cstring>

namespace bro::scene::creature {

bool CreatureRig::validate(const CreatureDef& d, int boneCount, std::string* err) {
    auto fail = [&](std::string m) { if (err) *err = std::move(m); return false; };
    const int n = static_cast<int>(d.bones.size());
    if (n == 0) return fail("no bones");
    if (n > boneCount) return fail("more bones (" + std::to_string(n) + ") than the skin has (" + std::to_string(boneCount) + ")");
    for (int i = 0; i < n; ++i) {
        if (d.bones[i].parent >= i) return fail("bone '" + d.bones[i].name + "' hangs from one after it");
    }
    if (d.root < 0 || d.root >= n) return fail("root out of range");
    for (size_t l = 0; l < d.legs.size(); ++l) {
        const auto& b = d.legs[l].bones;
        if (b.size() < 3 || b.size() > 4) return fail("leg " + std::to_string(l) + " needs 3 or 4 bones");
        for (size_t k = 0; k < b.size(); ++k) {
            if (b[k] < 0 || b[k] >= n) return fail("leg " + std::to_string(l) + " names a bone it has not");
            if (k > 0 && d.bones[b[k]].parent != b[k - 1])
                return fail("leg " + std::to_string(l) + ": '" + d.bones[b[k]].name + "' does not hang from the bone before it");
        }
    }
    if (!d.legs.empty() && d.gaits.empty()) return fail("legs but no gait");
    for (const auto& g : d.gaits) {
        if (g.phases.size() != d.legs.size()) return fail("gait '" + g.name + "' has " + std::to_string(g.phases.size()) + " phases for " + std::to_string(d.legs.size()) + " legs");
        if (!(g.duty > 0.0f && g.duty < 1.0f)) return fail("gait '" + g.name + "': duty must lie between 0 and 1");
    }
    for (const auto& p : d.poses)
        for (const auto& pb : p.bones)
            if (pb.bone < 0 || pb.bone >= n) return fail("pose '" + p.name + "' names a bone it has not");
    if (d.look.bones.size() != d.look.share.size()) return fail("look: bones and share differ in length");
    for (int b : d.look.bones) if (b < 0 || b >= n) return fail("look names a bone it has not");
    for (const auto& s : d.springs) if (s.bone < 0 || s.bone >= n) return fail("a spring names a bone it has not");
    for (const auto& t : d.twitches) if (t.bone < 0 || t.bone >= n) return fail("a twitch names a bone it has not");
    return true;
}

CreatureRig::CreatureRig(SkinnedMeshNode& node, CreatureDef def) : node_(node), def_(std::move(def)) {
    const size_t n = def_.bones.size();
    localRot_.assign(n, {0, 0, 0});
    gazeTurn_.assign(n, 0.0f);
    localOff_.assign(n, {0, 0, 0});
    localScale_.assign(n, {1, 1, 1});
    turn_.assign(n, bromath::qidentity());
    at_.resize(n);
    scale_.assign(n, {1, 1, 1});
    inLeg_.assign(n, 0);
    for (const auto& l : def_.legs) for (int b : l.bones) inLeg_[b] = 1;
    // How far below the ground's plane each foot can go: most of what its leg
    // has past its standing length, its root's slide and the body's dip.
    for (const auto& l : def_.legs) {
        float len = 0.0f;
        for (size_t k = 1; k < l.bones.size(); ++k) len += bromath::vlen(def_.bones[l.bones[k]].rest - def_.bones[l.bones[k - 1]].rest);
        const float stand = def_.bones[l.bones.front()].rest.y - def_.bones[l.bones.back()].rest.y;
        footDrop_.push_back(0.7f * std::max(0.0f, len - stand) + l.slide + def_.dip);
        standH_ += stand / static_cast<float>(def_.legs.size());
    }
    springOf_.assign(n, -1);
    for (size_t s = 0; s < def_.springs.size(); ++s) springOf_[def_.springs[s].bone] = static_cast<int>(s);
    springs_.resize(def_.springs.size());
    const size_t np = def_.poses.size();
    poseW_.resize(np); poseTo_.resize(np); poseEase_.resize(np); poseClock_.assign(np, 0.0f); poseRate_.resize(np);
    for (size_t p = 0; p < np; ++p) {
        poseW_[p] = poseTo_[p] = def_.poses[p].weight;
        poseEase_[p] = def_.poses[p].ease;
        poseRate_[p] = def_.poses[p].rate;
    }
    feet_.resize(def_.legs.size());
    const Vec3 at = node.position();
    place(at.x, at.z, 0.0f);
}

void CreatureRig::place(float x, float z, float yaw) {
    x_ = x; z_ = z; yaw_ = yaw; speed_ = told_ = 0.0f; going = 0.0f; paceAdd = 0.0f; turn = 0.0f;
    drive = Drive::Walk;
    high_ = groundAt(x, z) - def_.sink;
    for (size_t l = 0; l < feet_.size(); ++l) {
        Foot& f = feet_[l];
        f.at = under(static_cast<int>(l), 0.0f, 0.0f);
        f.yaw = yaw_;
        f.from = f.at;
        f.lifted = f.forced = f.hold = false;
        f.lift = f.fold = f.stretch = f.slid = f.roll = 0.0f;
    }
    pitch_ = groundRoll_ = lean_ = leanRate_ = bank_ = 0.0f;
    phaseSet_ = -1;
    fitBody(0.0f);
    for (auto& s : springs_) s.live = false;
    posed_ = false;
}

void CreatureRig::widen(float out) {
    stanceOut = out;
    if (speed_ != 0.0f) return;
    for (size_t l = 0; l < feet_.size(); ++l) {
        Foot& f = feet_[l];
        if (f.lifted) continue;
        f.at = under(static_cast<int>(l), 0.0f, 0.0f);
        f.from = f.at;
    }
    step(0.0f);
}

void CreatureRig::setFree(Vec3 at, float yaw) {
    drive = Drive::Free;
    x_ = at.x; high_ = at.y; z_ = at.z; yaw_ = yaw;
}

namespace {
int poseIndex(const CreatureDef& d, const std::string& name) {
    for (size_t i = 0; i < d.poses.size(); ++i) if (d.poses[i].name == name) return static_cast<int>(i);
    return -1;
}
}  // namespace

bool CreatureRig::setPose(const std::string& name, float weight, float ease) {
    int p = poseIndex(def_, name);
    if (p < 0) return false;
    poseTo_[p] = weight;
    if (ease >= 0.0f) poseEase_[p] = ease;
    if (poseEase_[p] <= 0.0f) poseW_[p] = weight;
    return true;
}

bool CreatureRig::setPoseRate(const std::string& name, float hz) {
    int p = poseIndex(def_, name);
    if (p < 0) return false;
    poseRate_[p] = hz;
    return true;
}

float CreatureRig::poseWeight(const std::string& name) const {
    int p = poseIndex(def_, name);
    return p < 0 ? 0.0f : poseW_[p];
}

void CreatureRig::setGrounded(int leg, float w, bool now) {
    for (size_t l = 0; l < feet_.size(); ++l) {
        if (leg >= 0 && static_cast<int>(l) != leg) continue;
        feet_[l].groundedTo = clamp01(w);
        if (now) feet_[l].grounded = feet_[l].groundedTo;
    }
}

void CreatureRig::setFootRaise(int leg, float m) {
    if (leg >= 0 && leg < static_cast<int>(feet_.size())) feet_[leg].raise = m;
}

float CreatureRig::footShare(int leg) const {
    // (Its feet ahead of their middle bear `foreLoad` of its weight between them, those behind
    // the rest, one at their middle half its even share each way.)
    const size_t n = def_.legs.size();
    if (n == 0) return 0.0f;
    float mid = 0.0f;
    for (const auto& l : def_.legs) mid += def_.bones[l.bones.back()].rest.z / static_cast<float>(n);
    auto end = [&](int l) {
        const float dz = def_.bones[def_.legs[l].bones.back()].rest.z - mid;
        return dz > 1e-3f ? def_.foreLoad : dz < -1e-3f ? 1.0f - def_.foreLoad : 0.5f;
    };
    float sum = 0.0f;
    for (size_t l = 0; l < n; ++l) sum += end(static_cast<int>(l));
    return sum > 0.0f ? end(leg) / sum : 1.0f / static_cast<float>(n);
}

Vec3 CreatureRig::trunkMiddle() const {
    Vec3 m{0, 0, 0};
    if (def_.legs.empty()) return m;
    for (size_t l = 0; l < def_.legs.size(); ++l) {
        const auto& leg = def_.legs[l];
        m.y += def_.bones[leg.bones.front()].rest.y / static_cast<float>(def_.legs.size());
        m.z += def_.bones[leg.bones.back()].rest.z * footShare(static_cast<int>(l));
    }
    return {0.0f, m.y, m.z};
}

Quat CreatureRig::bodyTurn() const {
    return qmul(about(kUp, yaw_), qmul(about(kLeft, pitch_ + lean_ + gaitPitch_ + tilt), about(kFore, groundRoll_ + bank_ + roll)));
}

void CreatureRig::step(float dt, const Vec3* eye, float glide) {
    if (dt > 0.0f) {
        t_ += dt;
        if (drive == Drive::Walk) {
            move(dt);
            stepFeet(dt);
            fitBody(dt);
        } else {
            // Aloft, or carried: the feet go with it, under it.
            lastDrive_ = Drive::Free;
            speed_ = told_ = 0.0f;
            for (size_t l = 0; l < feet_.size(); ++l) {
                Foot& f = feet_[l];
                f.at = under(static_cast<int>(l), 0.0f, 0.0f);
                f.yaw = yaw_;
                f.at.y = high_;
                f.from = f.at;
                f.lifted = true;
                f.lift = 0.0f;
            }
        }
        easeLayers(dt);
    }
    // Far off and standing, it need not be posed afresh each step.
    if (eye && posed_ && speed_ < 0.02f && def_.farEvery > 1) {
        float dx = eye->x - x_, dz = eye->z - z_;
        if (dx * dx + dz * dz > def_.farDistance * def_.farDistance && (++farSkip_ % def_.farEvery) != 0) return;
    }
    nodeAt_ = {x_, high_ + height + bob_ - dipped_, z_};
    // (Its gait's pitch turns it about its trunk's middle, between its hips and shoulders, not the ground under it.)
    if (gaitPitch_ != 0.0f) {
        const Vec3 mid = trunkMiddle(), turned = bromath::qrotate(about(kLeft, gaitPitch_), mid);
        nodeAt_ = nodeAt_ + bromath::qrotate(about(kUp, yaw_), mid - turned);
    }
    layerLocals();
    forward(false, 0.0f);
    reachShort_ = 0.0f;
    for (size_t l = 0; l < def_.legs.size(); ++l) solveLeg(static_cast<int>(l), dt);
    forward(true, dt);
    composePalette();
    node_.setPosition(nodeAt_);
    node_.setSkinningMatrices(palette_.data(), palette_.size() / 16, glide);
    posed_ = true;
}

void CreatureRig::forward(bool legsPinned, float dt) {
    const Quat body = bodyTurn();
    for (size_t i = 0; i < def_.bones.size(); ++i) {
        if (legsPinned && inLeg_[i]) continue;
        const BoneDef& b = def_.bones[i];
        const Quat local = eulerTurn(localRot_[i]);
        if (b.parent < 0) {
            turn_[i] = qmul(body, local);
            at_[i] = nodeAt_ + bromath::qrotate(body, b.rest + localOff_[i]);
        } else {
            const int p = b.parent;
            const Vec3 off = mulEach(scale_[p], b.rest - def_.bones[p].rest) + localOff_[i];
            turn_[i] = qmul(turn_[p], local);
            at_[i] = at_[p] + bromath::qrotate(turn_[p], off);
        }
        if (gazeTurn_[i] != 0.0f) turn_[i] = qmul(about(bromath::qrotate(body, kUp), gazeTurn_[i]), turn_[i]);
        scale_[i] = localScale_[i];
        if (legsPinned && springOf_[i] >= 0) applySprings(static_cast<int>(i), dt);
    }
}

void CreatureRig::composePalette() {
    const size_t n = def_.bones.size();
    const int count = node_.boneCount();
    palette_.assign(static_cast<size_t>(count) * 16, 0.0f);
    worldMats_.assign(n * 16, 0.0f);
    for (int b = 0; b < count; ++b) {
        float* m = &palette_[static_cast<size_t>(b) * 16];
        m[0] = m[5] = m[10] = m[15] = 1.0f;   // bones past the creature's own stay at rest
    }
    for (size_t i = 0; i < n; ++i) {
        const Vec3 cx = bromath::qrotate(turn_[i], {scale_[i].x, 0, 0});
        const Vec3 cy = bromath::qrotate(turn_[i], {0, scale_[i].y, 0});
        const Vec3 cz = bromath::qrotate(turn_[i], {0, 0, scale_[i].z});
        const Vec3 r = def_.bones[i].rest;
        const Vec3 p = at_[i] - nodeAt_;
        const Vec3 t = p - (cx * r.x + cy * r.y + cz * r.z);
        float* m = &palette_[i * 16];
        m[0] = cx.x; m[1] = cx.y; m[2] = cx.z; m[3] = 0;
        m[4] = cy.x; m[5] = cy.y; m[6] = cy.z; m[7] = 0;
        m[8] = cz.x; m[9] = cz.y; m[10] = cz.z; m[11] = 0;
        m[12] = t.x; m[13] = t.y; m[14] = t.z; m[15] = 1;
        float* w = &worldMats_[i * 16];
        std::memcpy(w, m, sizeof(float) * 12);
        w[12] = at_[i].x; w[13] = at_[i].y; w[14] = at_[i].z; w[15] = 1;
    }
}

void CreatureRig::poseFrom(const std::vector<Quat>& turn, const std::vector<Vec3>& at) {
    if (turn.size() != turn_.size() || at.size() != at_.size()) return;
    turn_ = turn;
    at_ = at;
    composePalette();
    node_.setPosition(nodeAt_);
    node_.setSkinningMatrices(palette_.data(), palette_.size() / 16);
}

bool CreatureRig::boneWorld(int bone, float out[16]) const {
    if (bone < 0 || static_cast<size_t>(bone) * 16 + 16 > worldMats_.size()) return false;
    std::memcpy(out, &worldMats_[static_cast<size_t>(bone) * 16], sizeof(float) * 16);
    return true;
}

} // namespace bro::scene::creature
