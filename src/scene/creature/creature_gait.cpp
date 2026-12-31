// creature_gait.cpp — how a creature goes: its speed and its turn, its feet
// set down and lifted as its gait has them, and its body over them.

#include "scene/creature/creature_math.h"
#include "scene/creature/creature_rig.h"

#include <cmath>

namespace bro::scene::creature {

// The longest a foot takes to swing, seconds, a walk's step: slowing, it shortens its steps, not
// its swings. (Its cycle slowed with its speed, a trot pulled up hard hung a foot in the air for a
// second and more, the beast stood on three bent legs; now the foot is down and waits.)
constexpr float kSwingMost = 0.4f;

float CreatureRig::groundAt(float x, float z) const {
    float y = 0.0f;
    if (ground_ && ground_->heightAt(x, z, y)) return y;
    return 0.0f;
}

Vec3 CreatureRig::under(int leg, float ahead, float turnAhead, float wide) const {
    Vec3 r = def_.bones[def_.legs[leg].bones.back()].rest;
    r.x += r.x < 0.0f ? -(wide + stanceOut) : wide + stanceOut;
    const float mid = yaw_ + 0.5f * turnAhead, yaw = yaw_ + turnAhead;
    const float ox = x_ + ahead * std::sin(mid), oz = z_ + ahead * std::cos(mid);
    const float s = std::sin(yaw), c = std::cos(yaw);
    const float x = ox + r.x * c + r.z * s, z = oz - r.x * s + r.z * c;
    return {x, groundAt(x, z), z};
}

Vec3 CreatureRig::footing(int leg, Vec3 to) const {
    // Not where the ground falls away below the body's plane farther than the
    // leg can reach down: back toward under the body till it does not.
    const Vec3 base = under(leg, 0.0f, 0.0f);
    const float s = std::sin(yaw_), c = std::cos(yaw_);
    for (int k = 0; k <= 4; ++k) {
        const float t = 1.0f - 0.25f * static_cast<float>(k);
        Vec3 p = bromath::vlerp(base, to, t);
        p.y = groundAt(p.x, p.z);
        const float dx = p.x - x_, dz = p.z - z_;
        const float plane = planeH_ + planeF_ * (dx * s + dz * c) + planeL_ * (dx * c - dz * s);
        if (plane - p.y <= footDrop_[leg]) return p;
    }
    return base;
}

void CreatureRig::move(float dt) {
    if (lastDrive_ == Drive::Free) {
        // Come down: each foot where it lands, under it.
        for (size_t l = 0; l < feet_.size(); ++l) {
            Foot& f = feet_[l];
            f.at = f.from = under(static_cast<int>(l), 0.0f, 0.0f);
            f.yaw = yaw_;
            f.lifted = f.forced = f.hold = false;
            f.lift = f.stretch = f.slid = f.roll = 0.0f;
            footfalls_.push_back({static_cast<int>(l), 1, f.at, speed_});
        }
        lastDrive_ = Drive::Walk;
    }
    const float most = def_.accel * dt;
    const float go = held ? 0.0f : going;
    speed_ += std::clamp(go + (held ? 0.0f : paceAdd) - speed_, -most, most);
    // (Its gait by what it is told: kept to its pace uphill, a walking fox asked 0.5 broke into its trot and fell.)
    told_ += std::clamp(go - told_, -most, most);
    if (!held) yaw_ = wrapPi(yaw_ + turn * dt);
    x_ += speed_ * std::sin(yaw_) * dt;
    z_ += speed_ * std::cos(yaw_) * dt;
}

void CreatureRig::stepFeet(float dt) {
    if (def_.legs.empty()) return;
    const auto& G = def_.gaits;
    // Which two gaits it is between, and how far on (past its last pair, all the
    // way into the faster; below its first, none).
    int lo = 0, hi = G.size() > 1 ? 1 : 0;
    float k = 0.0f;
    for (size_t i = 1; i < G.size(); ++i) {
        const float w = smooth(G[i].from, G[i].speed, told_);
        if (w <= 0.0f) break;
        lo = static_cast<int>(i) - 1; hi = static_cast<int>(i); k = w;
    }
    // (Waiting to pass into the next pair, it eases there quicker: one pair after another at its
    // own pace, a horse pulled up from a gallop was still trotting, flights and all, at a walk's
    // speed, half a second behind its going.)
    float ease = 8.0f;
    if (lo != gaitLo_ || hi != gaitHi_) {
        // Into the next pair up (or down) only once it has eased wholly into the
        // gait the two share, so its blend never jumps; till then, on toward it.
        const bool pair = gaitLo_ != gaitHi_;
        if (pair && lo == gaitHi_ && gaitK_ < 0.99f) { lo = gaitLo_; hi = gaitHi_; k = 1.0f; ease = 20.0f; }
        else if (pair && hi == gaitLo_ && gaitK_ > 0.01f) { lo = gaitLo_; hi = gaitHi_; k = 0.0f; ease = 20.0f; }
        else {
            gaitK_ = !pair ? k : lo == gaitHi_ ? 0.0f : hi == gaitLo_ ? 1.0f : k;
            gaitLo_ = lo; gaitHi_ = hi;
        }
    }
    gaitK_ += (k - gaitK_) * std::min(1.0f, ease * dt);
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
    // (The cycle a swing of at most kSwingMost takes, its gait's share of it off the ground.)
    const float stillRate = (1.0f - mix(a.duty, b.duty, K)) / kSwingMost;
    float rate = speed_ > 0.08f ? std::max(0.5f, speed_ / len)
               : (astray > 0.08f * a.stride[0] || anyLifted) ? std::max(0.6f, stillRate) : 0.0f;
    // A standing foot past reach (left behind as it slowed, or turned from): step sooner.
    // (Eased into and out of, so its cycle never lurches and its body's rise and fall and its
    // pitch with it: over some 40 ms, walking as running. Taken at once walking, a walk's feet a
    // little short at the ends of their stances threw its cycle between 0.75 and 1.6 a second in
    // pulses, its trunk tipping and snapping back; over an eighth of a second, too slow for a
    // foot left behind, its feet stood on stretched and it walked crouched 6 to 12 cm.)
    hurry_ += ((reachShort_ > 0.01f ? 1.0f : 0.0f) - hurry_) * std::min(1.0f, 25.0f * dt);
    rate = std::max(rate, mix(rate, 1.6f, hurry_));
    // (Held, down or getting up, it takes no steps: knocked down while walking, one foot always up kept its stepping
    // going, and its legs paddled a leopard along on its belly so it never lay still to rise. Walking 0.5 m/s and shoved
    // down, of 8 bears 8 got up where none had, of 8 leopards 5, of 8 deer 4.)
    if (held) rate = 0.0f;
    // Running past its gait's own speed, its stride lengthens and its stances shorten, as
    // the root of how much longer its stride is: each foot stands a little further than it
    // did at that speed, its flights a little longer.
    auto dutyOf = [&](const GaitDef& g) {
        const float run = std::clamp((0.6f - g.duty) / 0.1f, 0.0f, 1.0f);
        const float at = g.stride[0] + g.stride[1] * g.speed, now = g.stride[0] + g.stride[1] * std::max(speed_, g.speed);
        return g.duty * mix(1.0f, std::max(0.65f, std::sqrt(at / std::max(now, 0.05f))), run);
    };
    const float dutyA = dutyOf(a), dutyB = dutyOf(b);
    // (Stopped, the steps that set its feet back under it are a walk's, its slowest gait's stances
    // and order, whatever gait it is still easing down from: a gallop's short stances there threw
    // a standing horse off all four feet.)
    const bool settling = speed_ <= 0.08f;
    const float duty = settling ? std::max(mix(dutyA, dutyB, K), G[0].duty) : mix(dutyA, dutyB, K);
    // Its feet go by one gait's phases, the nearer's. Taking up another's, that gait's phases are
    // shifted on the cycle to where its feet already are, as near as the two orders allow: taken
    // up as they stood, every foot's place jumped at once, one a quarter of a cycle, kept standing
    // as its body ran on past it, then thrown 1.7 m in a swing, the beast stood on one foot
    // meanwhile. (Of the shifts, the one that moves its feet least, a foot set back counting
    // most: a standing one stands on as its body goes on, stretched behind; a swinging one lands
    // and waits, as long. One set on is hurried, no faster than a swing goes.)
    if (gaitOff_.size() != G.size()) gaitOff_.assign(G.size(), 0.0f);
    const int set = settling ? 0 : K > 0.5f ? gaitHi_ : gaitLo_;
    if (phaseSet_ >= 0 && phaseSet_ < static_cast<int>(G.size()) && set != phaseSet_) {
        float best = 0.0f, bestCost = 1e9f;
        for (int k = 0; k < 64; ++k) {
            const float shift = static_cast<float>(k) / 64.0f;
            float cost = 0.0f;
            for (size_t l = 0; l < feet_.size(); ++l) {
                const float was = G[phaseSet_].phases[l] + gaitOff_[phaseSet_];
                float du = G[set].phases[l] + shift - was;
                du -= std::round(du);
                cost += du * du * (du >= 0.0f ? 1.0f : 6.0f);
            }
            if (cost < bestCost) { bestCost = cost; best = shift; }
        }
        gaitOff_[set] = best;
    }
    phaseSet_ = set;
    phaseNow_.resize(feet_.size());
    for (size_t l = 0; l < feet_.size(); ++l) {
        const float p = G[set].phases[l] + gaitOff_[set];
        phaseNow_[l] = p - std::floor(p);
    }
    const std::vector<float>& phases = phaseNow_;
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
    // A swing `t` of the way through (of `dur` s): the foot comes on toward
    // where it will be set down by what its swing has come on since the last
    // step, never back, and no faster, nor sooner up to speed, than a swing
    // of its pace comes, so a gait that changes its phases (or a start) under
    // it does not throw it.
    // (`early`: s its swing ends before its gait has it down, which it stands as well: aimed for
    // the middle of its gait's stance alone, a trotting horse's swing, done in 0.4 s of the 0.52
    // its gait gives it, set each foot down 30 cm short of that, then stood on it till a metre
    // behind its hip, 3 cm past all its reach, and the horse trotted crouched 9 cm.)
    auto swing = [&](Foot& f, int l, float t, float togo, float dur, float early = 0.0f) {
        const float ahead = togo + 0.5f * (duty / std::max(rate, 0.5f) + early);
        // (Going fast, a leg with `out` sets its foot down that much wider: a hind
        // landing beside the print its fore has just left, not on its heel.)
        const float wide = def_.legs[l].out * std::clamp((0.6f - duty) / 0.2f, 0.0f, 1.0f);
        // (Set down past that by `stepX/Z`: a body that keeps its own balance steps where it catches itself.)
        Vec3 u = under(l, speed_ * ahead, turn * ahead, wide);
        u.x += stepX; u.z += stepZ;
        const Vec3 aim = footing(l, u);
        if (f.swingS <= 0.0f && f.swingV <= 0.0f) f.to = aim;
        f.to = f.to + (aim - f.to) * std::min(1.0f, 10.0f * dt);
        // (Stopped with its time up, or going and well past it, it is set down where it is: reached
        // out ahead for the pace it had, its aim came back under it as it slowed, and the foot
        // walked back through the air after it, held up half a second and more.)
        // (Not where it is behind its hip, though: running on, it would stand there out of reach,
        // dragged.)
        const Vec3 hip = under(l, 0.0f, 0.0f);
        const bool notBehind = (f.at.x - hip.x) * std::sin(yaw_) + (f.at.z - hip.z) * std::cos(yaw_) > 0.0f;
        if ((settling && t >= 1.0f) || (f.swingT > 1.3f && notBehind)) f.to = Vec3{f.at.x, groundAt(f.at.x, f.at.z), f.at.z};
        const Vec3 to = f.to;
        const float d = std::max(dur, 0.05f);
        const float v = std::clamp((smooth(0.05f, 0.95f, t) - f.swingS) / dt, 0.0f, std::min(1.8f / d, f.swingV + 8.0f / (d * d) * dt));
        f.swingV = v;
        float s = std::min(1.0f, f.swingS + v * dt);
        float share = f.swingS < 0.9999f ? std::min(1.0f, (s - f.swingS) / (1.0f - f.swingS)) : 1.0f;
        // (Where it is going may move under it late in its swing: it goes no
        // faster than its swing's own peak pace, and is not done till there.)
        const Vec3 move = (to - f.at) * share;
        const float most = 2.0f * std::max(bromath::vlen(to - f.from), 0.05f) / d * dt, far = bromath::vlen(move);
        if (far > most) {
            share *= most / far;
            s = f.swingS + (1.0f - f.swingS) * share;
        }
        f.at = f.at + (to - f.at) * share;
        // (It comes round to where its body will point halfway through its stance, as its place does.)
        f.yaw = wrapPi(f.yaw + wrapPi(yaw_ + turn * ahead - f.yaw) * share);
        // (Never through a rise in the ground between where it lifted and where it is set down.)
        f.at.y = std::max(f.at.y, groundAt(f.at.x, f.at.z));
        f.swingS = std::min(s, far > most ? 0.998f : 1.0f);
        // (Still well short of where it goes, it is held up by how far it has yet to go, coming
        // down over its last stretch: lifted by its swing's arc alone, a foot chasing an aim its
        // body moved on skated along the ground at the end of its swing, half a metre.)
        const float togoNow = bromath::vlen(Vec3{to.x - f.at.x, 0.0f, to.z - f.at.z});
        const float chase = std::min(0.5f, 4.0f * togoNow / std::max(bromath::vlen(to - f.from), 0.1f));
        f.lift = std::max(std::sin(kPi * f.swingS), f.swingS > 0.5f ? chase : 0.0f) * lift;
        f.fold = std::sin(kPi * std::min(1.0f, f.swingS * 1.25f)) * foldBy;
    };
    // (Running, as long as its gait has it up, to 0.6 s: held to a walk's kSwingMost, a trotting
    // horse's feet came down 0.12 s before their gait had them, and stood those too, 47% of its
    // cycle for its gait's 40%, a metre and more behind its hips by their ends, and it trotted
    // crouched 9 cm to reach them.)
    const float swingDur = std::min(duty < 0.6f ? 0.6f : kSwingMost, (1.0f - duty) / std::max(rate, 1e-3f));
    auto land = [&](Foot& f, int l) {
        f.lifted = false;
        f.at.y = groundAt(f.at.x, f.at.z);
        f.lift = 0.0f;
        footfalls_.push_back({l, 1, f.at, speed_});
    };
    for (size_t l = 0; l < feet_.size(); ++l) {
        Foot& f = feet_[l];
        const int li = static_cast<int>(l);
        const float u = std::fmod(round_ + phases[l], 1.0f);
        f.stanceU = rate > 0.0f && u < duty ? u / duty : 0.0f;
        f.stanceDur = rate > 0.0f ? duty / rate : 0.0f;
        // Stretched past reach (left behind as it slowed or turned): it steps now, out of turn.
        // (Only while as many stand as its legs need: a biped never lifts both;
        // one stretched far, as it bolts, goes while any other stands.)
        int up = 0;
        for (const Foot& o : feet_) up += o.lifted ? 1 : 0;
        const int legsN = static_cast<int>(feet_.size());
        // (Running, any stretch past reach is far: it has flights, and a foot dragged on the
        // ground behind it, as its gait's phases change under it, is worse than one more up.
        // So is one stood a good deal longer than its gait's stance: a change of phases kept it
        // down while its body ran on.)
        const bool running = duty < 0.6f;
        f.downFor = f.lifted ? 0.0f : f.downFor + dt;
        // (Twice: at 1.25 times, a trotting horse's feet, standing 46% of its cycle for its gait's
        // 40%, were thrown up a little early every stride, and its trot broke up into a shuffle.)
        const bool stood = running && rate > 0.5f && f.downFor > 2.0f * duty / rate;
        // (Walking, one its body has let down for, past its reach by more than half as much as it
        // may let down if it stood up, steps: slowing, its cycle slowed with it, and a hind stood
        // on till 67 cm behind its place, the horse crouched 12 cm over it, braced, not standing.)
        const bool strayed = !running && f.stretch + dipped_ > 0.5f * def_.dip;
        // (With a body that stands itself, stopped, none steps out of its turn: see CreatureBody's stillFeet.)
        const bool steady = stillFeet && rate == 0.0f;
        // (A strayed foot steps only as its gait allows feet up, never on a stretch's licence for
        // one more: so allowed, three of a stopping horse's feet were up at once over the fourth.)
        // (A heel rolled up over its toe as far as it goes, and its leg still past reach, is
        // a toe leaving the ground: it steps. Kept to its turn, a slowing fore left behind
        // was dragged, stretched 2 cm past all its reach.)
        const bool toeOff = f.roll > 0.85f * kMaxRoll && f.stretch > -0.01f;
        const bool far = stood || toeOff || f.stretch > (running ? 0.03f : 0.06f);
        // (Stopped, one on more than two legs lifts one foot at a time, however stretched; walking,
        // no more than half its feet, however stretched: one more for a stretch, walking, put both
        // of a slowing horse's fores up together, then a hind with them, on the fourth alone.)
        // (Walking on four, it lifts no foot, in turn or out of it, while the other of its end is up:
        // its gait's phases shifted under it, from a trot's, had a slowing horse's fores up together.)
        bool partnerUp = false;
        if (!running && legsN == 4) {
            const float mid = trunkMiddle().z;
            const bool fore = def_.bones[def_.legs[l].bones.back()].rest.z > mid;
            for (size_t m = 0; m < feet_.size(); ++m)
                if (m != l && feet_[m].lifted && (def_.bones[def_.legs[m].bones.back()].rest.z > mid) == fore) partnerUp = true;
        }
        // (Running in a gait with a flight, the last foot standing, past its reach, steps too: kept
        // down while the rest were up, a leopard speeding up stood its hind on till 12 cm past all
        // its reach, 81 cm behind it, and dragged it 10 cm.)
        const bool flies = running && duty < 0.5f;
        const bool room = !partnerUp && (settling && legsN > 2 ? up == 0
                        : (2 * (up + 1) <= legsN && (legsN > 2 || up == 0)) || (far && running && (up + 1 < legsN || flies)));
        if (!f.lifted && !f.forced && !steady && (!f.hold || far) && (f.stretch > 0.03f || stood || strayed || toeOff) && f.grounded > 0.5f && room) {
            f.forced = true;
            f.hold = false;
            f.lifted = true;
            f.from = f.at;
            f.swingT = 0.0f;
            f.swingS = f.swingV = 0.0f;
            // (Its swing lasts till its gait next has it down, as near as a swing may be long or
            // short: one swinging its own length landed out of turn and was held, stood too long
            // so, was thrown up again, and so on every stride, a leopard's hind a third of a
            // cycle out of its gait for good.)
            f.swingDur = rate > 0.0f ? std::clamp((1.0f - u) / rate, 0.15f, 0.45f)
                                     : std::clamp((1.0f - duty) / std::max(rate, 0.8f), 0.15f, 0.45f);
            footfalls_.push_back({li, 0, f.at, speed_});
        }
        if (f.forced) {
            // (Its gait's pace is that of a hurried step as it is thrown up (`hurry_`), and eases back as
            // it swings: timed once by that, a walking horse's fore came down a sixth of a cycle early,
            // stood so much longer, was stretched and thrown up again, and so on every stride: it limped.)
            if (rate > 0.0f && f.swingT < 1.0f && u > 0.5f * duty) {
                const float gone = f.swingT * f.swingDur;
                f.swingDur = std::clamp(gone + (1.0f - u) / rate, 0.15f, 0.45f);
                f.swingT = gone / f.swingDur;
            }
            f.swingT += dt / f.swingDur;
            const float t = std::min(1.0f, f.swingT);
            swing(f, li, t, (1.0f - t) * f.swingDur, f.swingDur);
            if (t >= 1.0f && f.swingS >= 0.999f) { land(f, li); f.forced = false; f.hold = true; }
            continue;
        }
        if (f.hold) {
            // Down out of turn: it waits for its gait to have it down too.
            if (u < duty || rate == 0.0f) f.hold = false;
            else { f.fold *= std::max(0.0f, 1.0f - 14.0f * dt); continue; }
        }
        if (u < duty || rate == 0.0f) {
            // (A swing its gait has cut short ends before the foot is set down.)
            if (f.lifted && f.swingS < 0.999f) {
                f.swingT = std::max(1.0f, f.swingT + dt / std::max(swingDur, 0.05f));
                swing(f, li, 1.0f, 0.0f, rate > 0.0f ? swingDur : 0.2f);
                continue;
            }
            if (f.lifted) land(f, li);
            f.fold *= std::max(0.0f, 1.0f - 14.0f * dt);
            continue;
        }
        float t = (u - duty) / (1.0f - duty);
        // (Settling its feet under it, stopped, it lifts one at a time: two together, a side's pair,
        // stood it on its other two.)
        // (Nor one that is where it belongs: each lifted in its turn while another was up, some foot
        // was always up, and a horse that had stopped trod on the spot for good.)
        bool placed = false;
        if (settling && !f.lifted) {
            Vec3 home = under(li, 0.0f, 0.0f);
            home.x += stepX; home.z += stepZ;
            home = footing(li, home);
            placed = std::hypot(home.x - f.at.x, home.z - f.at.z) < 0.04f * a.stride[0] && std::fabs(wrapPi(yaw_ - f.yaw)) < 0.15f;
        }
        if (!f.lifted && (placed || (settling && legsN > 2 && up > 0) || partnerUp)) { f.fold *= std::max(0.0f, 1.0f - 14.0f * dt); continue; }
        if (!f.lifted) {
            f.lifted = true;
            f.from = f.at;
            f.swingS = f.swingV = 0.0f;
            f.swingT = 0.0f;
            footfalls_.push_back({li, 0, f.at, speed_});
        } else {
            // Up, its swing goes on at its own pace whatever its gait does: a change of phases that
            // set its place in the cycle back held it hovering, then threw it on to catch up. Done
            // before its gait has it down, it stands and waits for it.
            // (swingT runs on past 1 as it is overdue.)
            f.swingT = std::max(t, f.swingT + dt / std::max(swingDur, 0.05f));
            t = std::min(1.0f, f.swingT);
        }
        if (f.swingT <= 0.0f) f.swingT = t;
        const float togo = (1.0f - t) * swingDur, gaitTogo = (1.0f - u) / std::max(rate, 1e-3f);
        swing(f, li, t, togo, swingDur, std::max(0.0f, gaitTogo - togo));
        if (t >= 1.0f && f.swingS >= 0.999f) { land(f, li); f.hold = true; }
    }
    // Its body's rise and fall, each gait's of its own, blended as its gaits are. (At the
    // pace its speed steps at: a step hurried for a foot past reach does not throw it.)
    // (Never slower than its feet's swings let its cycle go: a running gait's rise and fall grows as
    // its cycle slows, and one reckoned at a crawl's cycle dropped a slowing horse 13 cm.)
    const float paceRate = speed_ > 0.08f ? std::max(stillRate, speed_ / len) : rate;
    float pa = 0.0f, pb = 0.0f, na = 0.0f, nb = 0.0f;
    const float ba = gaitBob(a, dutyA, paceRate, round_ + gaitOff_[gaitLo_], &pa, &na);
    const float bb = gaitBob(b, dutyB, paceRate, round_ + gaitOff_[gaitHi_], &pb, &nb);
    // (Taken from the nearer gait over the most of its blend, crossing over in its middle third:
    // a mix of two rises and falls is neither's fall, and floats it in its flights.)
    const float Kb = smooth(1.0f / 3.0f, 2.0f / 3.0f, K);
    bob_ = std::min(1.0f, speed_) * mix(ba, bb, Kb);
    gaitPitch_ = std::min(1.0f, speed_) * mix(pa, pb, Kb);
    gaitNod_ = std::min(1.0f, speed_) * mix(na, nb, Kb);
}

float CreatureRig::gaitBob(const GaitDef& g, float duty, float rate, float at, float* pitch, float* nod) const {
    if (pitch) *pitch = 0.0f;
    if (nod) *nod = 0.0f;
    const float cyc = at - std::floor(at);
    // Walking, it vaults over its legs, `bob` up and down twice a cycle.
    // Running (a foot down 50% of the time or less, wholly), its height is what
    // its legs' pushes make of it: each foot pushes as a half sine over its
    // stance, the pushes together as strong over a cycle as its weight, and
    // between them it falls at g, highest in its flight.
    float walk = g.bob * std::cos(4.0f * kPi * cyc);
    const float run = std::clamp((0.6f - g.duty) / 0.1f, 0.0f, 1.0f);
    // (Each end of it vaults over its own legs: its hips highest as a hind stands straight under
    // them, mid-stance, its withers as a fore does, a quarter cycle apart walking, so its trunk
    // rocks nose to tail as it goes, its head nodding against it, rather than gliding level.
    // Each end's rise is an arc over whichever of its feet is down; of that, only when it is
    // highest is kept, its wave twice a stride, a cosine `bob` up and down through it, smooth
    // through every footfall: the arcs themselves, however blended where two feet stand, made
    // its trough a point, a jolt of 3 g twice a stride. Its body rides their mean, pitched by
    // their difference.)
    if (run < 1.0f && g.phases.size() >= feet_.size() && feet_.size() >= 2) {
        const float mid = trunkMiddle().z, d = std::clamp(duty, 0.05f, 0.98f);
        float lo = 1e9f, hi = -1e9f;
        for (size_t l = 0; l < feet_.size(); ++l) {
            const float z = def_.bones[def_.legs[l].bones.back()].rest.z;
            lo = std::min(lo, z); hi = std::max(hi, z);
        }
        // (On two legs, one end: both its feet under its hips.)
        const bool ends = feet_.size() > 2 && hi - lo > 1e-3f;
        auto end = [&](float u, bool fore) {
            float h = 0.0f;
            for (size_t l = 0; l < feet_.size(); ++l) {
                if (ends && (def_.bones[def_.legs[l].bones.back()].rest.z > mid) != fore) continue;
                const float w = u + g.phases[l] - std::floor(u + g.phases[l]);
                if (w < d) { const float s = 2.0f * w / d - 1.0f; h = std::max(h, 1.0f - s * s); }
            }
            return h;
        };
        constexpr int M = 48;
        float cs[2] = {0, 0}, sn[2] = {0, 0};
        for (int i = 0; i < M; ++i) {
            const float u = static_cast<float>(i) / M;
            for (int e = 0; e < 2; ++e) {
                const float h = end(u, e == 1);
                cs[e] += h * std::cos(4.0f * kPi * u); sn[e] += h * std::sin(4.0f * kPi * u);
            }
        }
        auto norm = [&](int e) {
            if (cs[e] * cs[e] + sn[e] * sn[e] < 1e-8f) return 0.0f;
            return g.bob * std::cos(4.0f * kPi * cyc - std::atan2(sn[e], cs[e]));
        };
        const float hind = norm(0), fore = ends ? norm(1) : hind;
        walk = 0.5f * (hind + fore);
        // (Nose down is +: its hips up over its withers tips its nose down.)
        if (pitch && ends) *pitch = (1.0f - run) * (hind - fore) / (hi - lo);
        // (Its head nods down as its withers sink, between its fores' strides, and up as they
        // rise over a fore: 1 at the lowest, -1 at the highest.)
        if (nod && ends && g.bob > 1e-5f) *nod = -(1.0f - run) * fore / g.bob;
    }
    if (run <= 0.0f || rate < 0.3f || g.phases.size() < feet_.size()) return walk;
    // Exactly, not sampled, so its fall is free right up to a foot's touching down: each foot's
    // share of its height over a cycle w (0 at touchdown) is the periodic double integral of its
    // push less its share of its weight, a sine over its stance and a parabola after it.
    // (A push skewed by a second harmonic, `kEarly` of it, early or late as below: a leg landing
    // out of a flight takes the weight as it lands, braking the fall, rather than easing into it;
    // no stronger over its stance for it. Lightly: skewed further, where one foot hands its weight
    // to the next, the one's spent end and the other's unready start sum to less than either's
    // push, and its body sagged with two feet under it.)
    constexpr float kEarly = 0.2f;
    const float d = std::clamp(duty, 0.02f, 0.98f), n = static_cast<float>(feet_.size());
    const float A = kPi / (2.0f * d * n), b = 1.0f / n, ad = A * d / kPi;
    const float C1 = 0.5f * b - ad + ad * d, D1 = C1 + ad, D0 = -ad * d;
    // (Skewed early only for a foot that lands out of a flight, no other down as it touches; one
    // that launches it, none down as it lifts, skewed late, pushing hardest as it leaves; the rest
    // even. A push skewed early carries little at its end: a foot that did so as it launched
    // would stay down bearing nothing, its flight a fall off it rather than a vault.)
    float skew[8] = {0};
    auto downAt = [&](size_t l, float u) { const float w = u + g.phases[l] - std::floor(u + g.phases[l]); return w < d; };
    for (size_t l = 0; l < feet_.size() && l < 8; ++l) {
        const float touch = -g.phases[l], lift = touch + d;
        bool before = false, after = false;
        for (size_t m = 0; m < feet_.size(); ++m) {
            if (m == l) continue;
            before = before || downAt(m, touch - 0.01f);
            after = after || downAt(m, lift + 0.01f);
        }
        // (One that does both, a trotter's, braking its landing as much, and pushing on through
        // to its lifting: no less, or its fores go past their reach late in their stance.)
        skew[l] = !before ? kEarly : !after ? -kEarly : 0.0f;
    }
    // (Each foot's term as if it bore an even share; it bears footShare of its weight, its push
    // and its share of its fall both that much, so its term scales by it.)
    auto foot = [&](size_t l, float u) {
        const float Ke = A * skew[l < 8 ? l : 0] * d / (2.0f * kPi);
        const float w = u + g.phases[l] - std::floor(u + g.phases[l]);
        const float even = w < d ? -ad * (d / kPi) * std::sin(kPi * w / d) - 0.5f * b * w * w + C1 * w
                                       + Ke * (w - d / (2.0f * kPi) * std::sin(2.0f * kPi * w / d)) - Ke * d * w
                                 : -0.5f * b * w * w + D1 * w + D0 + Ke * d * (1.0f - w);
        return n * footShare(static_cast<int>(l)) * even;
    };
    auto H = [&](float u) {
        float h = 0.0f;
        for (size_t l = 0; l < feet_.size(); ++l) h += foot(l, u);
        return h;
    };
    // (Highest, in its flight, `bob` above the height it stands: with none, it sinks onto its legs,
    // never stretches them; a crouched runner, a hare, unfolds into its flight. Its highest found
    // over a few samples and the parabola through the best three, which in flight it is.)
    constexpr int N = 32;
    float hs[N];
    int top = 0;
    for (int i = 0; i < N; ++i) { hs[i] = H(static_cast<float>(i) / N); if (hs[i] > hs[top]) top = i; }
    const float h0 = hs[(top + N - 1) % N], h1 = hs[top], h2 = hs[(top + 1) % N], den = h0 - 2.0f * h1 + h2;
    const float hm = den < -1e-9f ? h1 - 0.125f * (h2 - h0) * (h2 - h0) / den : h1;
    const float scale = 9.81f / (rate * rate);
    // Its pitch, as its height is, what its pushes make of it: each foot's push turns it about
    // its weight's middle by how far ahead of it or behind that foot stands (its fores lift its
    // nose, its hinds its hips), against its trunk's inertia (its radius of gyration `pitchGyration`
    // of the span of its feet); in its flight it turns steadily on, no push to turn it.
    if (pitch && def_.pitchGyration > 0.0f) {
        float lo = 1e9f, hi = -1e9f;
        const float mid = trunkMiddle().z;
        for (size_t l = 0; l < feet_.size(); ++l) {
            const float z = def_.bones[def_.legs[l].bones.back()].rest.z;
            lo = std::min(lo, z); hi = std::max(hi, z);
        }
        const float k = def_.pitchGyration * (hi - lo);
        if (k > 1e-3f) {
            auto P = [&](float u) {
                float p = 0.0f;
                for (size_t l = 0; l < feet_.size(); ++l) p += (def_.bones[def_.legs[l].bones.back()].rest.z - mid) * foot(l, u);
                return p;
            };
            float mean = 0.0f;
            for (int i = 0; i < N; ++i) mean += P(static_cast<float>(i) / N) / N;
            // (Nose down is +: a push ahead of its middle lifts its nose.)
            *pitch += -run * scale * (P(cyc) - mean) / (k * k);
        }
    }
    return mix(walk, scale * (H(cyc) - hm) + g.bob, run);
}

void CreatureRig::fitBody(float dt) {
    // The ground under where its feet stand at rest, and where its standing
    // feet are (one set down a drop pulls that end down after it), as a plane:
    // its height, and how it rises forward and to its left.
    float h = groundAt(x_, z_), slopeF = 0.0f, slopeL = 0.0f;
    if (!def_.legs.empty()) {
        const float s = std::sin(yaw_), c = std::cos(yaw_), lam = 0.02f;
        double S[3][3] = {{0}}, r[3] = {0};
        auto add = [&](float fore, float left, float y, float w) {
            const double v[3] = {1.0, fore, left};
            for (int i = 0; i < 3; ++i) { r[i] += w * v[i] * y; for (int j = 0; j < 3; ++j) S[i][j] += w * v[i] * v[j]; }
        };
        for (size_t l = 0; l < def_.legs.size(); ++l) {
            const Vec3 p = def_.bones[def_.legs[l].bones.back()].rest;
            add(p.z, p.x, groundAt(x_ + p.x * c + p.z * s, z_ - p.x * s + p.z * c), 1.0f);
            const Foot& f = feet_[l];
            if (lastDrive_ == Drive::Walk && !f.lifted && f.grounded > 0.5f) {
                const float dx = f.at.x - x_, dz = f.at.z - z_;
                add(dx * s + dz * c, dx * c - dz * s, f.at.y, 1.0f);
            }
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
            planeH_ = h; planeF_ = slopeF; planeL_ = slopeL;
        }
    }
    const float pitchTo = -std::atan(slopeF) * def_.pitchFollow, rollTo = std::atan(slopeL) * def_.rollFollow;
    const float e = dt > 0.0f ? std::min(1.0f, def_.bodyEase * dt) : 1.0f;
    pitch_ += (pitchTo - pitch_) * e;
    groundRoll_ += (rollTo - groundRoll_) * e;
    // Turning as it goes, it leans in, so its weight swinging out round the turn stays over its
    // feet: atan(v w / g) for a body that leans whole, most of that for one on four legs that
    // braces with its outer ones. (+ turn is to its left; + roll lifts its left side.) Eased over
    // about a step, so a turn's start and end swing it, never snap it.
    const float bankTo = -0.7f * std::atan(std::clamp(speed_ * turn / 9.81f, -1.0f, 1.0f));
    bank_ += (bankTo - bank_) * (dt > 0.0f ? std::min(1.0f, 4.0f * dt) : 1.0f);
    // (Pitched, its upright legs must reach 1 / cos of their standing height down: it crouches by the difference.)
    const float crouch = standH_ * (1.0f / std::cos(std::min(1.2f, std::fabs(pitch_ + lean_))) - 1.0f);
    high_ += (h - def_.sink - crouch - high_) * e;
    // Pitched toward the end whose standing feet were past reach (a fore hoof
    // stepped down a ledge brings the shoulders down after it), and back
    // level as both ends have slack.
    float needF = -1.0f, needH = -1.0f, zF = 0.0f, zH = 0.0f;
    int nF = 0, nH = 0;
    for (size_t l = 0; l < def_.legs.size(); ++l) {
        const float rz = def_.bones[def_.legs[l].bones.back()].rest.z;
        (rz > 0.0f ? zF : zH) += rz;
        ++(rz > 0.0f ? nF : nH);
        const Foot& f = feet_[l];
        if (f.lifted || f.grounded < 0.5f || lastDrive_ != Drive::Walk) continue;
        float& need = rz > 0.0f ? needF : needH;
        // (A foot about to lift has less and less say over the last fifth of its stance: dropped
        // out the moment it lifted, a stretched hind jolted its trunk's pitch, 4 g at its withers.)
        need = std::max(need, f.stretch * (f.stanceU > 0.0f ? 1.0f - smooth(0.8f, 1.0f, f.stanceU) : 1.0f));
    }
    if (nF > 0 && nH > 0) {
        const float span = std::max(0.1f, zF / nF - zH / nH), eF = std::max(0.0f, needF), eH = std::max(0.0f, needH);
        // (Feeling for its footing is for walking: at a run its ends take turns to stand.)
        // (Nor for a body with weight, which finds its footing itself: its rig, following that body along, read its feet
        // as stretched, leaned 27 degrees over 0.4 s, the body pitched after it, and a fox at 1 m/s fell on its nose.)
        const float feel = stillFeet ? 0.0f : smooth(2.0f, 1.0f, speed_);
        // (How fast it leans eased over some 30 ms: changed at once as a foot's stretch came or
        // went, its pitch turned on a corner, 4 to 9 g at its withers.)
        float rateTo = 0.0f;
        if (feel > 0.0f && (eF > 0.0f || eH > 0.0f)) rateTo = feel * std::clamp((eF - eH) / span, -0.06f, 0.06f) * 30.0f;
        else if (feel <= 0.0f || (needF < -0.03f && needH < -0.03f)) rateTo = -1.5f * lean_;
        if (dt > 0.0f) {
            leanRate_ += (rateTo - leanRate_) * std::min(1.0f, 30.0f * dt);
            lean_ += leanRate_ * dt;
        }
        lean_ = std::clamp(lean_, -0.6f, 0.6f);
    }
    // Let down as far as its standing feet were past reach, and up again as they are not.
    // (In the air, nothing down, it is let down no further nor up: its fall is all that moves it.)
    bool standing = false;
    for (const Foot& f : feet_) standing = standing || !f.lifted;
    // (Up again slowly while it goes, 2 cm/s and a part of how far down it is, so going it
    // settles as low as its stride needs rather than creeping up each stance and being pulled
    // down at its end, yet comes up out of a crouch a start or a stop left it in within a second
    // or two, not five, its legs bent all the while; 8 cm/s standing.)
    const float upRate = mix(0.08f, 0.02f + 0.6f * dipped_, smooth(0.3f, 1.0f, speed_));
    const float dipTo = !standing ? dipped_
                      : reachShort_ > 0.0f ? std::min(def_.dip, dipped_ + reachShort_) : std::max(0.0f, dipped_ - upRate / 10.0f);
    // (Sprung, critically damped, so a foot lifting, which changes where it is let down to,
    // changes how fast it goes there smoothly, never all at once; and what pulls it, eased over
    // some 30 ms, so a foot's pull coming or going never jolts it: taken as it was, each
    // change of it was a jump in the body's acceleration, 1.5 g in a walk.)
    if (dt > 0.0f) {
        // (In the air it coasts as it was going: nothing pushes it, so nothing slows its fall.)
        constexpr float w = 20.0f;
        dipPull_ += ((dipTo - dipped_) - dipPull_) * std::min(1.0f, 30.0f * dt);
        if (standing) dipV_ += (w * w * dipPull_ - 2.0f * w * dipV_) * dt;
        dipped_ = std::clamp(dipped_ + dipV_ * dt, 0.0f, def_.dip);
        if (dipped_ <= 0.0f && dipV_ < 0.0f) dipV_ = 0.0f;
    } else {
        dipped_ = dipTo;
        dipV_ = 0.0f;
    }
}

} // namespace bro::scene::creature
