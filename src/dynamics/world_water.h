// The water of a world and its waves, and the skins bodies meet it with (world_water.cpp).
#pragma once

#include "dynamics/world.h"
#include "thin_math.h"

#include "box3d/id.h"

#include <cstdint>
#include <vector>

namespace bro::dynamics {

// What water a world has, as it is now. Its waves are those of deep water: each goes as fast as its length has
// it, and the water under it rides round in circles that are smaller the deeper.
struct Sea {
    struct Wave { double k = 0, omega = 0, half = 0, x = 1, z = 0, phase = 0, turn = 0; };
    struct Place {
        double height = 0;            // of the surface over it
        double presses = 0;           // as so many metres of still water would
        thin_detail::D3 flow;
    };
    World::Water water;
    std::vector<Wave> waves;
    double time = 0;                  // s: the world's steps so far

    bool any() const { return water.density > 0; }
    bool still() const { return waves.empty() && water.flow[0] == 0 && water.flow[1] == 0 && water.flow[2] == 0; }
    double highest() const;
    Place at(thin_detail::D3 x) const;
    void set(const World::Water& to, double g);
    void turnTo(double t);
};

struct WaterSkin {
    std::vector<thin_detail::D3> p;   // in the body's space
    std::vector<std::int32_t> t;      // three a face, seen from outside counter-clockwise
    double reach = 0;                 // of the farthest from the body's origin
    b3BodyId body = b3_nullBodyId;
    int shapes = 0;                   // how many it was made of
    bool given = false;               // told (World::setSkin), not made of the body's shapes
};

}  // namespace bro::dynamics
