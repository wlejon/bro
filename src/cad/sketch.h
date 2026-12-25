#pragma once

// A plane sketch's constraints solved: numbers (places and radii) moved as little as
// they need be until all constraints hold, and what is left free or in conflict.

#include "cad/math.h"

namespace bro::cad {

/// What a constraint is about, by the places of its numbers. A point is the place of
/// its x, y following; a radius the place of itself.
enum class Rule : uint8_t {
    Coincident,     // p q
    Horizontal,     // p q
    Vertical,       // p q
    Distance,       // p q, value
    DistanceX,      // p q, value: q.x - p.x
    DistanceY,      // p q, value
    LineDistance,   // p a b, value: p from the line a b
    Parallel,       // a b c d
    Perpendicular,  // a b c d
    Angle,          // a b c d, value: from a b counterclockwise to c d
    EqualLength,    // a b c d
    Same,           // r s: two radii
    Value,          // r, value
    TangentLine,    // a b c r: a line and a circle
    TangentCircles, // c r d s
    TangentAt,      // p a b c: at p, where the line a b ends on a circle about c
    TangentArcs,    // p c d: at p, where two arcs meet
    OnLine,         // p a b
    OnCircle,       // p c r
    Symmetric,      // p q a b: about a line
    Middle,         // p a b
};

struct Constraint {
    Rule rule = Rule::Coincident;
    std::vector<int> at;
    double value = 0;
};

struct Solved {
    bool ok = false;
    double worst = 0;             // how far from holding the worst constraint is
    std::vector<double> v;
    int freedom = 0;              // how many numbers could still be chosen
    std::vector<char> loose;      // of each number: can it still move
    /// Constraints that others already say, and those others.
    std::vector<std::pair<int, std::vector<int>>> spare;
    /// When not ok: constraints that cannot hold together, none of which can be left
    /// out of the list.
    std::vector<int> conflict;
};

/// `held`: numbers that do not move.
Solved solveSketch(const std::vector<double>& v, const std::vector<char>& held, const std::vector<Constraint>& c);

}  // namespace bro::cad
