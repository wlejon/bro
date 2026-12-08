#include "dynamics/event_tap.h"
#include "dynamics/solid_internal.h"
#include "dynamics/world_internal.h"

#include <utility>

namespace bro::dynamics {

void World::Impl::tapStep(float dt) {
    if (dt > 0.0f) simTime += static_cast<double>(dt);
    if (!tap.on) return;
    WorldEvents& ev = tap.events;
    for (const Hit& h : hits) {
        if (ev.hits.size() >= WorldTap::kMaxHits) { ev.dropped++; continue; }
        ev.hits.push_back({h, simTime});
    }
    for (const auto& st : structures) {
        if (!st) continue;
        for (const FractureInfo& f : st->fractures()) {
            if (ev.fractures.size() >= WorldTap::kMaxFractures) { ev.dropped++; continue; }
            ev.fractures.push_back({f, st->material(), simTime});
        }
    }
}

double World::simTime() const { return impl_->simTime; }

void World::setEventTap(bool on) {
    join();
    impl_->tap.on = on;
    if (!on) impl_->tap.events = WorldEvents{};
}

void World::takeEvents(WorldEvents& out) {
    join();
    WorldEvents& ev = impl_->tap.events;
    out.hits.clear();
    out.fractures.clear();
    std::swap(out.hits, ev.hits);
    std::swap(out.fractures, ev.fractures);
    out.dropped = ev.dropped;
    ev.dropped = 0;
}

void Solid::Impl::tapStep(float dt) {
    if (dt > 0.0f) simTime += static_cast<double>(dt);
    if (!tap.on) return;
    SolidEvents& ev = tap.events;
    for (const SolidContactEvent& c : contactEvents) {
        if (ev.contacts.size() >= SolidTap::kMaxContacts) { ev.dropped++; continue; }
        ev.contacts.push_back({c, simTime});
    }
    for (const SolidBreakEvent& b : breakEvents) {
        if (ev.breaks.size() >= SolidTap::kMaxBreaks) { ev.dropped++; continue; }
        ev.breaks.push_back({b, simTime});
    }
}

double Solid::simTime() const { return impl_->simTime; }

void Solid::setEventTap(bool on) {
    impl_->tap.on = on;
    if (!on) impl_->tap.events = SolidEvents{};
}

void Solid::takeEvents(SolidEvents& out) {
    SolidEvents& ev = impl_->tap.events;
    out.contacts.clear();
    out.breaks.clear();
    std::swap(out.contacts, ev.contacts);
    std::swap(out.breaks, ev.breaks);
    out.dropped = ev.dropped;
    ev.dropped = 0;
}

}  // namespace bro::dynamics
