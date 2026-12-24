// What presses on what after a step, of the bodies and of the thin things, told one way.

#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;

namespace {

void turnAbout(ContactPoint& c) {
    std::swap(c.a, c.b);
    for (int i = 0; i < 3; i++) {
        c.normal[i] = -c.normal[i];
        c.friction[i] = -c.friction[i];
    }
}

}  // namespace

void World::contactsOfBody(std::uint32_t body, bool once, std::vector<ContactPoint>& out) const {
    const b3BodyId id = impl_->bodies[body].id;
    const int capacity = b3Body_GetContactCapacity(id);
    if (capacity < 1) return;
    std::vector<b3ContactData>& scratch = impl_->contactScratch;
    if (static_cast<int>(scratch.size()) < capacity) scratch.resize(static_cast<std::size_t>(capacity));
    const int count = b3Body_GetContactData(id, scratch.data(), capacity);
    const float perStep = 1 / std::max(1e-6f, impl_->lastDt);
    for (int i = 0; i < count; i++) {
        const b3ContactData& c = scratch[static_cast<std::size_t>(i)];
        std::uint32_t sides[2] = {kWorld, kWorld};
        const bool known[2] = {impl_->bodyOf(c.shapeIdA, sides[0]), impl_->bodyOf(c.shapeIdB, sides[1])};
        for (int k = 0; k < 2; k++) if (!known[k]) sides[k] = kWorld;
        const bool first = sides[0] == body;
        const std::uint32_t other = first ? sides[1] : sides[0];
        if (once && other != kWorld && !impl_->bodies[other].fixed && other < body) continue;
        const float mu = std::sqrt(b3Shape_GetFriction(c.shapeIdA) * b3Shape_GetFriction(c.shapeIdB));
        const b3Pos origin = b3Body_GetWorldCenter(b3Shape_GetBody(c.shapeIdA));
        for (int m = 0; m < c.manifoldCount; m++) {
            const b3Manifold& mf = c.manifolds[m];
            float all = 0, last = 0;
            for (int k = 0; k < mf.pointCount; k++) {
                all += std::max(0.0f, mf.points[k].totalNormalImpulse);
                last += std::max(0.0f, mf.points[k].normalImpulse);
            }
            if (!(all > 0)) continue;
            const float grip = b3Length(mf.frictionImpulse), way = first ? -1.0f : 1.0f;
            for (int k = 0; k < mf.pointCount; k++) {
                const float imp = mf.points[k].totalNormalImpulse;
                if (!(imp > 0)) continue;
                ContactPoint p;
                p.a.body = body;
                p.b.body = other;
                const b3Pos at = b3OffsetPos(origin, mf.points[k].anchorA);
                p.at[0] = at.x; p.at[1] = at.y; p.at[2] = at.z;
                p.press = imp * perStep;
                // (The manifold's grip is one, at its middle: to each point by what it presses with.)
                const float f = way * static_cast<float>(impl_->lastSubsteps) * perStep * imp / all;
                const float n[3] = {mf.normal.x, mf.normal.y, mf.normal.z};
                const float g[3] = {mf.frictionImpulse.x, mf.frictionImpulse.y, mf.frictionImpulse.z};
                float here[3], va[3], vb[3] = {0, 0, 0}, along = 0;
                putPos(here, at);
                velocityAt(body, here, va);
                if (other != kWorld) velocityAt(other, here, vb);
                for (int e = 0; e < 3; e++) {
                    p.normal[e] = n[e] * way;
                    p.friction[e] = g[e] * f;
                    va[e] -= vb[e];
                    along += va[e] * n[e];
                }
                float over = 0;
                for (int e = 0; e < 3; e++) over += (va[e] - along * n[e]) * (va[e] - along * n[e]);
                p.slide = std::sqrt(over);
                p.grip = mu * last > 0 ? std::min(1.0f, grip / (mu * last)) : 0;
                p.gap = mf.points[k].separation;
                out.push_back(p);
            }
        }
    }
}

void World::contacts(std::vector<ContactPoint>& out) const {
    out.clear();
    for (std::uint32_t b = 0; b < impl_->bodies.size(); b++)
        if (impl_->hasValidBody(b) && !impl_->bodies[b].fixed) contactsOfBody(b, true, out);
    out.insert(out.end(), impl_->thin.touching.begin(), impl_->thin.touching.end());
}

void World::contactsOf(std::uint32_t body, std::vector<ContactPoint>& out) const {
    out.clear();
    if (!impl_->hasValidBody(body)) return;
    contactsOfBody(body, false, out);
    for (const ContactPoint& c : impl_->thin.touching) {
        if (c.b.body != body) continue;   // (a thin thing is always the first)
        out.push_back(c);
        turnAbout(out.back());
    }
}

void World::contactsOfThin(std::uint32_t thin, std::vector<ContactPoint>& out) const {
    out.clear();
    if (thin == kWorld) return;
    for (const ContactPoint& c : impl_->thin.touching) {
        if (c.a.thin != thin && c.b.thin != thin) continue;
        out.push_back(c);
        if (c.a.thin != thin) turnAbout(out.back());
    }
}

}  // namespace bro::dynamics
