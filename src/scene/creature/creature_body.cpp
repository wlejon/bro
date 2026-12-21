#include "scene/creature/creature_body.h"

#include "dynamics/world.h"
#include "scene/creature/creature_math.h"
#include "scene/creature/creature_motor.h"
#include "scene/creature/creature_rig.h"

#include <algorithm>
#include <cmath>

namespace bro::scene::creature {

using bromath::qinverse;
using bromath::qrotate;
using bromath::vcross;
using bromath::vdot;
using bromath::vlen;

namespace {

constexpr float kGravity = 9.81f;
// m: how high the fox its motor's defaults were fitted on stands (its centre of mass over its feet, its feet set out).
constexpr float kFittedHeight = 0.3017f;
const Vec3 kG{0.0f, -kGravity, 0.0f};

dynamics::Pose poseOf(Vec3 p, Quat q) {
    dynamics::Pose out;
    out.p[0] = p.x; out.p[1] = p.y; out.p[2] = p.z;
    out.q[0] = q.x; out.q[1] = q.y; out.q[2] = q.z; out.q[3] = q.w;
    return out;
}

void put(float out[3], Vec3 v) { out[0] = v.x; out[1] = v.y; out[2] = v.z; }

/// The linear system a x = b, 6 x 6, by elimination with pivoting.
void solve6(double a[6][7], double x[6]) {
    for (int i = 0; i < 6; ++i) {
        int p = i;
        for (int r = i + 1; r < 6; ++r) if (std::fabs(a[r][i]) > std::fabs(a[p][i])) p = r;
        if (p != i) for (int s = 0; s < 7; ++s) std::swap(a[i][s], a[p][s]);
        for (int r = 0; r < 6; ++r) {
            if (r == i || a[i][i] == 0.0f) continue;
            const double k = a[r][i] / a[i][i];
            for (int s = i; s < 7; ++s) a[r][s] -= k * a[i][s];
        }
    }
    for (int i = 0; i < 6; ++i) x[i] = a[i][i] != 0.0 ? a[i][6] / a[i][i] : 0.0;
}

}  // namespace

CreatureBody::CreatureBody(CreatureRig& rig, dynamics::World& world, const std::vector<FleshPart>& parts, BodyOptions opts)
    : opts_(std::move(opts)) {
    const CreatureDef& def = rig.def();
    bones_ = static_cast<int>(def.bones.size());
    const int n = bones_;
    parent_.resize(n);
    std::vector<std::vector<int>> kids(n);
    for (int b = 0; b < n; ++b) {
        parent_[b] = def.bones[b].parent;
        if (parent_[b] >= 0) kids[parent_[b]].push_back(b);
    }
    // Legs: which bones are in one, each one's next, which start one.
    std::vector<int> legNext(n, -1);
    std::vector<uint8_t> inLeg(n, 0), legRoot(n, 0);
    for (const auto& l : def.legs) {
        for (size_t k = 0; k < l.bones.size(); ++k) {
            inLeg[l.bones[k]] = 1;
            if (k + 1 < l.bones.size()) legNext[l.bones[k]] = l.bones[k + 1];
        }
        legRoot[l.bones.front()] = 1;
        foot_.push_back(l.bones.back());
        legTop_.push_back(l.bones.front());
    }
    std::vector<int> boneLeg(n, -1);
    for (size_t l = 0; l < def.legs.size(); ++l) for (int b : def.legs[l].bones) boneLeg[b] = static_cast<int>(l);

    // Each bone's flesh: how much of it (its parts' volumes) and how thick.
    std::vector<uint8_t> rides(n, 0);
    for (int b : opts_.ride) if (b >= 0 && b < n && parent_[b] >= 0) rides[b] = 1;
    std::vector<double> vol(n, 0.0), thick(n, 0.0);
    for (const auto& p : parts) {
        if (p.cut || p.bone < 0 || p.bone >= n) continue;
        const float L = vlen(p.b - p.a), ra = p.ra, rb = p.rb;
        const double v = kPi / 3.0 * L * (ra * ra + ra * rb + rb * rb) * p.flat + 4.0 / 3.0 * kPi * std::pow(std::max(ra, rb), 3.0f) * 0.15;
        vol[p.bone] += v;
        thick[p.bone] += v * 0.5 * (ra + rb);
    }
    // (A bone with no flesh rides its parent's body, and so does one told to; its flesh is its owner's.)
    for (int b = 0; b < n; ++b) if (parent_[b] >= 0 && vol[b] <= 0.0) rides[b] = 1;
    std::vector<int> owner(n);
    for (int b = 0; b < n; ++b) owner[b] = rides[b] ? owner[parent_[b]] : b;
    for (int b = 0; b < n; ++b) if (rides[b]) { vol[owner[b]] += vol[b]; thick[owner[b]] += thick[b]; }
    std::vector<int> subtree(n, 1);
    for (int b = n - 1; b >= 0; --b) if (parent_[b] >= 0) subtree[parent_[b]] += subtree[b];

    body_.assign(n, dynamics::kWorld);
    mass_.assign(n, 0.0f); radius_.assign(n, 0.0f); half_.assign(n, 0.0f);
    centre0_.assign(n, Vec3{0, 0, 0}); rot0_.assign(n, bromath::qidentity());
    // (Its feet set out by `stance` before its body is built about them: made on its bones' feet, a stopped fox kept them
    // there, its feet staying down out of their turn.)
    {
        float tall = 0.0f;
        for (const auto& l : def.legs) tall = std::max(tall, def.bones[def.root].rest.y - def.bones[l.bones.back()].rest.y);
        rig.widen(opts_.stance * tall);
    }
    at0_ = rig.places(); tg0_ = rig.turns();
    std::vector<Vec3> restMid(n, Vec3{0, 0, 0});
    std::vector<Quat> restRot(n, bromath::qidentity());
    double counted = 0.0;
    // (How high it stands at rest, its root over its lowest foot: no body of it is thicker than 0.18 of that, a fox's 6 cm.)
    float stands = 0.0f;
    for (int f : foot_) stands = std::max(stands, def.bones[def.root].rest.y - def.bones[f].rest.y);
    const float thickest = 0.18f * (stands > 0.0f ? stands : 0.33f);
    for (int b = 0; b < n; ++b) {
        if (rides[b]) continue;
        // Its line: from where it hangs to the next bone of its chain (a leg's next; else the child that carries the most,
        // not a leg's root nor a rider), or, at an end, across the farthest of its flesh.
        int chain = legNext[b];
        if (chain < 0 && !inLeg[b])
            for (int k : kids[b]) if (!rides[k] && !legRoot[k] && (chain < 0 || subtree[k] > subtree[chain])) chain = k;
        const Vec3 a = def.bones[b].rest;
        Vec3 e = a;
        if (chain >= 0) e = def.bones[chain].rest;
        else {
            float far = 0.0f;
            for (const auto& p : parts)
                if (!p.cut && p.bone >= 0 && p.bone < n && owner[p.bone] == b)
                    for (Vec3 q : {p.a, p.b}) if (vlen(q - a) > far) { far = vlen(q - a); e = q; }
        }
        const Vec3 d = e - a;
        const float L = std::max(0.01f, vlen(d));
        const float rr = vol[b] > 0.0 ? static_cast<float>(thick[b] / vol[b]) : 0.01f;
        radius_[b] = std::min({0.7f * rr, 0.35f * L, thickest});
        // (A foot at least 8 mm thick: it stands on the ground through contacts that let things sink 5 mm into each other,
        // and an iguana's toes, 2 mm, made a pad too thin to be a body.)
        // (Thickened upward, its sole where it was: grown about its middle, it began in the ground and was thrown out.)
        float grown = 0.0f;
        if (std::find(foot_.begin(), foot_.end(), b) != foot_.end()) {
            const float r0 = radius_[b];
            radius_[b] = std::max(r0, std::min(0.008f, 0.45f * L));
            grown = radius_[b] - r0;
        }
        half_[b] = std::max(0.001f, 0.5f * L - radius_[b]);
        restRot[b] = bromath::qfromTo(kUp, d * (1.0f / L));
        restMid[b] = (a + e) * 0.5f;
        // (As much as it lies along the ground: a foot upright keeps its ends where they were.)
        const float lying = std::sqrt(std::max(0.0f, 1.0f - (d.y / L) * (d.y / L)));
        restMid[b].y += grown * lying;
        mass_[b] = std::max(0.02f, static_cast<float>(1000.0 * vol[b]));
        counted += mass_[b];
    }
    // (Built never in the ground: a body of it out of its legs that would begin under where its rig stands lifts it all.
    // Its rig sinks it by its feet's give, and a snake of 2 cm lying 1.2 cm deep was thrown half a metre at once.)
    {
        float under = 0.0f;
        for (int b = 0; b < n; ++b) {
            if (rides[b] || inLeg[b]) continue;
            const Quat t = qmul(tg0_[b], restRot[b]);
            const Vec3 c = at0_[b] + qrotate(tg0_[b], restMid[b] - def.bones[b].rest), ax = qrotate(t, kUp);
            under = std::max(under, rig.y() + def.sink - (c.y - half_[b] * std::fabs(ax.y) - radius_[b]));
        }
        if (under > 0.0f) for (int b = 0; b < n; ++b) at0_[b].y += under;
    }
    // (Its parts overlap, so their volumes overcount it: its weight is what it is told, spread as they spread it.)
    for (int b = 0; b < n; ++b) {
        if (rides[b]) continue;
        mass_[b] *= static_cast<float>(opts_.mass / std::max(1e-6, counted));
        total_ += mass_[b];
        // Placed as the rig has its bone now: the rest shape turned and moved with it.
        const Quat t = tg0_[b];
        centre0_[b] = at0_[b] + qrotate(t, restMid[b] - def.bones[b].rest);
        rot0_[b] = bromath::qnorm(qmul(t, restRot[b]));
        dynamics::BodyDesc bd;
        bd.pose = poseOf(centre0_[b], rot0_[b]);
        bd.mass = mass_[b];
        bd.friction = opts_.friction;
        bd.angularDamping = 0.5f;
        bd.layers = opts_.layers;
        bd.mask = opts_.mask;
        const bool isFoot = std::find(foot_.begin(), foot_.end(), b) != foot_.end();
        if (opts_.pad > 0.0f && isFoot) {
            // A paw: its pad flat on the ground, `pad` of its thickness long each way, as wide as it is thick, under
            // its round. (Its weight on a pad can be moved fore and aft and side to side, so its ankle holds a twist:
            // a point of a foot holds none, and a fox on such feet could not walk without a hand to hold it upright.)
            const float r = radius_[b], h = half_[b], pl = opts_.pad * r;
            // (Level as it stands at rest, however its bone leans: the ground's up, fore and side in its own axes.)
            const Quat inv = qinverse(restRot[b]);
            const Vec3 upB = qrotate(inv, kUp), foreB = qrotate(inv, Vec3{0, 0, 1}), sideB = qrotate(inv, Vec3{1, 0, 0});
            const Vec3 sole = Vec3{0, -h, 0} - upB * r;
            std::vector<float> pts;
            for (int k = 0; k < 8; ++k) {
                const float a = static_cast<float>(k) * 0.785398f;
                pts.insert(pts.end(), {r * std::cos(a), h, r * std::sin(a)});
                pts.insert(pts.end(), {r * std::cos(a), -h, r * std::sin(a)});
            }
            for (float sx : {-1.0f, 1.0f})
                for (float sz : {-1.0f, 1.0f}) {
                    const Vec3 c = sole + sideB * (sx * r) + foreB * (sz * pl);
                    pts.insert(pts.end(), {c.x, c.y, c.z});
                }
            body_[b] = world.addHull(bd, pts.data(), static_cast<int>(pts.size() / 3));
        }
        // (A foot's pad Box3D will not make, too thin a hull, is a capsule: else it had no body and nothing stood on it.)
        if (body_[b] == dynamics::kWorld) body_[b] = world.addCapsule(bd, radius_[b], half_[b]);
    }

    below_.assign(n, {});
    for (int b = n - 1; b >= 0; --b) {
        if (body_[b] != dynamics::kWorld) below_[b].push_back(b);
        if (parent_[b] >= 0) for (int k : below_[b]) below_[parent_[b]].push_back(k);
    }
    // The trunk: the root and every bone a leg hangs from, back to it.
    std::vector<uint8_t> isTrunk(n, 0);
    for (const auto& l : def.legs) for (int b = parent_[l.bones.front()]; b >= 0; b = parent_[b]) isTrunk[b] = 1;
    isTrunk[def.root] = 1;
    for (int b = 0; b < n; ++b) if (isTrunk[b] && body_[b] != dynamics::kWorld) trunk_.push_back(b);
    // (Its trunk's turn is judged by its trunk bone nearest its middle: a fox's loin, not its pelvis, which its tail tips.)
    {
        const Vec3 mid = comOf(centre0_);
        float best = 1e9f;
        trunkBone_ = def.root;
        for (int b : trunk_) if (vlen(centre0_[b] - mid) < best) { best = vlen(centre0_[b] - mid); trunkBone_ = b; }
        // Its size, for its gains: how high its weight stands over its feet.
        float low = 1e9f;
        for (const auto& l : def.legs) low = std::min(low, at0_[l.bones.back()].y);
        h0_ = std::max(0.05f, mid.y - (low < 1e8f ? low : rig.y()));
        // Legless: its chain, front (its rest's most forward bone) to back.
        groundY_ = rig.y() + def.sink;
        if (def.legs.empty()) {
            float front = -1e9f, back = 1e9f;
            for (int b = 0; b < n; ++b) { front = std::max(front, def.bones[b].rest.z); back = std::min(back, def.bones[b].rest.z); }
            chainLong_ = std::max(0.01f, front - back);
            chainAt_.assign(n, 0.0f);
            for (int b = 0; b < n; ++b) chainAt_[b] = (front - def.bones[b].rest.z) / chainLong_;
            // (Its size, for its gains, is its length, not how high it lies: by that, a snake 1.2 m long and 4 cm thick
            // was a fox a sixth as big, its joints too soft to bend it; it wriggled in place.)
            h0_ = chainLong_;
        }
        // (Its gains go by its size, as they were fitted on a fox 0.30 m high (kFittedHeight): its joints' stiffness as
        // its weight times its height, its rates (its righting, its swing, its weight drawn to its rig's) as sqrt(g / h),
        // and its servos' torque at most 22 times its weight times its height, the fox's 400 N m. Held as a fox's
        // whatever its size, a 450 kg horse 1.2 m high could not stand: of 4, none stood 6 s, flung by its servos held at
        // 400 N m; with its servos' most sized, 3; with its stiffness too, 4. Walking 1.1 m/s, of 8, none 10 s; its rates
        // sized too, 5. A deer 0.85 m high walking 0.9 m/s, 8 of 8 where 1 of 8 at 1 m/s.)
        jointMost_ = 22.1f * total_ * kGravity * h0_;
        rate_ = std::sqrt(kFittedHeight / h0_);
        sized_ = h0_ / kFittedHeight;
        // How hard it is to turn, about its centre of mass as it stands, in its trunk bone's frame: each capsule's own (as a
        // rod as thick as it is) and its mass where it is.
        const Quat into = qinverse(tg0_[trunkBone_]);
        for (auto& row : inertia_) for (float& v : row) v = 0.0f;
        for (int b = 0; b < n; ++b) {
            if (body_[b] == dynamics::kWorld) continue;
            const float m = mass_[b], r = radius_[b], L = 2.0f * (half_[b] + r);
            const float ia = 0.5f * m * r * r, ip = m * (3.0f * r * r + L * L) / 12.0f;
            const Vec3 ax = qrotate(into, qrotate(rot0_[b], kUp)), d = qrotate(into, centre0_[b] - mid);
            const float axv[3] = {ax.x, ax.y, ax.z}, dv[3] = {d.x, d.y, d.z}, dd = vdot(d, d);
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k)
                    inertia_[i][k] += (i == k ? ip + m * dd : 0.0f) + (ia - ip) * axv[i] * axv[k] - m * dv[i] * dv[k];
        }
        // Turned about its own axes only, and none of them taken as less than half the hardest: the hand on its trunk
        // rolls its legs and the ground's hold with it, so a narrow body rolls harder than its own inertia says (a fox
        // whose roll is 0.035 kg m^2 falls on a gain that small; at half its pitch's, a fox trots and a deer walks).
        const float most = std::max({inertia_[0][0], inertia_[1][1], inertia_[2][2]});
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k) inertia_[i][k] = i == k ? std::max(inertia_[i][i], 0.5f * most) : 0.0f;
    }

    // Joints: each bone where it hangs from its parent's body; past a leg's root they bend about its side only.
    for (int b = 0; b < n; ++b) {
        if (body_[b] == dynamics::kWorld || parent_[b] < 0) continue;
        const int a = owner[parent_[b]];
        dynamics::JointDesc jd;
        jd.a = body_[a];
        jd.b = body_[b];
        put(jd.anchor, at0_[b]);
        jd.holdHertz = opts_.hold;
        Joint j;
        j.a = a; j.b = b;
        j.leg = boneLeg[b];
        j.hinge = inLeg[b] && !legRoot[b];
        j.head = !inLeg[b] && !isTrunk[b] && centre0_[b].z > comOf(centre0_).z;
        if (j.hinge) {
            jd.kind = dynamics::JointKind::Hinge;
            put(jd.axis, qrotate(tg0_[b], kLeft));
            jd.enableLimit = true;
            jd.lower = -2.4f; jd.upper = 2.4f;
        } else {
            jd.kind = dynamics::JointKind::Ball;
        }
        j.id = world.addJoint(jd);
        // How stiff, as a joint of such an animal: k N m a radian (legs 1x, the trunk 6x, neck and tail 0.3x of
        // `stiffness` per kg, and by its height). A Box3D spring is set by its frequency over what it
        // turns, the two bodies about their own centres in series, so it is given the frequency that makes it that stiff.
        const float k = opts_.stiffness * total_ * sized_ * (inLeg[b] ? 1.0f : isTrunk[b] ? 6.0f : 0.3f);
        auto own = [&](int c) { const float l = 2.0f * (half_[c] + radius_[c]); return mass_[c] * (l * l / 12.0f + 0.25f * radius_[c] * radius_[c]); };
        const float Ia = own(a), Ib = own(b), I = Ia * Ib / (Ia + Ib);
        j.hertz = std::min(240.0f, std::sqrt(k / I) / (2.0f * kPi));
        joints_.push_back(j);
    }
    // Its legs as springs: each from where it hangs to its foot's bone, at rest.
    legRest_.clear();
    for (size_t l = 0; l < foot_.size(); ++l) legRest_.push_back(std::max(0.02f, vlen(at0_[legTop_[l]] - at0_[foot_[l]])));
    legLen_ = legRest_;
    legForce_.assign(foot_.size(), 0.0f);
    legStretch_.assign(foot_.size(), 0.0f);
}

void CreatureBody::remove(dynamics::World& world) {
    for (auto& j : joints_) world.removeJoint(j.id);
    for (auto& b : body_) if (b != dynamics::kWorld) { world.removeBody(b); b = dynamics::kWorld; }
    joints_.clear();
}

void CreatureBody::bodyBones(dynamics::World& world, std::vector<BoneTurn>& out) const {
    out.resize(bones_);
    for (int b = 0; b < bones_; ++b) {
        if (body_[b] == dynamics::kWorld) continue;
        const dynamics::Pose p = world.pose(body_[b]);
        const Quat q{p.q[0], p.q[1], p.q[2], p.q[3]};
        const Quat bodyTurn = qmul(q, qinverse(rot0_[b]));
        out[b].q = bromath::qnorm(qmul(bodyTurn, tg0_[b]));
        out[b].at = Vec3{p.p[0], p.p[1], p.p[2]} + qrotate(bodyTurn, at0_[b] - centre0_[b]);
    }
}

Vec3 CreatureBody::comOf(const std::vector<Vec3>& centres) const {
    Vec3 c{0, 0, 0};
    for (int b = 0; b < bones_; ++b) if (body_[b] != dynamics::kWorld) c += centres[b] * mass_[b];
    return c * (1.0f / std::max(total_, 1e-6f));
}

// The pushes f_i at points p_i whose sum is F and whose moment about c is M, least in size: f = A^T (A A^T + e)^-1 [F; M].
// A foot that would pull is let go and the rest solved again; what is left is held within friction (0.8).
// With `base`, the pushes nearest it instead: base + A^T (A A^T + e)^-1 ([F; M] - A base).
void CreatureBody::solvePushes(const std::vector<Vec3>& at, Vec3 c, Vec3 F, Vec3 M, std::vector<Vec3>& out,
                               const std::vector<Vec3>* base) const {
    const size_t n = at.size();
    out.assign(n, Vec3{0, 0, 0});
    const Vec3 F0 = F, M0 = M;
    auto baseOf = [&](size_t i) { return base && i < base->size() ? (*base)[i] : Vec3{0, 0, 0}; };
    std::vector<uint8_t> on(n, 1);
    const double ridge = 1e-4;
    for (int round = 0; round < 4; ++round) {
        // Columns: each foot's three force components, as (force, moment about c).
        double aat[6][7] = {};
        auto column = [&](size_t i, int k, double col[6]) {
            Vec3 e{0, 0, 0};
            (k == 0 ? e.x : k == 1 ? e.y : e.z) = 1.0f;
            const Vec3 m = vcross(at[i] - c, e);
            col[0] = e.x; col[1] = e.y; col[2] = e.z; col[3] = m.x; col[4] = m.y; col[5] = m.z;
        };
        bool any = false;
        for (size_t i = 0; i < n; ++i) {
            if (!on[i]) continue;
            any = true;
            for (int k = 0; k < 3; ++k) {
                double col[6];
                column(i, k, col);
                for (int r = 0; r < 6; ++r) for (int s = 0; s < 6; ++s) aat[r][s] += col[r] * col[s];
            }
        }
        if (!any) break;
        // (What is asked less what the feet still on give of themselves.)
        F = F0; M = M0;
        for (size_t i = 0; i < n; ++i) if (on[i]) { F = F - baseOf(i); M = M - vcross(at[i] - c, baseOf(i)); }
        for (int r = 0; r < 6; ++r) aat[r][r] += ridge;
        aat[0][6] = F.x; aat[1][6] = F.y; aat[2][6] = F.z; aat[3][6] = M.x; aat[4][6] = M.y; aat[5][6] = M.z;
        double y[6];
        solve6(aat, y);
        bool pulled = false;
        for (size_t i = 0; i < n; ++i) {
            out[i] = Vec3{0, 0, 0};
            if (!on[i]) continue;
            for (int k = 0; k < 3; ++k) {
                double col[6];
                column(i, k, col);
                double v = 0.0;
                for (int r = 0; r < 6; ++r) v += col[r] * y[r];
                (k == 0 ? out[i].x : k == 1 ? out[i].y : out[i].z) = static_cast<float>(v);
            }
            out[i] = out[i] + baseOf(i);
            if (out[i].y < 0.0f) { on[i] = 0; pulled = true; }
        }
        if (!pulled) break;
    }
    for (auto& f : out) {
        f.y = std::max(0.0f, f.y);
        const float h = std::hypot(f.x, f.z), most = 0.8f * f.y;
        if (h > most && h > 0.0f) { f.x *= most / h; f.z *= most / h; }
    }
}

void CreatureBody::drive(CreatureRig& rig, dynamics::World& world, float dt) {
    if (dt <= 0.0f) return;
    lastDt_ = dt;
    rig.step(dt);
    footVy_.assign(foot_.size(), 0.0f);
    for (size_t l = 0; l < foot_.size(); ++l) {
        if (body_[foot_[l]] == dynamics::kWorld) continue;
        float lin[3], ang[3];
        world.velocity(body_[foot_[l]], lin, ang);
        footVy_[l] = lin[1];
        if (footV_.size() != foot_.size()) footV_.assign(foot_.size(), Vec3{0, 0, 0});
        footV_[l] = Vec3{lin[0], lin[1], lin[2]};
    }
    const std::vector<Quat>& tg = rig.turns();
    const std::vector<Vec3>& tp = rig.places();
    std::vector<BoneTurn> now;
    bodyBones(world, now);
    std::vector<Vec3> centres(bones_, Vec3{0, 0, 0});
    std::vector<Quat> qs(bones_, bromath::qidentity());
    for (int b = 0; b < bones_; ++b) {
        if (body_[b] == dynamics::kWorld) continue;
        const dynamics::Pose p = world.pose(body_[b]);
        centres[b] = Vec3{p.p[0], p.p[1], p.p[2]};
        qs[b] = Quat{p.q[0], p.q[1], p.q[2], p.q[3]};
    }

    // The servos: each joint toward the rig's turn of its bone from its parent's, against how the two were when made.
    // (Softened in a swinging leg, or eased as a leg lifts and lands, a fox walking with no hand fell sooner: the leg
    // its swing pull draws (below) is better held firm.)
    // (A standing leg's hip is held `stanceHip` as hard: its foot pinned, its hip's servo toward the rig's
    // angle fought the pushes that stand it. Over a walk on the flat the roll its feet were asked for and what the ground
    // gave differed by more than what was asked. Walking only: trotting so at 1 m/s, of 24 foxes 2 stayed up, held as
    // hard 12; it goes back to as hard as its gait goes from walk to trot.)
    const float hipHeld = opts_.stanceHip + (1.0f - opts_.stanceHip) * std::clamp(rig.gaitLevel(), 0.0f, 1.0f);
    // Wave (legless, its rhythm): its bends run tailward, a wave as long as its length over `waves`, as many a second as
    // its speed asks of a wave that slips back a little (it goes 0.6 of its wave's speed); eased in and out over 0.5 s.
    const bool chain = !chainAt_.empty() && opts_.wave > 0.0f;
    if (chain) {
        const float sp = std::max(0.0f, rig.speed());
        const float hz = sp * opts_.waves / (0.6f * chainLong_);
        wavePhase_ = std::fmod(wavePhase_ + 6.2831853f * hz * dt, 6.2831853f);
        const float to = opts_.wave * std::min(1.0f, sp / (0.05f * chainLong_ + 1e-4f));
        waveNow_ += std::clamp(to - waveNow_, -2.0f * opts_.wave * dt, 2.0f * opts_.wave * dt);
    }
    // (Its tone, as Recover has it: limp while down, coming back as it rises.)
    const float toned = std::sqrt(tone_), most = jointMost_ * tone_;
    for (const Joint& j : joints_) {
        float hz = j.hertz * toned;
        if (hipHeld != 1.0f)
            for (size_t l = 0; l < legTop_.size() && l < rig.feet().size(); ++l)
                if (j.b == legTop_[l] && !rig.feet()[l].lifted) hz *= std::sqrt(hipHeld);
        Quat rel = qmul(qinverse(tg[j.a]), tg[j.b]);
        // (Walking, its neck and head held `steadyHead` of the way in the world as its rig has them, not
        // as its trunk carries them: its head steadies while its shoulders roll under it. Of 8 foxes walking 0.5 m/s its
        // head turned 1.8 rad/s rms where 2.35 (its loin 1.0), its pitch's spread 4.3 deg where 5.1. Running, as much
        // fought its bounding trunk (at 1.5 m/s 6 of 24 stayed up where 20): it eases out as its gait goes from walk to
        // trot. Held stiffer, no steadier; four times as stiff, it threw them over.)
        // (Each joint's aim is taken from where its parent's body is now, so wholly so, a hexa's neck of four chased its
        // own joints: its head turned 9 rad/s where 2 held as its trunk carried it. At 0.8, 1.45. Held at its root alone
        // or shared out along it, a fox stood less well: over rough land, of 48, 29 stayed up held as carried, 34 shared
        // out, 36 at 0.8, 39 wholly. A cow's heavy head, hung low on a neck of four, threw her at 0.8: of 8 walking
        // 0.6 m/s none stayed up 10 s, at 0.6 all, and stopped she crept off. At 0.6 a hexa's head 0.83 rad/s, and of
        // 48 foxes over the land, its gains sized, 41 stayed up where 44 at 0.8.)
        if (j.head) {
            const float hw = opts_.steadyHead * (1.0f - std::clamp(rig.gaitLevel(), 0.0f, 1.0f));
            if (hw > 0.0f) {
                Quat w = qmul(qinverse(now[j.a].q), tg[j.b]);
                if (rel.x * w.x + rel.y * w.y + rel.z * w.z + rel.w * w.w < 0.0f) w = Quat{-w.x, -w.y, -w.z, -w.w};
                rel = bromath::qnorm(Quat{rel.x + (w.x - rel.x) * hw, rel.y + (w.y - rel.y) * hw,
                                          rel.z + (w.z - rel.z) * hw, rel.w + (w.w - rel.w) * hw});
            }
        }
        // (Each bend about its own up; its front bends a third as far, its head held on its way.)
        if (chain) {
            const float s = chainAt_[j.b], ang = waveNow_ * (0.33f + 0.67f * std::min(1.0f, s / 0.3f)) *
                std::sin(wavePhase_ - 6.2831853f * opts_.waves * s);
            rel = bromath::qnorm(qmul(rel, bromath::qaxisAngle(kUp, ang)));
        }
        const Quat rel0 = qmul(qinverse(tg0_[j.a]), tg0_[j.b]);
        const Quat ca = qmul(qinverse(tg0_[j.a]), rot0_[j.a]);
        const Quat d = bromath::qnorm(qmul(qmul(qinverse(ca), qmul(rel, qinverse(rel0))), ca));
        if (j.hinge) {
            const Vec3 axis = qrotate(qinverse(rot0_[j.a]), qrotate(tg0_[j.b], kLeft));
            const float ang = 2.0f * std::atan2(vdot(axis, Vec3{d.x, d.y, d.z}), d.w);
            world.setJointTarget(j.id, wrapPi(ang), hz, 1.0f, most, true);
        } else {
            const float r[4] = {d.x, d.y, d.z, d.w};
            world.setJointRotation(j.id, r, hz, 1.0f, most, true);
        }
    }

    // Scales (legless): each part of it on the ground is gripped across it, up to `scales` of its weight, and slides along
    // it (on its friction): so its bends, pushing back across, drive it on. (Gripped all ways alike, it wriggled in place.)
    if (chain && opts_.scales > 0.0f) {
        for (int b = 0; b < bones_; ++b) {
            if (body_[b] == dynamics::kWorld) continue;
            const Vec3 ax = qrotate(qs[b], kUp);
            const float low = centres[b].y - half_[b] * std::fabs(ax.y) - radius_[b];
            if (low > groundY_ + 0.005f) continue;
            Vec3 along{ax.x, 0.0f, ax.z};
            const float al = vlen(along);
            if (al < 0.3f) continue;
            along = along * (1.0f / al);
            float lin[3], ang[3];
            world.velocity(body_[b], lin, ang);
            const Vec3 v{lin[0], 0.0f, lin[2]}, across = v - along * vdot(v, along);
            const float most = opts_.scales * mass_[b] * kGravity, c = most / 0.05f;
            Vec3 f = across * -c;
            if (vlen(f) > most) f = f * (most / vlen(f));
            float ff[3], at[3];
            put(ff, f);
            put(at, centres[b]);
            world.applyForce(body_[b], ff, at);
        }
    }

    // Where its weight is, where the rig would have it, and how both go.
    const Vec3 com = comOf(centres);
    std::vector<Vec3> wantAt(bones_, Vec3{0, 0, 0});
    for (int b = 0; b < bones_; ++b)
        if (body_[b] != dynamics::kWorld) wantAt[b] = tp[b] + qrotate(qmul(tg[b], qinverse(tg0_[b])), centre0_[b] - at0_[b]);
    want_ = comOf(wantAt);
    const bool first = !started_;
    // Swing: a swinging foot is drawn to where its rig has it in the world, by its leg's own muscles (on the foot one
    // way, on the trunk at its hip the other). Its joints alone, following the rig's turns from a trunk that rolled,
    // set it down under the rolled hip: a fox's fore landed 5 cm in from where it was aimed, and it fell over it.
    if (footWant_.size() != foot_.size()) footWant_.assign(foot_.size(), Vec3{0, 0, 0});
    // (How far into running its gait is: 0 walking, 1 trotting and on.)
    const float runShare = std::clamp(rig.gaitLevel(), 0.0f, 1.0f);
    if (opts_.swingHz > 0.0f) {
        const float w = 6.2831853f * opts_.swingHz * rate_;
        const auto& fs = rig.feet();
        for (size_t l = 0; l < foot_.size() && l < fs.size(); ++l) {
            const int fb = foot_[l], top = legTop_[l], hip = parent_[top];
            // (Across the ground only: where it lands is what holds it up; how high it lifts is its joints'.)
            const Vec3 aim{fs[l].at.x, centres[fb].y, fs[l].at.z};
            const Vec3 aimV = first ? Vec3{0, 0, 0} : (aim - footWant_[l]) * (1.0f / dt);
            footWant_[l] = aim;
            // (Rising, its legs still folded and light, its feet are drawn out from under it to where its rig stands
            // them: risen on them as they lay, near its middle, a deer rolled over.)
            const bool drawn = fs[l].lifted || (phase_ == Phase::Rise && tuck_ > 0.3f);
            if (fallen_ || !drawn || hip < 0 || body_[fb] == dynamics::kWorld || body_[hip] == dynamics::kWorld) continue;
            float legMass = 0.0f;
            for (int k : below_[top]) legMass += mass_[k];
            Vec3 f = ((aim - centres[fb]) * (w * w) + (aimV - footV_[l]) * (2.0f * w)) * legMass;
            f.y = 0.0f;
            // (At most `swingMost` times its leg's weight: what pulls the foot pushes its trunk back at the hip. Fitted
            // with the rest, it is quick (75 Hz) and held to 2.8 times: in effect a pull of that much toward its aim.)
            // (Running, runSwingMost: its swings quicker, its feet must be drawn harder.)
            const float swingMost = opts_.swingMost + (opts_.runSwingMost - opts_.swingMost) * runShare;
            const float fm = vlen(f), most = swingMost * legMass * kGravity;
            if (fm > most) f = f * (most / fm);
            float fa[3], fr[3], pa[3], ph[3];
            put(fa, f);
            put(fr, f * -1.0f);
            put(pa, centres[fb]);
            put(ph, now[top].at);
            world.applyForce(body_[fb], fa, pa);
            world.applyForce(body_[hip], fr, ph);
        }
    }
    const Vec3 vel = first ? Vec3{0, 0, 0} : (com - lastCom_) * (1.0f / dt);
    const Vec3 wantVel = haveWant_ ? (want_ - lastWant_) * (1.0f / dt) : Vec3{0, 0, 0};
    lastCom_ = com;
    // Pace: its rig asked for more than it is told by what its body has fallen short of it, summed (`pace` of it a
    // second, at most as much again). Its rig follows its body along its way each step (follow()), so its standing legs
    // aim where they already are and nothing in them drives it on: a fox walked 0.38 m/s of 0.5, a hexa 0.16 of 0.5.
    // Asked more, it strides on as an animal does. (Pushed on through its standing hips instead, it fell.) At 0.5 a hexa
    // walked 0.48 m/s of 0.5 and a deer 0.94 of 0.9, all of 8 standing; but a horse asked 1.1 fell (2 of 8 stood) and a
    // fox did (at 0.5 m/s, 7 of 24 on the flat where 24, none over rough land where 20, at a cap of 0.15 still 9), so it
    // is the creature's to take: off unless asked.
    if (opts_.pace > 0.0f && !first) {
        const Vec3 hd{std::sin(rig.yaw()), 0.0f, std::cos(rig.yaw())};
        paceV_ += (vdot(vel, hd) - paceV_) * std::min(1.0f, dt);
        const float go = std::max(0.0f, rig.going);
        paceI_ = go > 0.0f ? std::clamp(paceI_ + (go - paceV_) * opts_.pace * rate_ * dt, 0.0f, go) : 0.0f;
        rig.paceAdd = paceI_;
    }
    started_ = true;
    const Vec3 F = kG * -total_ + (want_ - com) * (60.0f * rate_ * rate_ * total_) + (wantVel - vel) * (8.0f * rate_ * total_);
    // Its trunk turned as the rig has it: the moment (about its centre of mass) that turns it there.
    const int tb = trunkBone_;
    const Quat qNow = now[tb].q, qErr = qmul(tg[tb], qinverse(qNow));
    const float sg = qErr.w < 0.0f ? -1.0f : 1.0f;
    const Vec3 errAxis = Vec3{qErr.x, qErr.y, qErr.z} * (2.0f * sg);
    trunkErr_ = errAxis;
    Vec3 spin{0, 0, 0};
    {
        const Quat dq = qmul(qNow, qinverse(lastQ_));
        const float s = dq.w < 0.0f ? -1.0f : 1.0f;
        if (!first) spin = Vec3{dq.x, dq.y, dq.z} * (2.0f * s / dt);
        lastQ_ = qNow;
    }
    // (In its trunk's own axes, each as hard to turn as it is.)
    // (`righting` times as quick: asked through the feet, hard righting threw it about.)
    const float rs = opts_.righting * rate_;
    const Vec3 want = qrotate(qinverse(qNow), errAxis * (80.0f * rs * rs) - spin * (14.0f * rs));
    const Vec3 M = qrotate(qNow, Vec3{inertia_[0][0] * want.x, inertia_[1][1] * want.y, inertia_[2][2] * want.z});

    // Its feet down, as its rig has them.
    const auto& feet = rig.feet();
    std::vector<int> standing;
    // (Once it is down, its trunk over 1 rad from upright as its rig has it, it is limp: its legs push nothing. Its rig
    // still had its feet down under it, and pushing through them, a fallen fox's legs took 15 kN and threw it 10 m.
    // Taken from its feet's contacts instead, its feet landing pushed a step late and 8 of 8 walking fell.)
    recover(world, rig, qErr, vel, spin, dt);
    // (Turned round by a blow, standing, it faces the way it now faces: its rig is set again under it, heading as its
    // trunk heads. Held to its rig's heading, a horse shoved round stood 6 s facing back from it, its joints wrenching
    // it toward a turn of half a circle, and fell.)
    if (phase_ == Phase::Up && !foot_.empty() && std::abs(errAxis.y) > 1.2f) placeUnder(rig, qErr);
    // (Rising, nor does a foot far above where its rig has it: a hexa pushed up off its folded legs went on pushing
    // through feet its rig still had down, the loads those pushes put on its joints with nothing under them, and it
    // hung 40 m up. Kept to rising: walking and falling so, deer and leopards got up fewer times.)
    for (size_t l = 0; l < feet.size() && l < foot_.size() && !fallen_; ++l)
        if (!feet[l].lifted && body_[foot_[l]] != dynamics::kWorld &&
            (phase_ != Phase::Rise || now[foot_[l]].at.y - tp[foot_[l]].y < 0.5f * legRest_[l]))
            standing.push_back(static_cast<int>(l));

    // No hand holds it up, but for `hand`, a measure only (the least that still holds it up says how far its blocks fall
    // short): roll and pitch first, at most its cap, then where it heads with what of the cap is left; spread over the
    // trunk.
    {
        const float cap = opts_.hand * total_ * kGravity * h0_;
        Vec3 t{M.x, 0.0f, M.z};
        const float m = vlen(t);
        if (m > cap && m > 0.0f) t = t * (cap / m);
        const float rp = std::min(m, cap), room = std::sqrt(std::max(0.0f, cap * cap - rp * rp));
        t.y = std::clamp(M.y, -room, room);
        assistNow_ = cap > 0.0f ? vlen(t) : 0.0f;
        assistSum_ += assistNow_;
        ++assistN_;
        if (cap > 0.0f && !trunk_.empty()) {
            float tt[3];
            put(tt, t * (1.0f / static_cast<float>(trunk_.size())));
            for (int b : trunk_) world.applyTorque(body_[b], tt);
        }
    }

    // Where it catches itself: the point its centre of mass, going as it goes against the rig, comes to rest over. Its
    // swinging feet are set down that much further (going only: standing, it holds itself on its feet).
    // (It is going once it goes 0.6 of its height a second; a foot is set at most a quarter of its height off its aim.)
    // (On one or two feet it cannot hold itself on them, and catches itself so standing too: its feet side by side hold
    // nothing fore and aft, and a faun stood still tipped back and was down in 0.7 s; stepping, it stood 2.8-4 s.)
    const bool biped = foot_.size() == 1 || foot_.size() == 2;
    const float moving = biped ? 1.0f : std::min(1.0f, rig.speed() / (0.6f * h0_));
    // (Stopped, its feet stay down out of their turn: a stopped fox shoved 1 N s, already back over its feet, stepped on
    // its rig's stretch, and lifting a foot on feet 8 cm apart, rolled over. It holds 0.75 N s still. On two, they step.)
    rig.stillFeet = !biped;
    // (And it stands wider than its bones, by `stance`: on a fox's feet 8 cm apart, one hind up left its weight on the
    // edge of the three down. Its feet set out by 0.02 of its height, turning 0.3 rad/s at 0.3 m/s 18 of 24 walked 30 s
    // where 4 had.)
    rig.stanceOut = opts_.stance * h0_;
    {
        const float h = std::max(0.05f, com.y - rig.y()), most = 0.25f * h0_;
        const Vec3 cp = (com - want_) + (vel - wantVel) * std::sqrt(h / kGravity);
        rig.stepX = moving * std::clamp(opts_.stepGain * cp.x, -most, most);
        rig.stepZ = moving * std::clamp(opts_.stepGain * cp.z, -most, most);
    }

    // The ground's push at each standing foot: the least that gives F and M together. A foot that lies long along the
    // ground (each way more than twice as long as it is thick) stands at its heel and its toe; a paw, at its middle.
    // (At its middle only, a hare's long hind feet stood just ahead of its weight: none of its pushes could hold it,
    // and it tipped back onto its heels and over in 0.6 s; on heel and toe, 8 of 8 stand. At once as long as thick, a
    // fox's paws were split too, and over the land it walked and turned a little less well.)
    std::vector<Vec3> contact;
    std::vector<int> contactLeg;
    for (int l : standing) {
        const int f = foot_[l];
        const Vec3 c = centres[f], half = c - now[f].at;
        if (std::hypot(half.x, half.z) > 2.0f * radius_[f]) {
            contact.push_back(Vec3{c.x - half.x, feet[l].at.y, c.z - half.z});
            contact.push_back(Vec3{c.x + half.x, feet[l].at.y, c.z + half.z});
            contactLeg.push_back(l);
        } else {
            contact.push_back(Vec3{c.x, feet[l].at.y, c.z});
        }
        contactLeg.push_back(l);
    }
    std::vector<Vec3> pushes;
    {
        // Each standing leg a spring: its share of the weight, toward the length its rig's shape gives it now.
        std::fill(legForce_.begin(), legForce_.end(), 0.0f);
        const float share = standing.empty() ? 0.0f : total_ * kGravity / static_cast<float>(standing.size());
        std::vector<Vec3> springs;
        for (size_t s = 0; s < standing.size(); ++s) {
            const int l = standing[s];
            motor::LegSpringIn in;
            in.hip = now[legTop_[l]].at;
            in.foot = now[foot_[l]].at;
            const float L = vlen(in.hip - in.foot);
            in.want = vlen(tp[legTop_[l]] - tp[foot_[l]]);
            in.rate = (L - legLen_[l]) / dt;
            in.share = share;
            // (Its stiffness: legStiffness of the weight over its length, as if two legs carried it; running, runStiffness.
            // Walking, its legs are struts it vaults over; trotting, springs it bounces on: a fox trotting 1.1-2 m/s on
            // legs of 28 fell, 8 to 13 of 24 standing 20 s; on legs of 7-10 none of the fit's fell in 16 s.)
            const float legK = opts_.legStiffness + (opts_.runStiffness - opts_.legStiffness) * runShare;
            in.k = legK * total_ * kGravity / (2.0f * legRest_[l]);
            in.c = opts_.legDamping * 2.0f * std::sqrt(in.k * total_ / std::max(1.0f, static_cast<float>(standing.size())));
            motor::LegSpringOut o = motor::legSpring(in);
            // (Getting up, no leg pushes more than twice its whole weight: rising on two of its six legs, their springs
            // closing fast, a hexa's took 7 kN, seven times its weight, on one, and threw it 3 m up. Walking it is not
            // held so: trotting, foxes stayed up a little less often.)
            const float strongest = 2.0f * total_ * kGravity;
            if (phase_ != Phase::Up && o.force > strongest) { o.push = o.push * (strongest / o.force); o.force = strongest; }
            // (Shared between its heel and its toe, where it stands on both.)
            const int at = static_cast<int>(std::count(contactLeg.begin(), contactLeg.end(), l));
            for (int k = 0; k < at; ++k) springs.push_back(o.push * (1.0f / static_cast<float>(at)));
            legForce_[l] = o.force;
            legStretch_[l] = o.stretch;
        }
        for (size_t l = 0; l < foot_.size(); ++l) legLen_[l] = vlen(now[legTop_[l]].at - now[foot_[l]].at);

        // Posture and righting, through the feet that are down: the pushes nearest the springs' that, together, also
        // draw its weight back over its feet (F across) and turn its trunk back (M). (Twisted at its hips instead, the
        // trunk and legs tipped over its outer feet as one: a fox's feet stand 6 cm apart, so holding its roll takes
        // feet loaded unevenly and pushing across, as many as are down at once.)
        Vec3 up{0, 0, 0};
        for (const Vec3& s : springs) up = up + s;
        solvePushes(contact, com, Vec3{F.x, up.y, F.z}, M, pushes, &springs);
        rightingNow_ = vlen(M);
        rightingSum_ += rightingNow_;
    }
    pushMost_ = 0.0f;
    for (const Vec3& p : pushes) pushMost_ = std::max(pushMost_, vlen(p));
    askF_ = askM_ = Vec3{0, 0, 0};
    for (size_t s = 0; s < pushes.size(); ++s) { askF_ = askF_ + pushes[s]; askM_ = askM_ + vcross(contact[s] - com, pushes[s]); }

    // Each joint carries its load: what hangs below it pulls down; what of the ground's push comes up through it holds it.
    // (Legless, it lies on the ground along it all and that holds it up: carried as if it hung from its root, its chain
    // levered itself off the ground and was thrown half a metre. Down, it lies on the ground as it fell and carries
    // nothing: carrying its legs as if they hung, a fallen deer rocked on its side and never lay still.)
    for (const Joint& j : joints_) {
        if (foot_.empty() || fallen_) break;
        const Quat aTurn = qmul(qs[j.a], qinverse(rot0_[j.a]));
        const Vec3 pj = centres[j.a] + qrotate(aTurn, at0_[j.b] - centre0_[j.a]);
        Vec3 tau{0, 0, 0};
        for (int k : below_[j.b]) tau = tau - vcross(centres[k] - pj, kG * mass_[k]);
        for (size_t s = 0; s < contact.size(); ++s) {
            const int f = foot_[contactLeg[s]];
            if (std::find(below_[j.b].begin(), below_[j.b].end(), f) != below_[j.b].end())
                tau = tau - vcross(contact[s] - pj, pushes[s]);
        }
        float t[3], nt[3];
        put(t, tau);
        put(nt, tau * -1.0f);
        world.applyTorque(body_[j.b], t);
        world.applyTorque(body_[j.a], nt);
    }
}

void CreatureBody::follow(CreatureRig& rig, dynamics::World& world) {
    std::vector<BoneTurn> now;
    bodyBones(world, now);
    std::vector<Vec3> centres(bones_, Vec3{0, 0, 0});
    for (int b = 0; b < bones_; ++b) {
        if (body_[b] == dynamics::kWorld) continue;
        const dynamics::Pose p = world.pose(body_[b]);
        centres[b] = Vec3{p.p[0], p.p[1], p.p[2]};
    }
    // The rig follows the body along where it heads (across, the rig's line is what the body is drawn back to, and gives).
    const Vec3 com = comOf(centres);
    // (On one or two feet, standing too: its rig goes where it goes, so its catching steps are taken from where it is.)
    const float moving = foot_.size() == 1 || foot_.size() == 2 ? 1.0f : std::min(1.0f, rig.speed() / (0.6f * h0_));
    const Vec3 hd{std::sin(rig.yaw()), 0.0f, std::cos(rig.yaw())}, side{hd.z, 0.0f, -hd.x};
    const float along = moving * vdot(com - want_, hd);
    // (Across, the rig follows its body `follow` times its pace, v^2 / (g h), of the way each step. Drawn back to a rig
    // that lagged, and stepping from it, a walking fox's sway grew half again each stride and none of 8 walked 10 s with
    // no hand. Followed at once, it stopped catching itself. Walking slowly it lets its sway run longer.)
    // (Its motor's defaults were fitted together: candidates walking foxes with no hand at 0.3-0.6 m/s over rough land
    // (rising 12%, 5% across, bumps of 3 cm), turning 0.3 rad/s, straight on the flat, and trotting, kept by how long
    // they stayed up; with its joints' stiffness, its standing hips' and its righting. Of 24 walking 30 s: on the flat
    // 18-24 from 0.2 to 0.7 m/s; turning at 0.3 m/s, 24; over the land, 17 at 0.5 m/s, 22 at 0.3 (with its steady head,
    // 19-22, 23, 21 and 22); stopping and starting
    // every 4 s, 24. The fit stood its feet wide, an eighth of its height further out each side: at a fiftieth, over the land at
    // 0.3, 1 of 24.)
    const float fr = rig.speed() * rig.speed() / (kGravity * h0_);
    const float acrossRate = std::min(0.5f, opts_.follow * fr);
    const float across = moving * acrossRate * vdot(com - want_, side);
    const Vec3 by = hd * along + side * across;
    rig.shift(by.x, by.z);
    lastWant_ = want_ + by;
    haveWant_ = true;

    // Its footfalls, from its feet's contacts: down the step a foot presses the ground (at least 2% of its weight), as
    // fast as it was coming down; lifted once it has not pressed for 0.06 s. (A fox's paw, set down walking, bounced
    // off for 0.02-0.05 s and down again: heard as two steps. A swing is 0.2 s and more.)
    rig.dropFootfalls();
    if (footDown_.size() != foot_.size()) { footDown_.assign(foot_.size(), 0); footOff_.assign(foot_.size(), 0.0f); }
    if (footVy_.size() != foot_.size()) footVy_.assign(foot_.size(), 0.0f);
    std::vector<dynamics::Press> rows;
    gotF_ = gotM_ = Vec3{0, 0, 0};
    const float perDt = lastDt_ > 0.0f ? 1.0f / lastDt_ : 0.0f;
    for (size_t l = 0; l < foot_.size(); ++l) {
        const std::uint32_t fb = body_[foot_[l]];
        if (fb == dynamics::kWorld) continue;
        world.pressing(fb, rows);
        float up = 0.0f;
        Vec3 at{0, 0, 0};
        for (const dynamics::Press& r : rows) {
            const Vec3 f = Vec3{r.impulse[0] + r.friction[0], r.impulse[1] + r.friction[1], r.impulse[2] + r.friction[2]} * perDt;
            gotF_ = gotF_ + f;
            gotM_ = gotM_ + vcross(Vec3{r.point[0], r.point[1], r.point[2]} - com, f);
            up += r.impulse[1];
            at = at + Vec3{r.point[0], r.point[1], r.point[2]} * std::max(0.0f, r.impulse[1]);
        }
        const bool pressed = up > 0.02f * total_ * kGravity * lastDt_;
        if (!feetKnown_) { footDown_[l] = pressed; continue; }
        if (pressed) {
            footOff_[l] = 0.0f;
            // (A swinging foot that strikes the ground before its swing is half done: a stumble.)
            if (!footDown_[l] && l < rig.feet().size() && rig.feet()[l].lifted && rig.feet()[l].swingS < 0.5f) ++stumbles_;
            if (!footDown_[l]) {
                footDown_[l] = 1;
                rig.addFootfall({static_cast<int>(l), 1, at * (1.0f / up), rig.speed(), std::max(0.0f, -footVy_[l])});
            }
        } else if (footDown_[l] && (footOff_[l] += lastDt_) >= 0.06f) {
            footDown_[l] = 0;
            rig.addFootfall({static_cast<int>(l), 0, centres[foot_[l]], rig.speed(), 0.0f});
        }
    }
    feetKnown_ = true;

    // The skin from the bodies: a rider as its parent's body carries it, turned and placed from it as the rig has it.
    const std::vector<Quat>& rt = rig.turns();
    const std::vector<Vec3>& rp = rig.places();
    std::vector<Quat> turn(bones_);
    std::vector<Vec3> at(bones_);
    for (int b = 0; b < bones_; ++b) {
        if (body_[b] != dynamics::kWorld) { turn[b] = now[b].q; at[b] = now[b].at; continue; }
        const int p = parent_[b];
        if (p < 0) { turn[b] = rt[b]; at[b] = rp[b]; continue; }
        const Quat carry = qmul(turn[p], qinverse(rt[p]));
        turn[b] = bromath::qnorm(qmul(carry, rt[b]));
        at[b] = at[p] + qrotate(carry, rp[b] - rp[p]);
    }
    rig.poseFrom(turn, at);
}

} // namespace bro::scene::creature
