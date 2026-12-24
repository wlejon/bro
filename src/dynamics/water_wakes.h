// The waves that bodies make: a square of the sea's surface, pressed on by what floats in it (water_wakes.cpp).
#pragma once

#include "dynamics/fanout.h"
#include "thin_math.h"

#include <complex>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

struct Wakes {
    struct Place { double height = 0, x = 0, z = 0; };   // over the sea as it would be, and how that slopes

    int n = 0;                        // cells to a side, a power of two; 0: there are none
    double cell = 0;
    std::int64_t fromX = 0, fromZ = 0;  // where the square begins, in cells
    std::vector<float> rises;         // m, over what lies still under each body
    std::vector<float> pressed;       // m of water that bodies take the place of
    bool lies = false;                // `pressed` is of a step that was
    std::vector<float> runs;          // m^2/s: the potential of how it flows, at the surface

    bool any() const { return n > 0; }
    void set(double size, double cell, double x, double z);
    void clear() { *this = {}; }
    void goTo(double x, double z);    // the square's middle, in whole cells; what is on it stays where it is
    Place at(double x, double z) const;
    // What floats pushes the water away: first nothing, then each piece of a skin (its corners, how deep each is),
    // then the time that passes. `reach`: what is deeper than the body is large hardly shows.
    void lift();
    void press(const thin_detail::D3 (&x)[3], const double (&deep)[3], double reach);
    void step(double dt, double g, Fanout& threads);

private:
    using C = std::complex<float>;
    std::vector<float> before;        // `pressed`, a step ago
    std::vector<C> field, turned, turns;
    std::vector<float> keeps, lifts, falls, calms;   // by wave: what a step does to it
    double madeFor = 0, madeAt = 0;
    void make(double dt, double g);
    void transform(bool back, Fanout& threads);
};

}  // namespace bro::dynamics
