// The water in a boat: what runs over its rim, how it lies in there, and what it weighs.
#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;

namespace {

constexpr double kOver = 0.54;        // of root g, a metre of rim, the 1.5th power of how deep it runs over that

// What of a room is under a level: its volume, that times where its middle is, and how large its surface is.
struct Under { double volume = 0, wide = 0; D3 at; };

// How the room lies now, from `about`.
struct Room {
    std::vector<D3> x;
    const WaterSkin& skin;
    double low = 1e30, high = -1e30;  // of all of it
    double brim = -1e30;              // the highest of its rims: over that there is air that cannot get out

    Room(const WaterSkin& s, b3BodyId id, D3 about) : skin(s) {
        const b3WorldTransform to = b3Body_GetTransform(id);
        const D3 from = D3{to.p.x, to.p.y, to.p.z} - about;
        x.resize(s.p.size() + s.lids.size());
        for (std::size_t i = 0; i < x.size(); i++) x[i] = from + of(b3RotateVector(to.q, toB3(i < s.p.size() ? s.p[i] : s.lids[i - s.p.size()])));
        for (const auto* t : {&s.room, &s.lid})
            for (const std::int32_t i : *t) low = std::min(low, x[static_cast<std::size_t>(i)].y), high = std::max(high, x[static_cast<std::size_t>(i)].y);
        for (const std::int32_t i : s.rim) brim = std::max(brim, x[static_cast<std::size_t>(i)].y);
    }

    // (Seen from a place in the level itself, what closes the room there has no volume of its own.)
    Under under(double level) const {
        Under u;
        for (const auto* t : {&skin.room, &skin.lid})
            for (std::size_t i = 0; i < t->size(); i += 3) {
                D3 k[4];
                int n = 0;
                for (std::size_t e = 0; e < 3; e++) {
                    auto a = x[static_cast<std::size_t>((*t)[i + e])], b = x[static_cast<std::size_t>((*t)[i + (e + 1) % 3])];
                    a.y -= level;
                    b.y -= level;
                    if (a.y < 0) k[n++] = a;
                    if ((a.y < 0) != (b.y < 0)) k[n++] = a + (b - a) * (a.y / (a.y - b.y));
                }
                for (int e = 1; e + 1 < n; e++) {
                    const D3 twice = cross(k[e] - k[0], k[e + 1] - k[0]);
                    const double v = dot(k[0], twice) / 6;
                    u.volume += v;
                    u.at += (k[0] + k[e] + k[e + 1]) * (v / 4);
                    u.wide -= twice.y / 2;
                }
            }
        u.at.y += level * u.volume;
        return u;
    }
};

}  // namespace

// Over a step of `dt`, with the water outside as `sea` has it. Whether any ran in or out.
bool holds(const Sea& sea, WaterSkin& skin, b3BodyId id, D3 about, double g, double dt) {
    skin.lies = {};
    if (skin.lid.empty()) return false;
    const Room room(skin, id, about);
    const auto outside = [&](D3 at) { return sea.at(at + about).height - about.y; };
    if (!(skin.held > 0)) {
        bool runs = false;
        for (std::size_t i = 0; i < skin.rim.size() && !runs; i++) {
            const D3 at = room.x[static_cast<std::size_t>(skin.rim[i])];
            runs = outside(at) > at.y;
        }
        if (!runs) return false;
    }
    // Where it stands: towards what is missing by how large the surface is, and never past what is known.
    Under now;
    const auto levelOf = [&](double volume) {
        double lo = room.low, hi = room.high, y = std::clamp(skin.level, lo, hi);
        for (int i = 0; i < 40; i++) {
            now = room.under(y);
            const double left = volume - now.volume;
            if (std::abs(left) < 1e-9 + 1e-7 * volume) break;
            (left > 0 ? lo : hi) = y;
            const double then = now.wide > 1e-9 ? y + left / now.wide : lo;
            y = then > lo && then < hi ? then : (lo + hi) / 2;
        }
        return skin.level = y;
    };
    const double most = std::max(0.0, room.under(room.brim).volume), before = skin.held;
    skin.held = std::min(skin.held, most);
    const double level = skin.held > 0 ? levelOf(skin.held) : room.low;
    double in = 0, out = 0, sees = -1e30, lowest = 1e30;   // m^3/s; the highest it comes in from, the lowest it runs out to
    for (std::size_t i = 0; i < skin.rim.size(); i += 2) {
        const D3 a = room.x[static_cast<std::size_t>(skin.rim[i])], b = room.x[static_cast<std::size_t>(skin.rim[i + 1])], at = (a + b) * 0.5;
        const double there = outside(at), here = level, top = std::max(there, here) - at.y;
        if (!(top > 0)) continue;
        const double back = std::max(0.0, std::min(there, here) - at.y) / top;
        const double runs = kOver * std::sqrt(g * top) * top * std::hypot(b.x - a.x, b.z - a.z) * std::pow(std::max(0.0, 1 - back * std::sqrt(back)), 0.385);
        if (there > here) in += runs, sees = std::max(sees, there);
        else out += runs, lowest = std::min(lowest, std::max(there, at.y));
    }
    // (No further than to where both sides stand alike.)
    if (in > out) skin.held = std::min(skin.held + (in - out) * dt, std::max(skin.held, room.under(std::min(sees, room.brim)).volume));
    else if (out > in) skin.held = std::max(skin.held - (out - in) * dt, std::min(skin.held, std::max(0.0, room.under(lowest).volume)));
    if (skin.held > 0) {
        levelOf(skin.held);
        skin.lies = now.at * (1 / std::max(1e-12, now.volume));
    }
    return std::abs(skin.held - before) > 1e-7;
}

double levelIn(const WaterSkin& skin, b3BodyId id) {
    const b3Pos c = b3Body_GetWorldCenter(id);
    const Room room(skin, id, {c.x, c.y, c.z});
    double lo = room.low, hi = room.high;
    for (int i = 0; i < 40; i++) (room.under((lo + hi) / 2).volume < skin.held ? lo : hi) = (lo + hi) / 2;
    return (lo + hi) / 2 + c.y;
}

double World::waterIn(std::uint32_t body) const {
    const auto it = impl_->skins.find(body);
    return hasBody(body) && it != impl_->skins.end() && B3_ID_EQUALS(it->second.body, impl_->bodies[body].id) ? it->second.held : 0;
}

bool World::setWaterIn(std::uint32_t body, double volume) {
    const auto it = impl_->skins.find(body);
    if (!hasBody(body) || it == impl_->skins.end() || !B3_ID_EQUALS(it->second.body, impl_->bodies[body].id) || it->second.lid.empty() || !(volume >= 0) || !std::isfinite(volume)) return false;
    it->second.held = volume;
    b3Body_SetAwake(it->second.body, true);
    return true;
}

}  // namespace bro::dynamics
