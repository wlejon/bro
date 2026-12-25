#pragma once

// Lines and rings cut to a box.

#include "geo/features.h"

namespace bro::geo {

/// `out(run)` for each piece of the line within the box.
template <class Out>
void clipLine(std::span<const Pt> line, const Box& b, Out&& out) {
    std::vector<Pt> run;
    const auto flush = [&] {
        if (run.size() > 1) out(run);
        run.clear();
    };
    for (size_t i = 1; i < line.size(); ++i) {
        const Pt p = line[i - 1], q = line[i];
        const double dx = q.x - p.x, dy = q.y - p.y;
        double from = 0, to = 1;
        const auto side = [&](double d, double room) {
            if (d == 0) return room >= 0;
            const double t = room / d;
            if (d < 0) from = t > from ? t : from;
            else to = t < to ? t : to;
            return from <= to;
        };
        if (!(side(-dx, p.x - b.x0) && side(dx, b.x1 - p.x) && side(-dy, p.y - b.y0) && side(dy, b.y1 - p.y))) {
            flush();
            continue;
        }
        if (from > 0) flush();
        if (run.empty()) run.push_back(from > 0 ? Pt{p.x + from * dx, p.y + from * dy} : p);
        run.push_back(to < 1 ? Pt{p.x + to * dx, p.y + to * dy} : q);
        if (to < 1) flush();
    }
    flush();
}

/// The ring within the box, with pieces of the box's edge where it left it.
inline void clipRing(std::vector<Pt>& ring, const Box& b) {
    std::vector<Pt> out;
    for (int edge = 0; edge < 4 && !ring.empty(); ++edge) {
        const double at = edge == 0 ? b.x0 : edge == 1 ? b.x1 : edge == 2 ? b.y0 : b.y1;
        const auto depth = [&](Pt p) {
            const double v = edge < 2 ? p.x : p.y;
            return edge % 2 ? at - v : v - at;
        };
        out.clear();
        Pt p = ring.back();
        double dp = depth(p);
        for (const Pt q : ring) {
            const double dq = depth(q);
            if ((dp >= 0) != (dq >= 0)) {
                const double t = dp / (dp - dq);
                Pt m{p.x + t * (q.x - p.x), p.y + t * (q.y - p.y)};
                (edge < 2 ? m.x : m.y) = at;
                out.push_back(m);
            }
            if (dq >= 0) out.push_back(q);
            p = q;
            dp = dq;
        }
        ring.swap(out);
    }
}

}  // namespace bro::geo
