#pragma once

#include "gfx/path.h"

#include <cmath>

namespace bro::canvas {

/// "Ensure there is a subpath" (HTML, Building paths): a path with nothing in
/// it begins where the first segment put to it says, not at the origin.
inline gfx::Path& openedAt(gfx::Path& path, float x, float y) {
    if (path.empty()) path.moveTo(x, y);
    return path;
}

/// How far arc() and ellipse() turn from `start` to `end`, in radians: a whole
/// turn at most, clockwise on the screen unless `acw`.
inline float sweepOf(float start, float end, bool acw) {
    constexpr double kTurn = 6.283185307179586;
    double sweep = double(end) - double(start);
    // Two angles written a turn apart are, as floats, not quite.
    if (acw ? sweep <= -kTurn + 1e-5 : sweep >= kTurn - 1e-5) return float(acw ? -kTurn : kTurn);
    sweep = std::fmod(sweep, kTurn);
    if (acw && sweep > 0) sweep -= kTurn;
    else if (!acw && sweep < 0) sweep += kTurn;
    return float(sweep);
}

inline void addArc(gfx::Path& path, float cx, float cy, float radius, float start, float end, bool acw) {
    const float x = cx + radius * std::cos(start), y = cy + radius * std::sin(start);
    openedAt(path, x, y).lineTo(x, y);
    path.arc({cx - radius, cy - radius, cx + radius, cy + radius}, start, sweepOf(start, end, acw));
}

inline void addEllipse(gfx::Path& path, float cx, float cy, float rx, float ry, float rotation, float start, float end,
                       bool acw) {
    const gfx::Matrix place = gfx::Matrix::translate(cx, cy) * gfx::Matrix::rotate(rotation);
    const gfx::Point from{rx * std::cos(start), ry * std::sin(start)};
    gfx::Path arc;
    arc.moveTo(from);
    arc.arc({-rx, -ry, rx, ry}, start, sweepOf(start, end, acw));
    const gfx::Point first = place.map(from);
    openedAt(path, first.x, first.y).lineTo(first);
    path.addPath(arc, place, /*extend=*/true);
}

} // namespace bro::canvas
