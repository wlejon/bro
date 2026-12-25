// Where a path's markers go and which way they face.

#include "layout/svg_common.h"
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
    // One vertex to a command, however many curves an arc is made of.
    std::vector<MarkerPt> out;
    gfx::Path path;
    std::vector<gfx::SvgCommand> commands;
    gfx::readSvgPath(d, path, &commands);

    size_t first = 0;      // the vertex the contour starts at
    bool moved = false;    // it was a move that started it
    gfx::Point start;

    // The contour's segments, vertex k - 1 to k, are all there. One of no length
    // goes the way the one before it ended, or else the way the next one starts.
    auto finish = [&](bool closed) {
        for (size_t k = first + 2; k < out.size(); ++k)
            if (out[k].in.length() == 0) out[k].in = out[k - 1].out = out[k - 1].in;
        for (size_t k = out.size(); k-- > first + 2;)
            if (out[k - 1].in.length() == 0) out[k - 1].in = out[k - 2].out = out[k - 1].out;
        // Closed, the start and the end are one corner.
        if (closed && moved && out.size() > first + 1) {
            out[first].in = out.back().in;
            out.back().out = out[first].out;
        }
    };

    size_t verb = 0, point = 0;
    for (const gfx::SvgCommand& c : commands) {
        if (c.op == 'M') {
            if (!out.empty()) finish(false);
            first = out.size();
            moved = true;
            start = c.at;
            out.push_back({c.at, {}, {}});
            if (c.verbs > verb) ++point;
            verb = c.verbs;
            continue;
        }
        if (out.empty()) break;
        const gfx::Point from = out.back().p;
        gfx::Point leave, arrive;
        if (c.op == 'Z') {
            leave = arrive = start - from;
            verb = c.verbs;
        } else {
            gfx::Point at = from;
            for (bool begun = false; verb < c.verbs; ++verb) {
                const gfx::Point* p = path.points().data() + point;
                gfx::Point l, a;
                switch (path.verbs()[verb]) {
                case gfx::Path::Verb::Line:
                    l = a = p[0] - at;
                    at = p[0];
                    point += 1;
                    break;
                case gfx::Path::Verb::Quad:
                    l = nonzeroDir(p[0] - at, p[1] - at, p[1] - at);
                    a = nonzeroDir(p[1] - p[0], p[1] - at, p[1] - at);
                    at = p[1];
                    point += 2;
                    break;
                case gfx::Path::Verb::Cubic:
                    l = nonzeroDir(p[0] - at, p[1] - at, p[2] - at);
                    a = nonzeroDir(p[2] - p[1], p[2] - p[0], p[2] - at);
                    at = p[2];
                    point += 3;
                    break;
                case gfx::Path::Verb::Move:    // going on from a close, no command of its own
                    point += 1;
                    continue;
                case gfx::Path::Verb::Close: continue;
                }
                if (!begun) leave = l;
                begun = true;
                arrive = a;
            }
        }
        out.back().out = unitVec(leave);
        out.push_back({c.at, unitVec(arrive), {}});
        if (c.op == 'Z') {
            finish(true);
            first = out.size() - 1;
            moved = false;
        }
    }
    if (!out.empty()) finish(false);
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

float autoAngleDeg(const MarkerPt& m) {
    gfx::Point dir = m.in.length() == 0 ? m.out : m.in;
    if (m.in.length() > 0 && m.out.length() > 0) {
        dir = unitVec(m.in + m.out);   // halfway between the two
        if (dir.length() == 0) dir = {-m.out.y, m.out.x};   // straight back: a quarter turn from both
    }
    return dir.length() == 0 ? 0.0f : std::atan2(dir.y, dir.x) * 57.29577951f;
}

float userStrokeWidth(const dom::Element* el, float diag, const gfx::Matrix& space) {
    const float width = svgcommon::styleLength(el, "stroke-width", diag, 1.0f);
    if (svgcommon::styleOr(el, "vector-effect", "none") != "non-scaling-stroke") return width;
    const float scale = space.meanScale();
    return scale > 0 ? width / scale : 0.0f;
}

}  // namespace bro::layout
