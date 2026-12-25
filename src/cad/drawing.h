#pragma once

// A solid seen from a side, as lines on paper with what is behind left out or told
// apart.

#include "cad/body.h"

namespace bro::cad {

struct Stroke {
    enum Kind : uint8_t { Sharp, Smooth, Outline } kind = Sharp;  // an edge, one its faces go over smoothly, or where a round face turns away
    bool hidden = false;
    int edge = -1;
    std::vector<V2> pts;
    // A circle or an arc seen square on.
    bool round = false;
    V2 c;
    double r = 0;
};

/// `at`: x to the right and y up on the paper, z toward the eye.
std::vector<Stroke> project(const Body& b, const Frame& at, bool hidden, bool smooth);

}  // namespace bro::cad
