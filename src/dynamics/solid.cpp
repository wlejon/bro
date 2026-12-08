// Solid (solid.h): boxes and the joints that hold them, stepped by XPBD in small steps
// (Macklin, Müller et al., "Small steps in physics simulation" / "Detailed rigid body
// simulation with extended position based dynamics"): each substep moves the awake bodies on
// by their velocities, corrects their positions and turns to meet the joints and contacts, and
// takes the velocities from how far they moved. A joint's correction is capped at its
// strength (a force is the multiplier over the substep squared); what it could not correct
// stays as its new rest, which is how a joint gives and stays given.
//
// A step finds the contacts, then the islands: the awake bodies joined to each other, by
// joints that hold or by touching. What is asleep or fixed is not moved by a solve, only
// read, so each island is solved through all the step's substeps on its own, on the pool's
// workers at once; what a solve does beyond its island (a joint broken: what collides, what
// wakes) waits for the end of the step. A body sleeps once it and every awake body joined to it
// have been still a while; a sleeper wakes when a joint to it truly gives (not when it merely
// stops a slow neighbour, which loads the joint to its strength for a substep or two).

#include "dynamics/solid_internal.h"

#include <algorithm>
#include <chrono>
#include <limits>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#define BRO_SOLID_PAUSE() _mm_pause()
#else
#define BRO_SOLID_PAUSE() std::this_thread::yield()
#endif

namespace bro::dynamics {

using namespace solid;

namespace {

constexpr float kWakeSpeed2 = 1.0f;   // (m/s)^2: a body joined to a sleeper moving this fast wakes it
constexpr float kWakeGive = 0.002f;   // m (or rad) a joint gives in a step that wakes the sleeper it holds
constexpr float kSleepSpeed2 = 0.01f; // (m/s)^2 and (rad/s)^2 under which a body is still
constexpr float kStillMove = 0.005f;  // m a body moves from where it came still, and is still
constexpr float kStillTurn = 0.005f;  // rad it turns, and is still
constexpr float kSleepTime = 0.4f;    // s a body and those joined to it are still before it sleeps
constexpr float kElasticSlip = 0.003f;  // m a joint is held apart before it gives
constexpr float kElasticTurn = 0.003f;  // rad a joint is held turned before it gives
constexpr float kPushSpeed = 1.0f;   // m/s at which bodies found already into each other are pushed apart
constexpr int kSpin = 20000;          // pauses a worker spins for the next run before it sleeps

}  // namespace

// --- the pool ---------------------------------------------------------------------------

// The run's state is one word: its number (24 bits), how many jobs (20) and the next to take
// (20), so a job is taken only from the run it belongs to, by one compare-and-swap.
namespace {
constexpr std::uint64_t kJobBits = 20, kJobMask = (1u << kJobBits) - 1;
std::uint64_t runOf(std::uint64_t w) { return w >> (2 * kJobBits); }
}  // namespace

Pool::Pool(int threads) {
    for (int i = 1; i < threads; i++) workers_.emplace_back([this] { work(); });
}

Pool::~Pool() {
    {
        std::lock_guard<std::mutex> lock(m_);
        stop_ = true;
        word_.store((runOf(word_.load()) + 1) << (2 * kJobBits));
    }
    cv_.notify_all();
    for (std::thread& t : workers_) t.join();
}

void Pool::drain() {
    for (;;) {
        std::uint64_t w = word_.load(std::memory_order_acquire);
        const std::uint64_t at = w & kJobMask, count = (w >> kJobBits) & kJobMask;
        if (at >= count) return;
        if (!word_.compare_exchange_weak(w, w + 1, std::memory_order_acq_rel)) continue;
        (*job_)(static_cast<int>(at));
        left_.fetch_sub(1, std::memory_order_acq_rel);
    }
}

void Pool::run(int count, const std::function<void(int)>& job) {
    if (count <= 0) return;
    if (workers_.empty() || count == 1) {
        for (int i = 0; i < count; i++) job(i);
        return;
    }
    job_ = &job;
    left_.store(count, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(m_);
        const std::uint64_t run = (runOf(word_.load()) + 1) & 0xFFFFFF;
        word_.store((run << (2 * kJobBits)) | (static_cast<std::uint64_t>(count) << kJobBits), std::memory_order_release);
    }
    cv_.notify_all();
    drain();
    while (left_.load(std::memory_order_acquire) > 0) BRO_SOLID_PAUSE();
}

void Pool::work() {
    std::uint64_t seen = 0;  // (the run when the pool was made: a worker may start after the first)
    const auto fresh = [&] { return runOf(word_.load(std::memory_order_acquire)) != seen; };
    for (;;) {
        for (int spun = 0; !fresh() && spun < kSpin; spun++) BRO_SOLID_PAUSE();
        if (!fresh()) {
            std::unique_lock<std::mutex> lock(m_);
            cv_.wait(lock, fresh);
        }
        seen = runOf(word_.load(std::memory_order_acquire));
        if (stop_.load(std::memory_order_acquire)) return;
        drain();
    }
}

// --- bodies and joints --------------------------------------------------------------------

Solid::Solid(const SolidDesc& desc) : impl_(std::make_unique<Impl>()) {
    impl_->desc = desc;
    impl_->desc.substeps = std::max(1, desc.substeps);
    int threads = desc.workers;
    if (threads <= 0) threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 8);
    impl_->pool = std::make_unique<Pool>(std::clamp(threads, 1, 64));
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
    b.p = DVec3{d.p[0], d.p[1], d.p[2]};
    b.q = qnorm(Quat{d.q[0], d.q[1], d.q[2], d.q[3]});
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
    b.material = d.material;
    const auto id = static_cast<std::uint32_t>(impl_->bodies.size());
    impl_->bodies.push_back(b);
    impl_->jointsOf.emplace_back();
    impl_->addResting(id);
    if (!b.asleep && b.invMass > 0) impl_->markAwake(id, true);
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
    return id;
}

std::size_t Solid::bodyCount() const { return impl_->bodies.size(); }
std::size_t Solid::jointCount() const { return impl_->joints.size(); }

// --- the solve ----------------------------------------------------------------------------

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
        A.d += P * mA;
        A.q = turned(A.q, invInertiaWorld(A, vcross(ra, P)));
    }
    if (mB > 0) {
        B.d -= P * mB;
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

void Solid::Impl::afterBreak(std::uint32_t ji) {
    const Joint& j = joints[ji];
    bodies[j.a].held--;
    bodies[j.b].held--;
    brokenNow.push_back(ji);
    brokenAll++;
    wakeBody(j.a);
    wakeBody(j.b);
}

// A joint broken in a solve is only marked (the solve may be one of many at once); the step
// finds it after, in its island's joints.
void Solid::Impl::solveJoint(std::uint32_t ji, float h2) {
    Joint& j = joints[ji];
    if (j.broken) return;
    Body& A = bodies[j.a];
    Body& B = bodies[j.b];
    {
        // Turning: b held at a's turn by the rest, up to the joint's torque.
        {
            const Quat target = qmul(A.q, j.rest);
            const Vec3 rot = rotationBetween(target, B.q);  // what turns b to where it is held
            float full = 0;
            const float lam = correctTurn(j.b, j.a, rot, 0.0f, h2, j.torque * h2, &full);
            j.moment = std::max(j.moment, lam / h2);
            const float leftTurn = full > lam && full > 0 ? vlen(rot) * (1.0f - lam / full) : 0.0f;
            if (leftTurn > kElasticTurn) {
                // What it could not hold past its elastic reach, it gives: the rest turned that
                // far toward b. (Within reach it is only bent, and corrected on: what a substep's
                // one pass leaves of its neighbours' corrections is that small, and is not given.)
                const Vec3 left = rot * ((1.0f - lam / full) * (1.0f - kElasticTurn / leftTurn));
                const Quat given = turned(target, left * -1.0f);
                j.rest = qnorm(qmul(qconjugate(A.q), given));
                j.turn += vlen(left);
                j.gaveNow += vlen(left);
                if (j.turn > j.bend) {
                    j.broken = true;
                    return;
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
                const Vec3 gap = (B.p - A.p) + (B.d - A.d) + (rbW - raW);
                const float along = vdot(gap, n);
                // (b's point come toward a's centre past a's: pushed together.)
                const Vec3 corr = part == 0 ? n * along : gap - n * along;
                const float cap = part == 0 ? (along < 0 ? j.compression : j.tension) : j.shear;
                float full = 0;
                const float lam = correct(j.a, j.b, raW, rbW, corr, 0.0f, h2, cap * h2, &full);
                j.force = std::max(j.force, lam / h2);
                if (full > lam && full > 0) leftAll += corr * (1.0f - lam / full);
            }
            const float leftSlip = vlen(leftAll);
            if (leftSlip > kElasticSlip) {
                // (Past its elastic reach only, as its turn.)
                leftAll = leftAll * (1.0f - kElasticSlip / leftSlip);
                j.rb = qrotate(qconjugate(B.q), qrotate(B.q, j.rb) - leftAll);
                j.slip += vlen(leftAll);
                j.gaveNow += vlen(leftAll);
                if (j.slip > j.give) j.broken = true;
            }
        }
    }
}

// What two bodies were already into each other when their contact was found (a joint that
// broke where it had given, a body woken inside another) is pushed out at no more than
// kPushSpeed; what they come into each other in the step is met at once.
void Solid::Impl::solveContact(Contact& c, float h2, float pushed) {
    Body& A = bodies[c.a];
    Body& B = bodies[c.b];
    c.lambdaN = 0;
    Vec3 raW = qrotate(A.q, c.ra), rbW = qrotate(B.q, c.rb);
    const float d = vdot((A.p - B.p) + (A.d - B.d) + (raW - rbW), c.n) - std::max(0.0f, c.depth0 - pushed);
    if (!(d > 0)) return;
    const float lamN = correct(c.a, c.b, raW, rbW, c.n * -d, 0.0f, h2, std::numeric_limits<float>::max(), nullptr);
    c.lambdaN = lamN;
    if (lamN > c.maxLambdaN) c.maxLambdaN = lamN;
    // Friction: what the two points slid past each other this substep, undone as far as the
    // friction of what pressed them together holds.
    raW = qrotate(A.q, c.ra);
    rbW = qrotate(B.q, c.rb);
    const Vec3 da = (A.d - A.dPrev) + (raW - qrotate(A.qPrev, c.ra));
    const Vec3 db = (B.d - B.dPrev) + (rbW - qrotate(B.qPrev, c.rb));
    const Vec3 dp = da - db;
    const Vec3 dt = dp - c.n * vdot(dp, c.n);
    const float mu = std::sqrt(A.friction * B.friction);
    if (vlen2(dt) > 1e-12f) correct(c.a, c.b, raW, rbW, dt * -1.0f, 0.0f, h2, mu * lamN, nullptr);
}

void Solid::Impl::integrate(Body& b, float h, Vec3 g) {
    b.dPrev = b.d;
    b.qPrev = b.q;
    b.v += g * h;
    b.d += b.v * h;
    b.q = turned(b.q, b.w * h);
    b.invInertiaW = worldInverseInertia(b.q, b.invInertia);
}

void Solid::Impl::settle(Body& b, float h) {
    b.v = (b.d - b.dPrev) * (1.0f / h);
    b.w = rotationBetween(b.q, b.qPrev) * (1.0f / h);
}

void Solid::Impl::solveIsland(const Island& isl, float dt) {
    const int n = desc.substeps;
    const float h = dt / static_cast<float>(n), h2 = h * h;
    const Vec3 g{desc.gravity[0], desc.gravity[1], desc.gravity[2]};
    const std::uint32_t* own = islandBodies.data() + isl.bodies;
    const std::uint32_t* js = islandJoints.data() + isl.joints;
    const std::uint32_t* cs = islandContacts.data() + isl.contacts;
    for (int s = 0; s < n; s++) {
        for (std::uint32_t k = 0; k < isl.bodyCount; k++) integrate(bodies[own[k]], h, g);
        for (std::uint32_t k = 0; k < isl.jointCount; k++) solveJoint(js[k], h2);
        const float pushed = kPushSpeed * h * static_cast<float>(s + 1);
        for (std::uint32_t k = 0; k < isl.contactCount; k++) solveContact(contacts[cs[k]], h2, pushed);
        for (std::uint32_t k = 0; k < isl.bodyCount; k++) settle(bodies[own[k]], h);
    }
}

// The large islands' joints, then their contacts (a pair's points as one), are coloured so
// that no two of a colour move the same body; each colour is solved in runs on all the workers
// at once, the large islands together. (Each island's colours are its own, whatever the workers
// and whatever else is large, so the step is the same however many workers there are.) What
// would need more colours than kColours is solved last, on one thread.
void Solid::Impl::colour(std::size_t wide) {
    if (colourMask.size() < bodies.size()) colourMask.resize(bodies.size(), 0);
    const auto moved = [&](std::uint32_t i) { return !bodies[i].asleep && bodies[i].invMass > 0; };
    wideBodies.clear();
    for (std::size_t w = 0; w < wide; w++) {
        const Island& isl = islands[islandOrder[w]];
        wideBodies.insert(wideBodies.end(), islandBodies.begin() + isl.bodies, islandBodies.begin() + isl.bodies + isl.bodyCount);
    }
    const auto colourOfPair = [&](std::uint32_t a, std::uint32_t b) {
        std::uint64_t used = 0;
        if (moved(a)) used |= colourMask[a];
        if (moved(b)) used |= colourMask[b];
        if (!(~used & ((std::uint64_t{1} << kColours) - 1))) return kColours;  // (the last: solved alone)
        unsigned long at = 0;
#if defined(_MSC_VER)
        _BitScanForward64(&at, ~used);
#else
        at = static_cast<unsigned long>(__builtin_ctzll(~used));
#endif
        const auto c = static_cast<std::uint32_t>(at);
        if (moved(a)) colourMask[a] |= std::uint64_t{1} << c;
        if (moved(b)) colourMask[b] |= std::uint64_t{1} << c;
        return c;
    };
    // Each unit (a joint; a pair's run of contact points) with its colour, then sorted by it.
    const auto bucket = [&](std::vector<Unit>& units, std::vector<Unit>& out, std::vector<std::uint32_t>& start) {
        std::uint32_t per[kColours + 1] = {};
        for (const Unit& u : units) per[u.colour]++;
        start.assign(kColours + 2, 0);
        for (std::uint32_t c = 0; c <= kColours; c++) start[c + 1] = start[c] + per[c];
        std::uint32_t fill[kColours + 1];
        for (std::uint32_t c = 0; c <= kColours; c++) fill[c] = start[c];
        out.resize(units.size());
        for (const Unit& u : units) out[fill[u.colour]++] = u;
    };
    for (const std::uint32_t i : wideBodies) colourMask[i] = 0;
    units.clear();
    for (std::size_t w = 0; w < wide; w++) {
        const Island& isl = islands[islandOrder[w]];
        for (std::uint32_t k = 0; k < isl.jointCount; k++) {
            const std::uint32_t ji = islandJoints[isl.joints + k];
            units.push_back(Unit{ji, 1, colourOfPair(joints[ji].a, joints[ji].b)});
        }
    }
    bucket(units, colouredJoints, jointColourStart);
    for (const std::uint32_t i : wideBodies) colourMask[i] = 0;
    units.clear();
    for (std::size_t w = 0; w < wide; w++) {
        const Island& isl = islands[islandOrder[w]];
        // (A pair's points were found one after another, so they lie together here too.)
        for (std::uint32_t k = 0; k < isl.contactCount;) {
            const std::uint32_t first = islandContacts[isl.contacts + k];
            std::uint32_t count = 1;
            while (k + count < isl.contactCount && islandContacts[isl.contacts + k + count] == first + count &&
                   contacts[first + count].a == contacts[first].a && contacts[first + count].b == contacts[first].b)
                count++;
            units.push_back(Unit{first, count, colourOfPair(contacts[first].a, contacts[first].b)});
            k += count;
        }
    }
    bucket(units, colouredContacts, contactColourStart);
}

void Solid::Impl::solveWide(std::size_t wide, float dt) {
    colour(wide);
    const int n = desc.substeps;
    const float h = dt / static_cast<float>(n), h2 = h * h;
    const Vec3 g{desc.gravity[0], desc.gravity[1], desc.gravity[2]};
    const auto count = static_cast<std::uint32_t>(wideBodies.size());
    const auto runsOf = [](std::uint32_t items, std::uint32_t per) { return static_cast<int>((items + per - 1) / per); };
    float pushed = 0;
    const std::function<void(int)> integrateRun = [&](int r) {
        const std::uint32_t to = std::min(count, (r + 1) * kBodyRun);
        for (std::uint32_t k = r * kBodyRun; k < to; k++) integrate(bodies[wideBodies[k]], h, g);
    };
    const std::function<void(int)> settleRun = [&](int r) {
        const std::uint32_t to = std::min(count, (r + 1) * kBodyRun);
        for (std::uint32_t k = r * kBodyRun; k < to; k++) settle(bodies[wideBodies[k]], h);
    };
    std::uint32_t from = 0, to = 0;
    const auto joint = [&](const Unit& u) { solveJoint(u.first, h2); };
    const auto contact = [&](const Unit& u) {
        for (std::uint32_t k = 0; k < u.count; k++) solveContact(contacts[u.first + k], h2, pushed);
    };
    const std::function<void(int)> jointRun = [&](int r) {
        const std::uint32_t end = std::min(to, from + (r + 1) * kConstraintRun);
        for (std::uint32_t k = from + r * kConstraintRun; k < end; k++) joint(colouredJoints[k]);
    };
    const std::function<void(int)> contactRun = [&](int r) {
        const std::uint32_t end = std::min(to, from + (r + 1) * kConstraintRun);
        for (std::uint32_t k = from + r * kConstraintRun; k < end; k++) contact(colouredContacts[k]);
    };
    for (int s = 0; s < n; s++) {
        pushed = kPushSpeed * h * static_cast<float>(s + 1);
        pool->run(runsOf(count, kBodyRun), integrateRun);
        for (std::uint32_t c = 0; c < kColours; c++) {
            from = jointColourStart[c];
            to = jointColourStart[c + 1];
            pool->run(runsOf(to - from, kConstraintRun), jointRun);
        }
        for (std::uint32_t k = jointColourStart[kColours]; k < jointColourStart[kColours + 1]; k++) joint(colouredJoints[k]);
        for (std::uint32_t c = 0; c < kColours; c++) {
            from = contactColourStart[c];
            to = contactColourStart[c + 1];
            pool->run(runsOf(to - from, kConstraintRun), contactRun);
        }
        for (std::uint32_t k = contactColourStart[kColours]; k < contactColourStart[kColours + 1]; k++)
            contact(colouredContacts[k]);
        pool->run(runsOf(count, kBodyRun), settleRun);
    }
}

// --- islands ------------------------------------------------------------------------------

std::uint32_t Solid::Impl::find(std::uint32_t i) {
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

void Solid::Impl::buildIslands() {
    if (parent.size() < bodies.size()) {
        parent.resize(bodies.size());
        islandOf.resize(bodies.size());
    }
    const auto moving = [&](std::uint32_t i) { return !bodies[i].asleep && bodies[i].invMass > 0; };
    for (const std::uint32_t i : awakeList) parent[i] = i;
    const auto unite = [&](std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (a < b) std::swap(a, b);
        parent[a] = b;  // (the lower body is the root: the same islands whatever the order)
    };
    for (const std::uint32_t i : awakeList)
        for (const std::uint32_t ji : jointsOf[i]) {
            const Joint& j = joints[ji];
            const std::uint32_t o = j.a == i ? j.b : j.a;
            if (!j.broken && o > i && moving(o)) unite(i, o);
        }
    for (const Contact& c : contacts)
        if (moving(c.b)) unite(c.a, c.b);

    // Number the islands by their lowest body, then gather each one's bodies, joints and
    // contacts (a joint or contact goes with the awake body of it that comes first).
    std::sort(awakeList.begin(), awakeList.end());
    islands.clear();
    for (const std::uint32_t i : awakeList) {
        if (find(i) != i) continue;
        islandOf[i] = static_cast<std::uint32_t>(islands.size());
        islands.emplace_back();
    }
    for (const std::uint32_t i : awakeList) islandOf[i] = islandOf[find(i)];
    for (const std::uint32_t i : awakeList) {
        Island& isl = islands[islandOf[i]];
        isl.bodyCount++;
        for (const std::uint32_t ji : jointsOf[i]) {
            const Joint& j = joints[ji];
            const std::uint32_t o = j.a == i ? j.b : j.a;
            if (!j.broken && (!moving(o) || o > i)) isl.jointCount++;
        }
    }
    for (const Contact& c : contacts) islands[islandOf[c.a]].contactCount++;
    std::uint32_t nb = 0, nj = 0, nc = 0;
    for (Island& isl : islands) {
        isl.bodies = nb;
        isl.joints = nj;
        isl.contacts = nc;
        nb += isl.bodyCount;
        nj += isl.jointCount;
        nc += isl.contactCount;
        isl.bodyCount = isl.jointCount = isl.contactCount = 0;
    }
    islandBodies.resize(nb);
    islandJoints.resize(nj);
    islandContacts.resize(nc);
    for (const std::uint32_t i : awakeList) {
        Island& isl = islands[islandOf[i]];
        islandBodies[isl.bodies + isl.bodyCount++] = i;
        for (const std::uint32_t ji : jointsOf[i]) {
            const Joint& j = joints[ji];
            const std::uint32_t o = j.a == i ? j.b : j.a;
            if (!j.broken && (!moving(o) || o > i)) islandJoints[isl.joints + isl.jointCount++] = ji;
        }
    }
    for (std::uint32_t k = 0; k < contacts.size(); k++) {
        Island& isl = islands[islandOf[contacts[k].a]];
        islandContacts[isl.contacts + isl.contactCount++] = k;
    }
    islandOrder.resize(islands.size());
    for (std::uint32_t k = 0; k < islands.size(); k++) islandOrder[k] = k;
    const auto work = [&](std::uint32_t k) { return islands[k].bodyCount + islands[k].jointCount + islands[k].contactCount; };
    // (The wide ones first, then the most work first.)
    // An island is wide when it is large and more than a share of all that is awake: smaller,
    // the islands solved one to a worker keep the workers as busy, with nothing to wait on.
    // (The share is a constant, not the workers: the same islands go wide for any number.)
    wideAt = std::max(kWideIsland, static_cast<std::uint32_t>(awakeList.size() / kWideShare));
    const auto wideOf = [&](std::uint32_t k) { return islands[k].bodyCount >= wideAt; };
    std::sort(islandOrder.begin(), islandOrder.end(), [&](std::uint32_t x, std::uint32_t y) {
        if (wideOf(x) != wideOf(y)) return wideOf(x);
        return work(x) != work(y) ? work(x) > work(y) : x < y;
    });
}

// --- waking and sleeping ------------------------------------------------------------------

void Solid::Impl::wakeBody(std::uint32_t i) {
    Body& b = bodies[i];
    b.still = 0;
    if (!b.asleep) return;
    removeResting(i);
    b.asleep = false;
    b.v = b.w = Vec3{0, 0, 0};
    b.qPrev = b.q;
    markAwake(i, true);
}

void Solid::Impl::markAwake(std::uint32_t i, bool awake) {
    if (awakeAt.size() < bodies.size()) awakeAt.resize(bodies.size(), ~0u);
    if (awake) {
        if (awakeAt[i] != ~0u) return;
        awakeAt[i] = static_cast<std::uint32_t>(awakeSet.size());
        awakeSet.push_back(i);
    } else {
        const std::uint32_t at = awakeAt[i];
        if (at == ~0u) return;
        awakeSet[at] = awakeSet.back();
        awakeAt[awakeSet[at]] = at;
        awakeSet.pop_back();
        awakeAt[i] = ~0u;
    }
    awakeNow = static_cast<int>(awakeSet.size());
}

// The bodies joined, through joints that hold, to `from`: if none of them is fixed, they have
// come loose, and wake to fall (once). Bodies found held to something fixed are marked for the
// rest of the step, so a search that reaches one stops there.
void Solid::Impl::wakeUnheld(std::uint32_t from) {
    if (heldMark.size() < bodies.size()) heldMark.resize(bodies.size(), 0);
    if (seen.size() < bodies.size()) seen.resize(bodies.size(), 0);
    if (heldMark[from] == stepTag || bodies[from].loose) return;
    const std::uint32_t tag = ++stamp;
    queue.clear();
    queue.push_back(from);
    seen[from] = tag;
    bool held = false;
    for (std::size_t at = 0; at < queue.size() && !held; at++) {
        const std::uint32_t i = queue[at];
        if (bodies[i].invMass == 0 || heldMark[i] == stepTag) {
            held = true;
            break;
        }
        for (const std::uint32_t ji : jointsOf[i]) {
            const Joint& j = joints[ji];
            if (j.broken) continue;
            const std::uint32_t o = j.a == i ? j.b : j.a;
            if (seen[o] == tag) continue;
            seen[o] = tag;
            queue.push_back(o);
        }
    }
    for (const std::uint32_t i : queue) {
        if (held) {
            heldMark[i] = stepTag;
        } else if (!bodies[i].loose) {
            bodies[i].loose = true;
            wakeBody(i);
        }
    }
}

void Solid::step(float dt) {
    auto& I = *impl_;
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    I.brokenNow.clear();
    I.contactEvents.clear();
    I.breakEvents.clear();
    I.stepTag++;
    for (std::uint32_t i : I.wakeList) {
        if (!I.bodies[i].wakeNext) continue;
        I.bodies[i].wakeNext = false;
        I.wakeBody(i);
    }
    I.wakeList.clear();
    if (!(dt > 0)) return;
    I.collide(dt);
    for (Contact& c : I.contacts) {
        const Body& A = I.bodies[c.a];
        const Body& B = I.bodies[c.b];
        const Vec3 raW = qrotate(A.q, c.ra), rbW = qrotate(B.q, c.rb);
        const Vec3 va = A.v + vcross(A.w, raW);
        const Vec3 vb = B.v + vcross(B.w, rbW);
        c.approachSpeed = std::max(0.0f, vdot(va - vb, c.n));
        c.maxLambdaN = 0.0f;
    }
    const auto tc = clock::now();
    I.buildIslands();
    const auto t1 = clock::now();
    for (const std::uint32_t ji : I.islandJoints) {
        Joint& j = I.joints[ji];
        j.force = j.moment = j.gaveNow = 0;
    }
    // The large islands one at a time, each on all the workers; then the rest at once, each
    // on one. (The order is largest first: the large ones lead it.)
    std::size_t wide = 0;
    while (wide < I.islandOrder.size() && I.islands[I.islandOrder[wide]].bodyCount >= I.wideAt) wide++;
    if (wide) I.solveWide(wide, dt);
    const std::function<void(int)> solve = [&](int k) { I.solveIsland(I.islands[I.islandOrder[wide + k]], dt); };
    I.pool->run(static_cast<int>(I.islands.size() - wide), solve);
    // Each body's move in the step added to where it was.
    for (const std::uint32_t i : I.islandBodies) {
        Body& b = I.bodies[i];
        b.p += b.d;
        b.d = b.dPrev = Vec3{0, 0, 0};
    }
    const auto t2 = clock::now();

    // What the solves broke, in island order: no longer kept from colliding, the bodies
    // woken, and what came loose by it woken to fall.
    bool broke = false;
    for (const std::uint32_t ji : I.islandJoints)
        if (I.joints[ji].broken) {
            I.afterBreak(ji);
            broke = true;
        }
    if (broke) {
        for (const std::uint32_t ji : I.brokenNow) {
            const Joint& j = I.joints[ji];
            SolidBreakEvent be;
            be.a = j.a;
            be.b = j.b;
            const Vec3 wp = I.bodies[j.a].p.f() + qrotate(I.bodies[j.a].q, j.ra);
            be.point[0] = wp.x; be.point[1] = wp.y; be.point[2] = wp.z;
            be.force = j.force;
            be.energy = 0.5f * (j.force * std::max(0.005f, j.give) + j.moment * std::max(0.005f, j.bend));
            I.breakEvents.push_back(be);
            I.wakeUnheld(j.a);
            I.wakeUnheld(j.b);
        }
    }
    // Summarize solved contacts per body pair for audio excitation.
    {
        const float h = dt / static_cast<float>(I.desc.substeps);
        const float invH2 = 1.0f / std::max(1e-10f, h * h);
        std::unordered_map<std::uint64_t, std::size_t> pairIdx;
        for (const Contact& c : I.contacts) {
            if (!(c.maxLambdaN > 0.0f)) continue;
            const std::uint32_t lo = std::min(c.a, c.b), hi = std::max(c.a, c.b);
            const std::uint64_t key = (static_cast<std::uint64_t>(lo) << 32) | hi;
            const Body& A = I.bodies[c.a];
            const Body& B = I.bodies[c.b];
            const Vec3 raW = qrotate(A.q, c.ra), rbW = qrotate(B.q, c.rb);
            const Vec3 wp = A.p.f() + raW;
            const Vec3 va = A.v + vcross(A.w, raW), vb = B.v + vcross(B.w, rbW);
            const Vec3 vr = va - vb;
            const Vec3 vt = vr - c.n * vdot(vr, c.n);
            const float slide = vlen(vt);
            const float force = c.maxLambdaN * invH2;
            auto it = pairIdx.find(key);
            if (it == pairIdx.end()) {
                SolidContactEvent ev;
                ev.a = c.a; ev.b = c.b;
                ev.point[0] = wp.x; ev.point[1] = wp.y; ev.point[2] = wp.z;
                ev.normal[0] = c.n.x; ev.normal[1] = c.n.y; ev.normal[2] = c.n.z;
                ev.approachSpeed = c.approachSpeed;
                ev.normalForce = force;
                ev.slideSpeed = slide;
                pairIdx[key] = I.contactEvents.size();
                I.contactEvents.push_back(ev);
            } else {
                SolidContactEvent& ev = I.contactEvents[it->second];
                ev.normalForce += force;
                ev.approachSpeed = std::max(ev.approachSpeed, c.approachSpeed);
                ev.slideSpeed = std::max(ev.slideSpeed, slide);
            }
        }
    }
    I.tapStep(dt);
    I.steps++;
    for (const Island& isl : I.islands) {
        // A sleeper wakes for the next step when a joint to it gave, or what it is joined to
        // is moving fast: what it carries (an awake neighbour's weight on it, or a slow one
        // stopped against it) does not wake it.
        for (std::uint32_t k = 0; k < isl.jointCount; k++) {
            const Joint& j = I.joints[I.islandJoints[isl.joints + k]];
            if (j.broken) continue;
            Body& A = I.bodies[j.a];
            Body& B = I.bodies[j.b];
            if (A.asleep == B.asleep) continue;
            const Body& moving = A.asleep ? B : A;
            if (j.gaveNow < kWakeGive && vlen2(moving.v) < kWakeSpeed2) continue;
            Body& sleeper = A.asleep ? A : B;
            if (!sleeper.wakeNext) I.wakeList.push_back(A.asleep ? j.a : j.b);
            sleeper.wakeNext = true;
        }
        for (std::uint32_t k = 0; k < isl.bodyCount; k++) {
            Body& b = I.bodies[I.islandBodies[isl.bodies + k]];
            // Still while it is slow, or stays where it was when it came still: its speed alone
            // is no measure, a substep's one pass leaving a standing tower's members a speed (g h
            // for each storey the pass has not reached) that moves them nowhere.
            if (b.still == 0) {
                b.stillAt = b.p;
                b.stillQ = b.q;
            }
            const bool slow = vlen2(b.v) < kSleepSpeed2 && vlen2(b.w) < kSleepSpeed2;
            if (slow || (vlen2(b.p - b.stillAt) < kStillMove * kStillMove &&
                         vlen2(rotationBetween(b.q, b.stillQ)) < kStillTurn * kStillTurn))
                b.still += dt;
            else
                b.still = 0;
        }
    }
    // A body still long enough, with every awake body joined to it still as long, sleeps: held
    // where it is, fixed to what touches it. (Its neighbours, stopped against it, are barely
    // moving: the joints between them hold them without giving.)
    I.sleepers.clear();
    for (const std::uint32_t i : I.islandBodies) {
        const Body& b = I.bodies[i];
        if (b.asleep || b.still < kSleepTime) continue;
        bool settled = true;
        for (const std::uint32_t ji : I.jointsOf[i]) {
            const Joint& j = I.joints[ji];
            const Body& o = I.bodies[j.a == i ? j.b : j.a];
            if (!j.broken && !o.asleep && o.invMass > 0 && o.still < kSleepTime) {
                settled = false;
                break;
            }
        }
        if (settled) I.sleepers.push_back(i);
    }
    for (const std::uint32_t i : I.sleepers) {
        Body& b = I.bodies[i];
        b.asleep = true;
        b.v = b.w = Vec3{0, 0, 0};
        I.addResting(i);
        I.markAwake(i, false);
        for (const std::uint32_t ji : I.jointsOf[i]) {
            Joint& j = I.joints[ji];
            if (I.bodies[j.a].asleep || I.bodies[j.a].invMass == 0)
                if (I.bodies[j.b].asleep || I.bodies[j.b].invMass == 0) j.force = j.moment = 0;
        }
    }
    const auto t3 = clock::now();
    I.counts.collideMs = std::chrono::duration<double, std::milli>(tc - t0).count();
    I.counts.islandsMs = std::chrono::duration<double, std::milli>(t1 - tc).count();
    I.counts.solveMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    I.counts.afterMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
    I.counts.stepMs = std::chrono::duration<double, std::milli>(t3 - t0).count();
    I.counts.islands = static_cast<int>(I.islands.size());
    I.counts.largest = I.islandOrder.empty() ? 0 : static_cast<int>(I.islands[I.islandOrder[0]].bodyCount);
}

// --- reading ------------------------------------------------------------------------------

void Solid::poses(float* out, std::uint32_t first, std::uint32_t count) const {
    const auto& B = impl_->bodies;
    const std::size_t end = std::min<std::size_t>(B.size(), static_cast<std::size_t>(first) + count);
    for (std::size_t i = first; i < end; i++) {
        const Body& b = B[i];
        const Vec3 p = b.p.f();
        out[0] = p.x; out[1] = p.y; out[2] = p.z;
        out[3] = b.q.x; out[4] = b.q.y; out[5] = b.q.z; out[6] = b.q.w;
        out += 7;
    }
}

const std::vector<std::uint32_t>& Solid::awakeBodies() const { return impl_->awakeSet; }

void Solid::addGround(const SolidGroundDesc& d) {
    if (d.nx < 2 || d.nz < 2 || !d.heights || !(d.cell > 0)) return;
    GroundTile t;
    t.x0 = d.x0;
    t.z0 = d.z0;
    t.cell = d.cell;
    t.nx = d.nx;
    t.nz = d.nz;
    t.h.assign(d.heights, d.heights + static_cast<std::size_t>(d.nx) * d.nz);
    t.top = *std::max_element(t.h.begin(), t.h.end());
    impl_->groundTop = std::max(impl_->groundTop, t.top);
    // (The newest first: laid over what was before.)
    impl_->ground.insert(impl_->ground.begin(), std::move(t));
}

float Solid::groundAt(float x, float z, float n[3]) const {
    Vec3 nn;
    const float h = impl_->groundAt(x, z, nn);
    n[0] = nn.x;
    n[1] = nn.y;
    n[2] = nn.z;
    return h;
}

float Solid::Impl::groundAt(float x, float z, Vec3& n) const {
    for (const GroundTile& t : ground) {
        const float fx = (x - t.x0) / t.cell, fz = (z - t.z0) / t.cell;
        if (!(fx >= 0 && fz >= 0 && fx <= t.nx - 1 && fz <= t.nz - 1)) continue;
        const int i = std::min(static_cast<int>(fx), t.nx - 2), k = std::min(static_cast<int>(fz), t.nz - 2);
        const float u = fx - i, w = fz - k;
        const float* r0 = t.h.data() + static_cast<std::size_t>(k) * t.nx + i;
        const float* r1 = r0 + t.nx;
        const float h00 = r0[0], h10 = r0[1], h01 = r1[0], h11 = r1[1];
        const float dx = ((h10 - h00) * (1 - w) + (h11 - h01) * w) / t.cell;
        const float dz = ((h01 - h00) * (1 - u) + (h11 - h10) * u) / t.cell;
        const float l = std::sqrt(dx * dx + dz * dz + 1.0f);
        n = Vec3{-dx / l, 1.0f / l, -dz / l};
        return (h00 * (1 - u) + h10 * u) * (1 - w) + (h01 * (1 - u) + h11 * u) * w;
    }
    n = Vec3{0, 1, 0};
    return desc.groundY;
}

void Solid::pose(std::uint32_t body, float p[3], float q[4]) const {
    if (body >= impl_->bodies.size()) return;
    const Body& b = impl_->bodies[body];
    const Vec3 at = b.p.f();
    p[0] = at.x; p[1] = at.y; p[2] = at.z;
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
const std::vector<SolidContactEvent>& Solid::contactEvents() const { return impl_->contactEvents; }
const std::vector<SolidBreakEvent>& Solid::breakEvents() const { return impl_->breakEvents; }

void Solid::setBodyMaterial(std::uint32_t body, std::string material) {
    if (body < impl_->bodies.size()) impl_->bodies[body].material = std::move(material);
}

const std::string& Solid::bodyMaterial(std::uint32_t body) const {
    static const std::string kEmpty;
    return body < impl_->bodies.size() ? impl_->bodies[body].material : kEmpty;
}

BodyShapeInfo Solid::bodyShapeInfo(std::uint32_t body) const {
    BodyShapeInfo info;
    if (body >= impl_->bodies.size()) return info;
    const Body& b = impl_->bodies[body];
    if (body == kGround) {
        info.shape = BodyShape::Slab;
        info.extentSize = 20.0f;
        info.mass = 0.0f;
        return info;
    }
    float h[3] = {b.half.x, b.half.y, b.half.z};
    if (h[0] > h[1]) std::swap(h[0], h[1]);
    if (h[1] > h[2]) std::swap(h[1], h[2]);
    if (h[0] > h[1]) std::swap(h[0], h[1]);
    const float mid = std::max(1e-4f, h[1]);
    if (h[0] / mid < 0.25f) {
        info.shape = BodyShape::Slab;
        info.extentSize = 2.0f * std::sqrt(std::max(1e-6f, h[1] * h[2]));
    } else if (h[2] / mid > 3.0f) {
        info.shape = BodyShape::Rod;
        info.extentSize = 2.0f * h[2];
    } else {
        info.shape = BodyShape::Box;
        info.extentSize = 2.0f * std::cbrt(std::max(1e-9f, h[0] * h[1] * h[2]));
    }
    info.mass = b.invMass > 0.0f ? (1.0f / b.invMass) : 0.0f;
    return info;
}

std::uint64_t Solid::stepCount() const { return impl_->steps; }

SolidCounts Solid::counts() const {
    const auto& I = *impl_;
    SolidCounts c = I.counts;
    c.bodies = static_cast<int>(I.bodies.size()) - 1;
    c.awake = I.awakeNow;
    c.joints = static_cast<int>(I.joints.size());
    c.broken = I.brokenAll;
    c.contacts = static_cast<int>(I.contacts.size());
    c.workers = I.pool->threads();
    return c;
}

}  // namespace bro::dynamics
