// Where a path's markers go and which way they face.

#include "layout/svg_paint_internal.h"

#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace bro::layout {

namespace {

gfx::Point unitVec(gfx::Point v) {
    const float len = v.length();
    return len < 1e-4f ? gfx::Point{0, 0} : gfx::Point{v.x / len, v.y / len};
}

// First of up to three candidate directions with non-degenerate length.
gfx::Point nonzeroDir(gfx::Point a, gfx::Point b, gfx::Point c) {
    if (a.length() > 1e-4f) return a;
    if (b.length() > 1e-4f) return b;
    return c;
}

}  // namespace

std::vector<MarkerPt> markerVertices(const std::string& d) {
    std::vector<MarkerPt> out;
    const std::optional<gfx::Path> path = gfx::parseSvgPath(d);
    if (!path) return out;
    gfx::Point start;   // of the contour
    // On to `to`, leaving the vertex before it by `leave` and arriving by `arrive`.
    auto step = [&](gfx::Point to, gfx::Point leave, gfx::Point arrive) {
        if (!out.empty()) out.back().out = unitVec(leave);
        out.push_back({to, unitVec(arrive), {}});
    };
    size_t k = 0;
    for (gfx::Path::Verb v : path->verbs()) {
        const gfx::Point from = out.empty() ? start : out.back().p;
        const gfx::Point* p = path->points().data() + k;
        switch (v) {
        case gfx::Path::Verb::Move:
            start = p[0];
            out.push_back({p[0], {}, {}});
            k += 1;
            break;
        case gfx::Path::Verb::Line:
            step(p[0], p[0] - from, p[0] - from);
            k += 1;
            break;
        case gfx::Path::Verb::Quad:
            step(p[1], nonzeroDir(p[0] - from, p[1] - from, p[1] - from),
                 nonzeroDir(p[1] - p[0], p[1] - from, p[1] - from));
            k += 2;
            break;
        case gfx::Path::Verb::Cubic:
            step(p[2], nonzeroDir(p[0] - from, p[1] - from, p[2] - from),
                 nonzeroDir(p[2] - p[1], p[2] - p[0], p[2] - from));
            k += 3;
            break;
        case gfx::Path::Verb::Close:
            step(start, start - from, start - from);
            break;
        }
    }
    return out;
}

float parseAngleDeg(const std::string& s) {
    char* end = nullptr;
    const float f = std::strtof(s.c_str(), &end);
    if (end == s.c_str()) return 0.0f;
    std::string u(end);
    if (const size_t a = u.find_first_not_of(" \t"); a != std::string::npos) u = u.substr(a);
    if (u.rfind("grad", 0) == 0) return f * 0.9f;
    if (u.rfind("rad", 0) == 0) return f * 57.29577951f;
    if (u.rfind("turn", 0) == 0) return f * 360.0f;
    return f;   // deg or unitless
}

float autoAngleDeg(const MarkerPt& m, int role) {
    gfx::Point dir{0, 0};
    if (role == 0) {
        dir = m.out.length() > 0 ? m.out : m.in;
    } else if (role == 2) {
        dir = m.in.length() > 0 ? m.in : m.out;
    } else if (m.in.length() == 0) {
        dir = m.out;
    } else if (m.out.length() == 0) {
        dir = m.in;
    } else {
        dir = unitVec(m.in + m.out);            // halfway between the two
        if (dir.length() == 0) dir = m.out;     // exact reversal: the way it leaves
    }
    return dir.length() == 0 ? 0.0f : std::atan2(dir.y, dir.x) * 57.29577951f;
}

}  // namespace bro::layout
