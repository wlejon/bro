// The water of a world and its waves, and the skins bodies meet it with (world_water.cpp).
#pragma once

#include "dynamics/world.h"
#include "thin_math.h"
#include "water_wakes.h"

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
    Wakes wakes;
    double time = 0;                  // s: the world's steps so far

    bool any() const { return water.density > 0; }
    bool still() const { return waves.empty() && !wakes.any() && water.flow[0] == 0 && water.flow[1] == 0 && water.flow[2] == 0; }
    double highest() const;
    Place at(thin_detail::D3 x, bool bodies = true) const;   // bodies: with the waves they make
    // y: how high it stands; x, z: how it slopes. Without what is too short to show at points so far apart.
    thin_detail::D3 surface(double x, double z, double apart) const;
    void set(const World::Water& to, double g);
    void turnTo(double t);
};

// Faces of its surface, seen from above.
struct WaterFaces {
    struct Flat { double x = 0, z = 0; };
    struct Fine { double x = 0, z = 0, reach = 0; };
    std::vector<Flat> v;
    std::vector<std::uint32_t> t;
    std::vector<Fine> about;          // where they are small, how far about,
    double size = 0, cell = 0;        // and what World::waterMesh was asked for
};

struct WaterSkin {
    std::vector<thin_detail::D3> p;   // in the body's space
    std::vector<std::int32_t> t;      // three a face, seen from outside counter-clockwise
    std::vector<thin_detail::D3> lids;  // the middles of its open rims (numbered on from p),
    std::vector<std::int32_t> lid;    // and faces from those that would close it
    std::vector<std::int32_t> rim;    // their edges, two points each
    std::vector<std::int32_t> room;   // what of its faces goes on to a rim: those the water in it lies in
    double held = 0;                  // m^3 of water in there
    double level = 0;                 // how high that stood when last asked, from the body's centre
    thin_detail::D3 lies;             // and where its middle is from there
    double reach = 0;                 // of the farthest from the body's origin
    b3BodyId body = b3_nullBodyId;
    int shapes = 0;                   // how many it was made of
    bool given = false;               // told (World::setSkin), not made of the body's shapes
};

// What runs in and out of an open skin over its rim (water_held.cpp); whether any did. `about`: the body's centre.
bool holds(const Sea& sea, WaterSkin& skin, b3BodyId id, thin_detail::D3 about, double g, double dt);
// How high the water in it stands in the world.
double levelIn(const WaterSkin& skin, b3BodyId id);

}  // namespace bro::dynamics
