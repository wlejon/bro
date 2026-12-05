// Solid (solid.h): boxes and the joints that hold them, stepped by XPBD in small steps
// (Macklin, Müller et al., "Small steps in physics simulation" / "Detailed rigid body
// simulation with extended position based dynamics"): each substep moves the awake bodies on
// by their velocities, corrects their positions and turns to meet the joints and contacts, and
// takes the velocities from how far they moved. A joint's correction is capped at its
// strength (a force is the multiplier over the substep squared); what it could not correct
// stays as its new rest, which is how a joint gives and stays given.

#include "dynamics/solid_internal.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace bro::dynamics {

using namespace solid;

namespace {

constexpr float kWakeSpeed2 = 1.0f;   // (m/s)^2: a body joined to a sleeper moving this fast wakes it
constexpr float kSleepSpeed2 = 0.04f; // (m/s)^2 and (rad/s)^2 under which a body is still
constexpr int kSleepSteps = 45;       // steps still before it sleeps
constexpr float kPushSpeed = 1.0f;    // m/s at which bodies found already into each other are pushed apart

}  // namespace

Solid::Solid(const SolidDesc& desc) : impl_(std::make_unique<Impl>()) {
    impl_->desc = desc;
    impl_->desc.substeps = std::max(1, desc.substeps);
    // Body 0: the ground, fixed.
    Body g;
    g.invMass = 0;
    g.friction = 0.8f;
    impl_->bodies.push_back(g);
    impl_->jointsOf.emplace_back();
}

Solid::~Solid() = default;

std::uint32_t Solid::addBox(const SolidBoxDesc& d) {
    Body b;
    b.p = Vec3{d.p[0], d.p[1], d.p[2]};
    b.q = qnorm(Quat{d.q[0], d.q[1], d.q[2], d.q[3]});
    b.pPrev = b.p;
    b.qPrev = b.q;
    b.v = Vec3{d.v[0], d.v[1], d.v[2]};
    b.w = Vec3{d.w[0], d.w[1], d.w[2]};
    b.half = Vec3{std::max(1e-3f, d.half[0]), std::max(1e-3f, d.half[1]), std::max(1e-3f, d.half[2])};
    b.friction = d.friction;
    if (d.mass > 0) {
        b.invMass = 1.0f / d.mass;
        const float x2 = 4 * b.half.x * b.half.x, y2 = 4 * b.half.y * b.half.y, z2 = 4 * b.half.z * b.half.z;
        b.invInertia = Vec3{12.0f / (d.mass * (y2 + z2)), 12.0f / (d.mass * (x2 + z2)), 12.0f / (d.mass * (x2 + y2))};
    }
    b.asleep = d.asleep && d.mass > 0;
    const auto id = static_cast<std::uint32_t>(impl_->bodies.size());
    impl_->bodies.push_back(b);
    impl_->jointsOf.emplace_back();
    impl_->addResting(id);
    return id;
}

std::uint32_t Solid::addJoint(const SolidJointDesc& d) {
    auto& I = *impl_;
    if (d.a >= I.bodies.size() || d.b >= I.bodies.size() || d.a == d.b) return std::numeric_limits<std::uint32_t>::max();
    const Body& A = I.bodies[d.a];
    const Body& B = I.bodies[d.b];
    Joint j;
    j.a = d.a;
    j.b = d.b;
    const Vec3 at{d.at[0], d.at[1], d.at[2]};
    j.ra = qrotate(qconjugate(A.q), at - A.p);
    j.rb = qrotate(qconjugate(B.q), at - B.p);
    j.rest = qmul(qconjugate(A.q), B.q);
    {
        // Along a's own axis nearest the way from a's centre to the joint (to b's centre, when
        // the joint is at a's centre).
        Vec3 r = j.ra;
        if (vlen2(r) < 1e-8f) r = qrotate(qconjugate(A.q), B.p - A.p);
        const Vec3 ax{std::fabs(r.x), std::fabs(r.y), std::fabs(r.z)};
        if (ax.x >= ax.y && ax.x >= ax.z) j.axis = Vec3{r.x < 0 ? -1.0f : 1.0f, 0, 0};
        else if (ax.y >= ax.z) j.axis = Vec3{0, r.y < 0 ? -1.0f : 1.0f, 0};
        else j.axis = Vec3{0, 0, r.z < 0 ? -1.0f : 1.0f};
    }
    j.compression = d.compression;
    j.tension = d.tension;
    j.shear = d.shear;
    j.torque = d.torque;
    j.give = d.give;
    j.bend = d.bend;
    const auto id = static_cast<std::uint32_t>(I.joints.size());
    I.joints.push_back(j);
    I.jointsOf[d.a].push_back(id);
    I.jointsOf[d.b].push_back(id);
    I.bodies[d.a].held++;
    I.bodies[d.b].held++;
    I.joined.insert(Impl::pairKey(d.a, d.b));
    return id;
}

std::size_t Solid::bodyCount() const { return impl_->bodies.size(); }
std::size_t Solid::jointCount() const { return impl_->joints.size(); }

float Solid::Impl::correct(std::uint32_t ia, std::uint32_t ib, Vec3 ra, Vec3 rb, Vec3 corr, float alpha, float h2,
                           float cap, float* full) {
    if (full) *full = 0;
    const float c = vlen(corr);
    if (!(c > 1e-9f)) return 0;
    const Vec3 n = corr * (1.0f / c);
    Body& A = bodies[ia];
    Body& B = bodies[ib];
    const float mA = invMassOf(A), mB = invMassOf(B);
    const Vec3 rna = vcross(ra, n), rnb = vcross(rb, n);
    const float wA = mA + (mA > 0 ? vdot(rna, invInertiaWorld(A, rna)) : 0.0f);
    const float wB = mB + (mB > 0 ? vdot(rnb, invInertiaWorld(B, rnb)) : 0.0f);
    const float denom = wA + wB + alpha / h2;
    if (!(denom > 0)) return 0;
    const float all = c / denom;
    if (full) *full = all;
    const float lam = std::min(all, cap);
    const Vec3 P = n * lam;
    if (mA > 0) {
        A.p += P * mA;
        A.q = turned(A.q, invInertiaWorld(A, vcross(ra, P)));
    }
    if (mB > 0) {
        B.p -= P * mB;
        B.q = turned(B.q, invInertiaWorld(B, vcross(rb, P)) * -1.0f);
    }
    return lam;
}

float Solid::Impl::correctTurn(std::uint32_t ia, std::uint32_t ib, Vec3 rot, float alpha, float h2, float cap,
                               float* full) {
    if (full) *full = 0;
    const float c = vlen(rot);
    if (!(c > 1e-9f)) return 0;
    const Vec3 n = rot * (1.0f / c);
    Body& A = bodies[ia];
    Body& B = bodies[ib];
    const float wA = vdot(n, invInertiaWorld(A, n));
    const float wB = vdot(n, invInertiaWorld(B, n));
    const float denom = wA + wB + alpha / h2;
    if (!(denom > 0)) return 0;
    const float all = c / denom;
    if (full) *full = all;
    const float lam = std::min(all, cap);
    const Vec3 P = n * lam;
    if (invMassOf(A) > 0) A.q = turned(A.q, invInertiaWorld(A, P));
    if (invMassOf(B) > 0) B.q = turned(B.q, invInertiaWorld(B, P) * -1.0f);
    return lam;
}

void Solid::Impl::breakJoint(std::uint32_t ji) {
    Joint& j = joints[ji];
    if (j.broken) return;
    j.broken = true;
    joined.erase(pairKey(j.a, j.b));
    bodies[j.a].held--;
    bodies[j.b].held--;
    brokenNow.push_back(ji);
    brokeThisStep = true;
    wakeBody(j.a);
    wakeBody(j.b);
}

void Solid::Impl::solveJoints(float h2) {
    for (std::uint32_t ji = 0; ji < joints.size(); ji++) {
        Joint& j = joints[ji];
        if (j.broken) continue;
        Body& A = bodies[j.a];
        Body& B = bodies[j.b];
        if (invMassOf(A) == 0 && invMassOf(B) == 0) continue;
        // Turning: b held at a's turn by the rest, up to the joint's torque.
        {
            const Quat target = qmul(A.q, j.rest);
            const Vec3 rot = rotationBetween(target, B.q);  // what turns b to where it is held
            float full = 0;
            const float lam = correctTurn(j.b, j.a, rot, 0.0f, h2, j.torque * h2, &full);
            j.moment = std::max(j.moment, lam / h2);
            j.use = std::max(j.use, lam / (j.torque * h2));
            if (full > lam && full > 0) {
                // What it could not hold, it gives: the rest turned that far toward b.
                const Vec3 left = rot * (1.0f - lam / full);
                const Quat given = turned(target, left * -1.0f);
                j.rest = qnorm(qmul(qconjugate(A.q), given));
                j.turn += vlen(left);
                if (j.turn > j.bend) {
                    breakJoint(ji);
                    continue;
                }
            }
        }
        // Holding: the two points together, along the axis (pushed together or pulled apart)
        // and across it, each up to its strength.
        {
            const Vec3 n = qrotate(A.q, j.axis);
            Vec3 leftAll{0, 0, 0};
            for (int part = 0; part < 2; part++) {
                const Vec3 raW = qrotate(A.q, j.ra), rbW = qrotate(B.q, j.rb);
                const Vec3 gap = (B.p + rbW) - (A.p + raW);
                const float along = vdot(gap, n);
                // (b's point come toward a's centre past a's: pushed together.)
                const Vec3 corr = part == 0 ? n * along : gap - n * along;
                const float cap = part == 0 ? (along < 0 ? j.compression : j.tension) : j.shear;
                float full = 0;
                const float lam = correct(j.a, j.b, raW, rbW, corr, 0.0f, h2, cap * h2, &full);
                j.force = std::max(j.force, lam / h2);
                j.use = std::max(j.use, lam / (cap * h2));
                if (full > lam && full > 0) leftAll += corr * (1.0f - lam / full);
            }
            if (vlen2(leftAll) > 0) {
                j.rb = qrotate(qconjugate(B.q), qrotate(B.q, j.rb) - leftAll);
                j.slip += vlen(leftAll);
                if (j.slip > j.give) breakJoint(ji);
            }
        }
    }
}

// What two bodies were already into each other when their contact was found (a joint that
// broke where it had given, a body woken inside another) is pushed out at no more than
// kPushSpeed; what they come into each other in the step is met at once.
void Solid::Impl::solveContacts(float h2, float pushed) {
    for (Contact& c : contacts) {
        Body& A = bodies[c.a];
        Body& B = bodies[c.b];
        c.lambdaN = 0;
        if (invMassOf(A) == 0 && invMassOf(B) == 0) continue;
        Vec3 raW = qrotate(A.q, c.ra), rbW = qrotate(B.q, c.rb);
        const float d = vdot((A.p + raW) - (B.p + rbW), c.n) - std::max(0.0f, c.depth0 - pushed);
        if (!(d > 0)) continue;
        const float lamN = correct(c.a, c.b, raW, rbW, c.n * -d, 0.0f, h2, std::numeric_limits<float>::max(), nullptr);
        c.lambdaN = lamN;
        // Friction: what the two points slid past each other this substep, undone as far as
        // the friction of what pressed them together holds.
        raW = qrotate(A.q, c.ra);
        rbW = qrotate(B.q, c.rb);
        const Vec3 da = (A.p + raW) - (A.pPrev + qrotate(A.qPrev, c.ra));
        const Vec3 db = (B.p + rbW) - (B.pPrev + qrotate(B.qPrev, c.rb));
        const Vec3 dp = da - db;
        const Vec3 dt = dp - c.n * vdot(dp, c.n);
        const float mu = std::sqrt(A.friction * B.friction);
        if (vlen2(dt) > 1e-12f) correct(c.a, c.b, raW, rbW, dt * -1.0f, 0.0f, h2, mu * lamN, nullptr);
    }
}

void Solid::Impl::wakeBody(std::uint32_t i) {
    Body& b = bodies[i];
    b.still = 0;
    if (!b.asleep) return;
    removeResting(i);
    b.asleep = false;
    b.v = b.w = Vec3{0, 0, 0};
    b.pPrev = b.p;
    b.qPrev = b.q;
}

// Bodies no longer joined to anything fixed, through joints, wake and fall: once, as they
// come loose (a body never joined to anything is loose from the first).
void Solid::Impl::wakeUnheld() {
    const std::uint32_t tag = ++stamp;
    if (seen.size() < bodies.size()) seen.resize(bodies.size(), 0);
    queue.clear();
    for (std::uint32_t i = 0; i < bodies.size(); i++) {
        if (bodies[i].invMass == 0) {
            seen[i] = tag;
            queue.push_back(i);
        }
    }
    for (std::size_t at = 0; at < queue.size(); at++) {
        for (const std::uint32_t ji : jointsOf[queue[at]]) {
            const Joint& j = joints[ji];
            if (j.broken) continue;
            const std::uint32_t o = j.a == queue[at] ? j.b : j.a;
            if (seen[o] == tag) continue;
            seen[o] = tag;
            queue.push_back(o);
        }
    }
    for (std::uint32_t i = 1; i < bodies.size(); i++) {
        Body& b = bodies[i];
        if (seen[i] == tag || b.loose || jointsOf[i].empty()) continue;
        b.loose = true;
        wakeBody(i);
    }
}

void Solid::step(float dt) {
    auto& I = *impl_;
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    I.brokenNow.clear();
    I.brokeThisStep = false;
    for (std::uint32_t i = 1; i < I.bodies.size(); i++) {
        if (I.bodies[i].wakeNext) {
            I.bodies[i].wakeNext = false;
            I.wakeBody(i);
        }
    }
    if (!(dt > 0)) return;
    I.collide(dt);
    const auto t1 = clock::now();
    const int n = I.desc.substeps;
    const float h = dt / static_cast<float>(n), h2 = h * h;
    const Vec3 g{I.desc.gravity[0], I.desc.gravity[1], I.desc.gravity[2]};
    for (Joint& j : I.joints) j.force = j.moment = j.use = 0;
    for (int s = 0; s < n; s++) {
        for (Body& b : I.bodies) {
            if (b.asleep || b.invMass == 0) continue;
            b.pPrev = b.p;
            b.qPrev = b.q;
            b.v += g * h;
            b.p += b.v * h;
            b.q = turned(b.q, b.w * h);
        }
        I.solveJoints(h2);
        I.solveContacts(h2, kPushSpeed * h * static_cast<float>(s + 1));
        for (Body& b : I.bodies) {
            if (b.asleep || b.invMass == 0) continue;
            b.v = (b.p - b.pPrev) * (1.0f / h);
            b.w = rotationBetween(b.q, b.qPrev) * (1.0f / h);
        }
    }
    // A sleeper wakes for the next step when a joint to it gave, or what it is joined to is
    // moving: what it carries standing (an awake neighbour's weight on it) does not wake it.
    for (const Joint& j : I.joints) {
        if (j.broken) continue;
        Body& A = I.bodies[j.a];
        Body& B = I.bodies[j.b];
        if (A.asleep == B.asleep) continue;
        const Body& moving = A.asleep ? B : A;
        if (j.use < 0.999f && vlen2(moving.v) < kWakeSpeed2) continue;
        (A.asleep ? A : B).wakeNext = true;
    }
    // Still long enough, a body sleeps: held where it is, fixed to what touches it.
    for (std::uint32_t i = 1; i < I.bodies.size(); i++) {
        Body& b = I.bodies[i];
        if (b.asleep || b.invMass == 0) continue;
        if (vlen2(b.v) < kSleepSpeed2 && vlen2(b.w) < kSleepSpeed2) {
            if (++b.still >= kSleepSteps) {
                b.asleep = true;
                b.v = b.w = Vec3{0, 0, 0};
                I.addResting(i);
            }
        } else {
            b.still = 0;
        }
    }
    if (I.brokeThisStep) I.wakeUnheld();
    const auto t2 = clock::now();
    I.counts.collideMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    I.counts.solveMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    I.counts.stepMs = std::chrono::duration<double, std::milli>(t2 - t0).count();
}

void Solid::poses(float* out) const {
    for (const Body& b : impl_->bodies) {
        out[0] = b.p.x; out[1] = b.p.y; out[2] = b.p.z;
        out[3] = b.q.x; out[4] = b.q.y; out[5] = b.q.z; out[6] = b.q.w;
        out += 7;
    }
}

void Solid::pose(std::uint32_t body, float p[3], float q[4]) const {
    if (body >= impl_->bodies.size()) return;
    const Body& b = impl_->bodies[body];
    p[0] = b.p.x; p[1] = b.p.y; p[2] = b.p.z;
    q[0] = b.q.x; q[1] = b.q.y; q[2] = b.q.z; q[3] = b.q.w;
}

void Solid::velocity(std::uint32_t body, float v[3], float w[3]) const {
    if (body >= impl_->bodies.size()) return;
    const Body& b = impl_->bodies[body];
    v[0] = b.v.x; v[1] = b.v.y; v[2] = b.v.z;
    w[0] = b.w.x; w[1] = b.w.y; w[2] = b.w.z;
}

void Solid::setVelocity(std::uint32_t body, const float v[3], const float w[3]) {
    if (body == kGround || body >= impl_->bodies.size()) return;
    impl_->wakeBody(body);
    Body& b = impl_->bodies[body];
    b.v = Vec3{v[0], v[1], v[2]};
    b.w = Vec3{w[0], w[1], w[2]};
}

bool Solid::awake(std::uint32_t body) const {
    return body < impl_->bodies.size() && !impl_->bodies[body].asleep && impl_->bodies[body].invMass > 0;
}

void Solid::wake(std::uint32_t body) {
    if (body < impl_->bodies.size()) impl_->wakeBody(body);
}

SolidJointState Solid::joint(std::uint32_t ji) const {
    SolidJointState s;
    if (ji >= impl_->joints.size()) return s;
    const Joint& j = impl_->joints[ji];
    s.broken = j.broken;
    s.slip = j.slip;
    s.turn = j.turn;
    s.force = j.force;
    s.moment = j.moment;
    return s;
}

const std::vector<std::uint32_t>& Solid::broken() const { return impl_->brokenNow; }

SolidCounts Solid::counts() const {
    const auto& I = *impl_;
    SolidCounts c = I.counts;
    c.bodies = static_cast<int>(I.bodies.size()) - 1;
    c.awake = 0;
    for (std::size_t i = 1; i < I.bodies.size(); i++) c.awake += !I.bodies[i].asleep && I.bodies[i].invMass > 0;
    c.joints = static_cast<int>(I.joints.size());
    c.broken = 0;
    for (const Joint& j : I.joints) c.broken += j.broken;
    c.contacts = static_cast<int>(I.contacts.size());
    return c;
}

}  // namespace bro::dynamics
