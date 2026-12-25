// The solving of a world's thin things (thin.h), all at once: they touch each other.
#pragma once

#include "dynamics/thin.h"
#include "dynamics/world.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::dynamics {

class ThinSolver {
public:
    // What the thin things pull and press on a body with, kept up through its next step, so that
    // a load they carry is carried while the body moves too.
    struct Carry {
        std::uint32_t body = 0;
        double force[3] = {0, 0, 0};
        double torque[3] = {0, 0, 0};  // about its centre
        float vel[3] = {0, 0, 0}, spin[3] = {0, 0, 0};  // as its step began (set then)
        double at[3] = {0, 0, 0};                       // and where its centre was, and how it was turned
        float turned[4] = {0, 0, 0, 1};
        bool sleeps = false;      // whether it may, but for the thin things on it
    };
    // What touched, and how it pressed: where the next step's contacts go on from.
    struct Kept {
        std::uint64_t key = 0;
        double force[3] = {0, 0, 0};
        double n[3] = {0, 0, 0};       // (a body's surface: in the body, as `at` is)
        double at[3] = {0, 0, 0};      // from the body's centre
        bool gone = false;             // the two are past each other: n is the way back
    };

    std::vector<std::unique_ptr<Thin>> things;  // by id
    std::vector<Carry> carried;
    std::vector<Kept> kept;
    std::vector<ContactPoint> touching;         // as the last step left them (World::contacts)
    float rate = 960.0f;                        // substeps a second
    double ms = 0;                              // the last step's time

    bool any() const {
        for (const auto& t : things) if (t) return true;
        return false;
    }
};

}  // namespace bro::dynamics
