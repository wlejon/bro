// Thin matter: ropes, cords, hair and sheets of cloth in a dynamics::World, stepped with it.
//
// A thin thing is points with mass, joined by edges: one after another (a cord), or the edges
// of triangles (a sheet). Edges keep their length, bends push back, points and edges keep their
// thickness from each other, from other thin things and from the world's bodies, and grip what
// they touch by friction, so a knot holds by itself. Bodies feel all of it: a load hangs on a
// rope, a net holds a crate.
//
// Each substep finds the places where all forces balance (implicit Euler), a block at a time and
// over again: a cord's points all at once along its length, the bodies it is held by among them, so
// a long cord with a heavy load is no longer than a short one; a sheet's points one by one; each
// body that is pressed on. What touches presses as a firm spring does and grips with a force that
// goes on from substep to substep, so a taut knot stands still. Which side of each
// other two edges are on is remembered while they touch: they do not slip through.
//
// What it leaves out: twist (a cord turned about itself does not mind).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace bro::dynamics {

struct ThinDesc {
    std::vector<float> points;             // x y z a point
    std::vector<std::int32_t> triangles;   // three a triangle: a sheet; none: a cord through the points
    bool closed = false;                   // a cord whose last point joins its first
    float radius = 0.005f;                 // half its thickness (m)
    float mass = 0.1f;                     // of all of it (kg)
    float friction = 0.5f;
    float stretch = 0.0f;                  // how much longer it gets a newton (a sheet: a newton a metre of its width): 0 not at all
    float bend = 0.0f;                     // against bending: a cord's EI (N m^2), a sheet's D (N m)
    bool keepShape = false;                // it bends back to the shape it was made in, not to straight or flat
    float damping = 3.0f;                  // how fast neighbours come to one speed (1/s)
    float drag = 1.1f;                     // of the air on it (its drag coefficient)
    float density = 1300.0f;               // of what it is made of (kg/m^3): in water, whether it sinks
    float strength = 0.0f;                 // the pull that parts a cord (N), or tears a sheet (N a metre of its width); 0: none does
    std::uint32_t layers = 1;
    std::uint32_t mask = 0xffffffffu;
    bool touchSelf = true;
};

class Thin {
public:
    // Up to four points whose weighted sum is nought when it lies straight or flat.
    struct Bend {
        std::int32_t p[4] = {-1, -1, -1, -1};
        double c[4] = {0, 0, 0, 0};
        double rest = 0;        // the length of that sum at rest
        double compliance = 0;
    };
    struct Edge {
        std::int32_t a = 0, b = 0;
        double rest = 0;
        double pull = 0;        // N, over the last step
        double now = 0;         // N, in the last substep
        double wide = 0;        // m: how much of a sheet's width it carries
        bool cut = false;
    };
    // A point held: on a body (at its place there), or in the world, carried from `from` to `at`
    // over the next step.
    bool begun = false;   // a step of it has been taken
    struct Hold {
        std::int32_t point = 0;
        std::uint32_t body = 0xffffffffu;
        double at[3] = {0, 0, 0};
        double from[3] = {0, 0, 0};
        double through = 0;   // of a cord on a body: how far along it from here it is inside that body (found each step)
    };

    // Whether a description can be made: finite, points apart, indices within.
    static bool sound(const ThinDesc& d);
    explicit Thin(ThinDesc d);

    std::size_t count() const { return x.size() / 3; }
    bool sheet() const { return !desc.triangles.empty(); }
    // Holds a point; of one held already, where it is held changes.
    void hold(const Hold& h);
    // Holds every point in the world, each carried from where it is to its place in `to` (x y z a
    // point) over the next step.
    void lead(const std::vector<float>& to);
    // Whether all of it is held in the world: nothing moves it, and it is only a surface to the rest.
    bool led() const;
    void letGo(std::int32_t point);
    void letGoOf(std::uint32_t body);
    const Hold* held(std::int32_t point) const;
    // Parts a cord between point `edge` and the next.
    bool cut(std::int32_t edge);
    // A cord whose last point is where it is wound on: taken in there at `hauls` m/s, or paid out (less than 0).
    bool winds() const { return !sheet() && !desc.closed && !desc.keepShape; }
    // So much time of it: its last edge grows shorter or longer, no shorter than it can be.
    void haul(double seconds, double share);
    // Its last point's neighbour taken out, or others put in before it, so that the last edge has room for
    // another `seconds` of it and is no longer than need be. Whether any was.
    bool rewind(double seconds);
    // A sheet, where the pull across it over the last step was more than it holds: points part there, each
    // piece of it with one of its own, the new ones after all the others. Whether any did.
    bool tear();
    bool tears() const { return sheet() && desc.strength > 0; }
    // How far along the cord a point is (m).
    double along(std::int32_t point) const { return along_[static_cast<std::size_t>(point)]; }
    double length() const { return length_; }
    double restDistance2(std::int32_t a, std::int32_t b) const;

    // Its state (places, speeds, holds, cuts, pulls), for World's snapshots; the thing itself is not in it.
    void write(std::vector<std::uint8_t>& out) const;
    // Reads what write wrote for a thing like this one; false, and nothing changed, for any other.
    bool read(const std::uint8_t* data, std::size_t size, std::size_t& pos, bool apply,
              const std::function<bool(std::uint32_t)>& bodyLives);

    ThinDesc desc;
    std::vector<double> x, v;       // three a point
    std::vector<double> w;          // one over a point's mass
    std::vector<Edge> edges;
    std::vector<Bend> bends;
    std::vector<Hold> holds;        // by point
    std::vector<float> wind;        // m/s: three for all of it, or three a point
    std::vector<std::int32_t> source;  // a sheet's: the point as made that each is, or was torn from
    std::vector<double> inward;     // m: a sheet's point from its nearest edge, as made
    double hauls = 0;
    double hauled = 0;              // how fast it was as the last step ended: it comes to `hauls` evenly over the next
    std::uint32_t torn = 0;         // how many times its triangles have come to have other points

private:
    void weave();
    void span();                    // a cord's bends, masses and length, by its edges' own
    bool wound_ = false;            // it has been hauled: its edges are not as `desc.points` has them
    double made_ = 0;               // m: how long it was made, of desc.mass
    void margins();                 // thin_air.cpp
    // It in other pieces: each point torn from one of those it was made with. Null when they do not fit it.
    std::unique_ptr<Thin> pieced(const std::vector<std::int32_t>& from, const std::vector<std::int32_t>& triangles, const std::vector<Edge>& its) const;
    std::vector<double> along_;
    double length_ = 0;
    double perArea_ = 0;            // kg/m^2, of a sheet
};

}  // namespace bro::dynamics
