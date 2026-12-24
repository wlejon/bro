// What a world was asked for that cannot be done, or not as it was meant (World::warnings): found where
// it is asked, so that it is not first seen as something flying off many steps later.

#include "thin_solve.h"
#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <string_view>

namespace bro::dynamics {

using namespace world_detail;

namespace {

constexpr std::size_t kMost = 256;     // of them kept
constexpr double kTurn = 1.0;          // rad in a step
constexpr double kLed = 15;            // m/s, a held point
constexpr double kLonger = 1.15;       // than it is, for what does not stretch

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
std::string words(const char* how, ...) {
    char to[400];
    va_list v;
    va_start(v, how);
    std::vsnprintf(to, sizeof to, how, v);
    va_end(v);
    return to;
}

}  // namespace

void World::Impl::warn(const char* kind, std::uint32_t body, std::uint32_t thin, double how, std::string text) {
    for (Warning& w : warned) {
        if (w.body != body || w.thin != thin || w.kind != kind) continue;
        w.times++;
        if (how > w.how) {   // the worst of them is told
            w.how = how;
            w.text = std::move(text);
        }
        return;
    }
    if (warned.size() < kMost) warned.push_back({kind, std::move(text), body, thin, 1, how});
}

// Whether `what` can be done to a body; when not, why.
bool World::Impl::can(const char* what, std::uint32_t body, bool sound, bool pushes) {
    if (!hasValidBody(body)) {
        warn(what, body, kWorld, 0, words("%s: there is no body %d", what, body == kWorld ? -1 : static_cast<int>(body)));
        return false;
    }
    if (!sound) {
        warn(what, body, kWorld, 0, words("%s: what body %u was given is not all finite numbers: left out", what, body));
        return false;
    }
    const b3BodyType type = b3Body_GetType(bodies[body].id);
    if ((type == b3_staticBody && std::string_view(what) != "setPose") || (pushes && type == b3_kinematicBody)) {
        warn(what, body, kWorld, 0, words("%s does nothing to body %u: it is %s", what, body,
                                          type == b3_staticBody ? "fixed (no mass, and not kinematic)" : "kinematic, which nothing pushes"));
    }
    return true;
}

// Before a body is sent to a pose in one step.
void World::Impl::sent(std::uint32_t body, const b3WorldTransform& to, float dt) {
    const b3BodyId id = bodies[body].id;
    if (b3Body_GetType(id) == b3_staticBody) return;
    const b3WorldTransform is = b3Body_GetTransform(id);
    const double by = std::abs(static_cast<double>(is.q.s) * to.q.s + static_cast<double>(is.q.v.x) * to.q.v.x +
                               static_cast<double>(is.q.v.y) * to.q.v.y + static_cast<double>(is.q.v.z) * to.q.v.z);
    const double turn = 2 * std::acos(std::min(1.0, by));
    if (turn > kTurn) {
        warn("moveTo turn", body, kWorld, turn, words("moveTo: body %u is turned %.2f rad in one step of %.1f ms, sweeping round through all "
                                                      "that is about it (setPose puts it there without)", body, turn, dt * 1e3));
    }
    const double x = to.p.x - is.p.x, y = to.p.y - is.p.y, z = to.p.z - is.p.z, far = std::sqrt(x * x + y * y + z * z);
    const b3AABB box = b3Body_ComputeAABB(id);
    const double size = b3Length(b3Sub(box.upperBound, box.lowerBound));
    const double most = b3World_GetMaximumLinearSpeed(world);
    if (far > most * dt * 1.001) {
        warn("moveTo far", body, kWorld, far, words("moveTo: body %u is sent %.3g m in one step of %.1f ms, faster than maxSpeed (%.0f m/s): it does "
                                                    "not get there", body, far, dt * 1e3, most));
    } else if (far > size) {
        warn("moveTo far", body, kWorld, far, words("moveTo: body %u, %.2g m across, is sent %.3g m in one step of %.1f ms: it can pass what is between "
                                                    "without touching it (setPose puts it there at rest)", body, size, far, dt * 1e3));
    }
}

const std::vector<Warning>& World::warnings() const { return impl_->warned; }

// As a step begins: where points are held, and what lies in what.
void ThinSolve::doubtful() {
    for (std::size_t q = 0; q < t.things.size(); q++) {
        Thin* k = t.things[q].get();
        if (!k) continue;
        const auto thin = static_cast<std::uint32_t>(q);
        for (const Thin::Hold& g : k->holds) {
            if (g.body != kWorld) continue;
            const Point& p = pt[static_cast<std::size_t>(base[q] + g.point)];
            const double far = length(p.at - p.from);
            if (far > kLed * T) {
                w.warn("hold far", kWorld, thin, far, words("hold: point %d of thin %u is led %.3g m in one step of %.1f ms (%.0f m/s): the rest of it is "
                                                            "whipped after (lead it over more steps)", g.point, thin, far, T * 1e3, far / T));
            }
        }
        const auto in = [&](const Contact& c, const char* kind, const char* how) {
            const Point& p = pt[static_cast<std::size_t>(c.p[0])];
            const double deep = -dot(p.x - c.at, c.n);
            if (c.body < 0 || c.points != 1 || deep < p.radius || c.p[0] < base[q] || c.p[0] >= base[q] + static_cast<std::int32_t>(k->count())) return;
            const std::uint32_t body = bodies[static_cast<std::size_t>(c.body)].slot;
            w.warn(kind, body, thin, deep, words("point %d of thin %u %s %.1f mm inside body %u", c.p[0] - base[q], thin, how, deep * 1e3, body));
        };
        for (const Contact& c : heldIn) in(c, "held inside", "is held");
        if (k->begun) continue;
        k->begun = true;
        for (const Contact& c : contacts) in(c, "begins inside", "begins");
    }
    heldIn.clear();
}

// As it ends: what does not stretch and yet has.
void ThinSolve::strained() {
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k || lists[q].led || k->desc.stretch > 0) continue;
        double most = kLonger;
        const Thin::Edge* worst = nullptr;
        for (const Thin::Edge& e : k->edges) {
            if (e.cut) continue;
            const double l = length(pt[static_cast<std::size_t>(base[q] + e.b)].x - pt[static_cast<std::size_t>(base[q] + e.a)].x) / e.rest;
            if (l > most) most = l, worst = &e;
        }
        if (!worst) continue;
        const auto thin = static_cast<std::uint32_t>(q);
        w.warn("stretched", kWorld, thin, most, words("thin %u, which does not stretch, is %.2f times its length between points %d and %d: what holds it is "
                                                      "farther apart than it reaches, or what is in it is too wide", thin, most, worst->a, worst->b));
    }
}

}  // namespace bro::dynamics
