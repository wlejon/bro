// Solids swept along paths and lofted through sections, and the helix of a thread.

#include "cad/build_parts.h"

namespace bro::cad {

V3 Leg::startDir() const { return arc ? norm(cross(axis * (angle < 0 ? -1.0 : 1.0), a - o)) : norm(b - a); }
V3 Leg::endDir() const { return arc ? turned(startDir(), axis, angle) : norm(b - a); }
Leg Leg::line(V3 a, V3 b) {
    Leg l;
    l.a = a;
    l.b = b;
    return l;
}
Leg Leg::turn(V3 a, V3 o, V3 axis, double angle) {
    Leg l;
    l.arc = true;
    l.a = a;
    l.axis = norm(axis);
    l.o = o + l.axis * dot(a - o, l.axis);
    l.angle = angle;
    l.b = std::abs(angle) > kTau - 1e-9 ? a : turnedAbout(a, l.o, l.axis, angle);
    return l;
}

namespace {

// Carries a frame that is held by the path from one direction to another.
Frame swung(const Frame& f, V3 about, V3 from, V3 to) {
    const V3 k = cross(from, to);
    const double s = len(k), c = dot(from, to);
    if (s < 1e-12) return f;
    const V3 axis = k * (1 / s);
    const double a = std::atan2(s, c);
    Frame r;
    r.o = turnedAbout(f.o, about, axis, a);
    r.x = turned(f.x, axis, a);
    r.y = turned(f.y, axis, a);
    r.z = to;
    return r;
}

V3 slid(V3 p, V3 along, V3 through, V3 normal) {
    const double k = dot(along, normal);
    if (std::abs(k) < 1e-3) fail("sweep: the path turns back on itself");
    return p + along * (dot(through - p, normal) / k);
}

}  // namespace

Body sweep(Profile p, const Frame& start, const std::vector<Leg>& path, const V3* startPlane, const V3* endPlane) {
    if (path.empty()) fail("sweep: the path is empty");
    p.tidy();
    if (std::abs(dot(start.z, path[0].startDir())) < 1 - 1e-9) fail("sweep: the outline is not square to the path at its start");
    if (dot(start.z, path[0].startDir()) < 0) fail("sweep: the outline faces against the path; turn its plane about");
    for (size_t i = 0; i + 1 < path.size(); ++i)
        if (len(path[i].b - path[i + 1].a) > 1e-5) fail("sweep: the path has a gap");
    const bool closed = len(path.back().b - path[0].a) < 1e-5 && (path.size() > 1 || path[0].arc);
    const auto cornerPlane = [&](const Leg& in, const Leg& out, V3& normal) {
        const V3 d0 = in.endDir(), d1 = out.startDir();
        if (dot(d0, d1) > 1 - 1e-10) return false;
        if (in.arc || out.arc) fail("sweep: the path has a corner at an arc, which has no mitre");
        normal = norm(d0 + d1);
        return true;
    };

    Maker m;
    std::vector<Seg> segs;
    std::vector<Dot> dots;
    std::vector<size_t> ringFrom{0};
    for (const Ring& r : p.rings) {
        for (Dot d : dotsOf(r, nullptr)) {
            d.seg += segs.size();
            dots.push_back(d);
        }
        segs.insert(segs.end(), r.begin(), r.end());
        ringFrom.push_back(dots.size());
    }
    Frame f = start;
    std::vector<V3> at;
    for (const Dot& d : dots) at.push_back(f.at(d.p.x, d.p.y));
    V3 n;
    if (closed ? cornerPlane(path.back(), path[0], n) : startPlane != nullptr) {
        if (!closed) n = norm(*startPlane);
        for (V3& q : at) q = slid(q, path[0].startDir(), path[0].a, n);
    }
    std::vector<uint32_t> now;
    for (const V3& q : at) now.push_back(m.vert(q));
    const std::vector<uint32_t> first = now;
    const std::vector<V3> firstAt = at;

    const auto join = [&](const std::vector<uint32_t>& next, const std::vector<uint32_t>& side) {
        for (size_t r = 0; r + 1 < ringFrom.size(); ++r)
            for (size_t i = ringFrom[r]; i < ringFrom[r + 1]; ++i) {
                const size_t j = i + 1 == ringFrom[r + 1] ? ringFrom[r] : i + 1;
                m.quad(now[i], now[j], next[j], next[i], side[dots[i].seg]);
            }
        now = next;
    };
    const auto endRing = [&](const std::vector<V3>& pts, bool last) {
        std::vector<uint32_t> next;
        if (last && closed) {
            for (size_t i = 0; i < pts.size(); ++i)
                if (len(pts[i] - firstAt[i]) > 1e-5) fail("sweep: the outline comes back turned or shifted at the end of a closed path; only flat closed paths hold it");
            return first;
        }
        for (size_t i = 0; i < pts.size(); ++i) next.push_back(len(pts[i] - at[i]) < 1e-9 ? now[i] : m.vert(pts[i]));
        return next;
    };

    for (size_t l = 0; l < path.size(); ++l) {
        const Leg& leg = path[l];
        const bool lastLeg = l + 1 == path.size();
        std::vector<uint32_t> side;
        if (!leg.arc) {
            const V3 dir = leg.startDir();
            const double length = len(leg.b - leg.a);
            // A spline side reaches past both mitres.
            const double past = 4 * length + 1;
            for (const Seg& g : segs) {
                Side s = straightSide(g, f, g.kind == Seg::Spline ? -past : 0, length + 2 * past);
                side.push_back(m.face(std::move(s.s), s.sense, sideTag(g)));
            }
            bool cut = false;
            if (!lastLeg) cut = cornerPlane(leg, path[l + 1], n);
            else if (closed) cut = cornerPlane(leg, path[0], n);
            else if (endPlane) n = norm(*endPlane), cut = true;
            std::vector<V3> to;
            for (size_t i = 0; i < at.size(); ++i) {
                const V3 q = slid(at[i], dir, leg.b, cut ? n : dir);
                if (dot(q - at[i], dir) < -1e-9) fail("sweep: a leg of the path is shorter than its mitres take");
                to.push_back(q);
            }
            join(endRing(to, lastLeg), side);
            at = to;
            f.o += dir * length;
        } else {
            const double way = leg.angle < 0 ? -1 : 1;
            Frame ax;
            ax.o = leg.o;
            ax.z = leg.axis * way;
            ax.x = norm(leg.a - leg.o);
            ax.y = cross(ax.z, ax.x);
            const double sweepBy = std::abs(leg.angle), phase = phaseOf(ax.x, ax.z);
            // The outline as distance from the leg's axis and place along it: seen
            // from the other side, so solid is to the right.
            const V3 fo = ax.local(f.o);
            const auto part = [&](V3 d) { return V2{dot(d, ax.x), dot(d, ax.z)}; };
            for (const Seg& g : segs) {
                Side s = turnedSide(g.moved({fo.x, fo.z}, part(f.x), part(f.y)), ax, 0, sweepBy);
                side.push_back(m.face(std::move(s.s), -s.sense, sideTag(g)));
            }
            for (const V3& q : at)
                if (ax.local(q).x < -1e-7) fail("sweep: the path turns tighter than the outline reaches");
            const auto turnsAt = stations(0, sweepBy, phase);
            const std::vector<V3> base = at;
            for (size_t k = 1; k < turnsAt.size(); ++k) {
                std::vector<V3> to;
                for (const V3& q : base) {
                    const V3 q2 = ax.local(q).x < 1e-7 ? ax.o + ax.z * dot(q - ax.o, ax.z) : turnedAbout(q, ax.o, ax.z, turnsAt[k]);
                    to.push_back(q2);
                }
                join(endRing(to, lastLeg && k + 1 == turnsAt.size()), side);
                at = to;
            }
            const double a = sweepBy;
            f.o = turnedAbout(f.o, ax.o, ax.z, a);
            f.x = turned(f.x, ax.z, a);
            f.y = turned(f.y, ax.z, a);
            f.z = turned(f.z, ax.z, a);
        }
        if (!lastLeg) f = swung(f, leg.b, leg.endDir(), path[l + 1].startDir());
    }
    if (!closed) {
        const auto cap = [&](const std::vector<uint32_t>& ring, V3 through, V3 way, const V3* plane, const char* tag) {
            V3 out = plane ? norm(*plane) : way;
            if (dot(out, way) < 0) out = -out;
            std::vector<std::vector<uint32_t>> rings;
            for (size_t r = 0; r + 1 < ringFrom.size(); ++r)
                rings.emplace_back(ring.begin() + static_cast<std::ptrdiff_t>(ringFrom[r]), ring.begin() + static_cast<std::ptrdiff_t>(ringFrom[r + 1]));
            m.flat(rings, out, m.face(Surface::plane(through, out), 1, tag));
        };
        cap(first, path[0].a, -path[0].startDir(), startPlane, ":start");
        cap(now, path.back().b, path.back().endDir(), path.back().arc ? nullptr : endPlane, ":end");
    }
    return m.done("sweep");
}

// ---- lofted --------------------------------------------------------------------------

Body loft(std::vector<Section> sec, bool ruled) {
    if (sec.size() < 2) fail("loft: two sections or more are needed");
    if (dot(sec[1].at.o - sec[0].at.o, sec[0].at.z) < 0) std::reverse(sec.begin(), sec.end());
    const size_t pieces = sec[0].ring.size(), count = sec.size();
    for (Section& s : sec) {
        if (s.ring.size() != pieces)
            fail("loft: the sections have different numbers of pieces (" + std::to_string(pieces) + " and " + std::to_string(s.ring.size()) + "); split the longer pieces");
        Profile p;
        p.rings.push_back(s.ring);
        p.tidy();
        s.ring = p.rings[0];
    }
    const bool smooth = count > 2 && !ruled;
    const int spans = static_cast<int>(count) - 1;
    std::vector<double> vs{0};
    for (size_t j = 1; j < count; ++j) {
        double d = 0;
        for (size_t i = 0; i < pieces; ++i) {
            const V2 a = sec[j - 1].ring[i].a, b = sec[j].ring[i].a;
            d += len(sec[j].at.at(b.x, b.y) - sec[j - 1].at.at(a.x, a.y));
        }
        if (!(d > 1e-6)) fail("loft: two sections are in one place");
        vs.push_back(vs.back() + d / static_cast<double>(pieces));
    }
    Maker m;
    struct Piece {
        std::vector<V3> grid;  // rows round the outline, columns across the sections
        size_t rows = 0;
        std::vector<uint32_t> face;  // one for all, or one for each span
        SurfacePtr all;
    };
    std::vector<Piece> piece(pieces);
    bool bent = smooth;
    for (size_t i = 0; i < pieces; ++i) {
        Piece& q = piece[i];
        int n = 1;
        for (const Section& s : sec) {
            const Seg& g = s.ring[i];
            if (g.kind == Seg::Arc) n = std::max(n, static_cast<int>(std::ceil(std::abs(g.sweep) / kStep - 1e-6)));
            if (g.kind == Seg::Spline) n = std::max(n, 8 * std::max(1, static_cast<int>(g.n->points.size()) - g.n->degree));
        }
        q.rows = static_cast<size_t>(n) + 1;
        std::vector<double> us;
        for (size_t r = 0; r < q.rows; ++r) {
            us.push_back(static_cast<double>(r) / n);
            for (const Section& s : sec) {
                const V2 t = r + 1 == q.rows ? s.ring[(i + 1) % pieces].a : s.ring[i].at(us.back());
                q.grid.push_back(s.at.at(t.x, t.y));
            }
        }
        if (smooth) {
            Surface s = Surface::nurbs(NurbsSurface::through(q.grid, q.rows, count, us, vs));
            q.face.push_back(m.face(std::move(s), 1, sideTag(sec[0].ring[i])));
            q.all = m.b.faces.back().s;
            continue;
        }
        for (int j = 0; j < spans; ++j) {
            const Section &a = sec[static_cast<size_t>(j)], &b = sec[static_cast<size_t>(j) + 1];
            const Seg &g = a.ring[i], &h = b.ring[i];
            const auto cell = [&](size_t r, int c) { return q.grid[r * count + static_cast<size_t>(j + c)]; };
            Surface s;
            int sense = 1;
            bool made = false;
            if (n == 1) {
                const V3 nn = cross(cell(1, 0) - cell(0, 0), cell(0, 1) - cell(0, 0)), n2 = cross(cell(1, 1) - cell(0, 1), cell(1, 1) - cell(1, 0));
                const V3 out = norm(len(nn) > len(n2) ? nn : n2);
                if (std::abs(dot(cell(1, 1) - cell(0, 0), out)) < 1e-9 && std::abs(dot(cell(1, 0) - cell(0, 0), out)) < 1e-9 && std::abs(dot(cell(0, 1) - cell(0, 0), out)) < 1e-9)
                    s = Surface::plane(cell(0, 0), out), made = true;
            } else if (g.kind == Seg::Arc && h.kind == Seg::Arc && dot(a.at.z, b.at.z) > 1 - 1e-12 && std::abs(g.sweep - h.sweep) < 1e-9) {
                const V3 c0 = a.at.at(g.c.x, g.c.y), c1 = b.at.at(h.c.x, h.c.y), up = c1 - c0;
                const V3 r0 = norm(cell(0, 0) - c0), r1 = norm(cell(0, 1) - c1);
                if (len(cross(up, a.at.z)) < 1e-9 && len(r0 - r1) < 1e-9) {
                    sense = g.sweep > 0 ? 1 : -1;
                    const double tall = dot(up, a.at.z), dr = h.radius() - g.radius();
                    s = std::abs(dr) < 1e-9 ? Surface::cylinder(c0, a.at.z, g.radius()) : Surface::cone(c0, a.at.z, g.radius(), std::atan(dr / tall));
                    made = true;
                }
            }
            if (!made) {
                bent = true;
                std::vector<V3> two;
                for (size_t r = 0; r < q.rows; ++r) two.push_back(cell(r, 0)), two.push_back(cell(r, 1));
                s = Surface::nurbs(NurbsSurface::through(two, q.rows, 2, us, {0, 1}));
            }
            q.face.push_back(m.face(std::move(s), sense, sideTag(g)));
        }
    }
    // Facets between two sections; where many stand close together, as few as their turn asks for.
    double swing = 0;
    for (size_t j = 1; j < count; ++j) swing = std::max(swing, std::acos(std::clamp(dot(sec[j - 1].at.z, sec[j].at.z), -1.0, 1.0)));
    const int steps = !bent ? 1 : std::clamp(std::max(static_cast<int>(std::ceil(swing / kStep - 1e-6)), (32 + spans - 1) / spans), 1, 8);
    std::vector<uint32_t> before, first;
    std::vector<size_t> owner;
    for (size_t i = 0; i < pieces; ++i) owner.insert(owner.end(), piece[i].rows - 1, i);
    for (int k = 0; k <= spans * steps; ++k) {
        const int j = std::min(k / steps, spans - 1);
        const double t = static_cast<double>(k - j * steps) / steps, v = vs[static_cast<size_t>(j)] + (vs[static_cast<size_t>(j) + 1] - vs[static_cast<size_t>(j)]) * t;
        std::vector<uint32_t> now;
        for (const Piece& q : piece)
            for (size_t r = 0; r + 1 < q.rows; ++r) {
                const V3 a = q.grid[r * count + static_cast<size_t>(j)], b = q.grid[r * count + static_cast<size_t>(j) + 1];
                now.push_back(m.vert(t == 0 ? a : t == 1 ? b : q.all ? q.all->n->at(static_cast<double>(r) / static_cast<double>(q.rows - 1), v) : lerp(a, b, t)));
            }
        if (k == 0) first = now;
        else
            for (size_t i = 0; i < now.size(); ++i) {
                const size_t n = (i + 1) % now.size();
                const Piece& q = piece[owner[i]];
                const int span = (k - 1) / steps;
                m.quad(before[i], before[n], now[n], now[i], q.face[q.all ? 0 : static_cast<size_t>(span)]);
            }
        before = now;
    }
    m.flat({first}, -sec[0].at.z, m.face(Surface::plane(sec[0].at.o, -sec[0].at.z), 1, ":start"));
    m.flat({before}, sec.back().at.z, m.face(Surface::plane(sec.back().at.o, sec.back().at.z), 1, ":end"));
    return m.done("loft");
}

Body sweepSpline(Profile p, const Frame& at, const std::vector<V3>& through) {
    const NurbsCurve c = NurbsCurve::through(through);
    p.tidy();
    if (p.rings.size() != 1) fail("sweep: along a spline the outline is one ring; subtract a second sweep for a hollow");
    // Two sections or more between points, and one for every ten degrees that it turns there.
    double most = 0;
    const size_t legs = through.size() - 1;
    for (size_t i = 0; i < legs; ++i) {
        double bend = 0;
        V3 before;
        for (size_t k = 0; k <= 8; ++k) {
            V3 e;
            c.at(c.from() + (c.to() - c.from()) * (static_cast<double>(i) + static_cast<double>(k) / 8) / static_cast<double>(legs), &e);
            e = norm(e);
            if (k) bend +=std::acos(std::clamp(dot(before, e), -1.0, 1.0));
            before = e;
        }
        most = std::max(most, bend);
    }
    const size_t n = std::max<size_t>(6, legs * std::clamp<size_t>(static_cast<size_t>(std::ceil(most / (kPi / 18) - 0.05)), 2, 12));
    std::vector<Section> s;
    Frame f = at;
    V3 d;
    V3 o = c.at(c.from(), &d);
    d = norm(d);
    if (dot(at.z, d) < 1 - 1e-6) f = swung(f, o, f.z, d);
    for (size_t i = 0; i <= n; ++i) {
        if (i) {
            V3 e;
            const V3 q = c.at(c.from() + (c.to() - c.from()) * static_cast<double>(i) / static_cast<double>(n), &e);
            f.o += q - o;
            o = q;
            f = swung(f, o, f.z, norm(e));
        }
        s.push_back({p.rings[0], f});
    }
    return loft(std::move(s), false);
}

// ---- threads -------------------------------------------------------------------------

Body threadCut(const Frame& given, const Cut& c) {
    if (!(c.pitch > 0) || !(c.length > 0)) fail("a thread needs a pitch and a length");
    const Frame at = Frame::axis(given.o, given.z);
    const double deep = std::abs(c.crest - c.root), out = c.crest > c.root ? 1 : -1;
    const double wide = c.pitch - c.crestFlat, slope = (wide - c.rootFlat) / deep;
    const double more = std::min(0.05 * c.pitch, 0.4 * (c.pitch - wide) / slope);
    const double open = c.crest + out * more, w0 = c.rootFlat / 2, w1 = wide / 2 + slope * more / 2;
    if (!(deep > 0) || !(slope > 0) || !(std::min(open, c.root) > 0)) fail("the thread is deeper than the part is round");
    // The groove, solid to its left: up its outer side and down its inner one.
    std::array<V2, 4> q = out > 0 ? std::array<V2, 4>{V2{open, -w1}, V2{open, w1}, V2{c.root, w0}, V2{c.root, -w0}}
                                  : std::array<V2, 4>{V2{c.root, -w0}, V2{c.root, w0}, V2{open, w1}, V2{open, -w1}};
    const double lo = c.openStart ? -c.pitch : w1, hi = c.length + (c.openEnd ? c.pitch : -w1);
    if (!(hi > lo)) fail("the thread is shorter than one of its turns is wide");
    const double rise = c.left ? -c.pitch : c.pitch, z0 = c.left ? hi : lo, turns = (hi - lo) / c.pitch;
    if (turns > 400) fail("the thread has more than 400 turns");
    const auto angle = stations(0, turns * kTau);
    Maker m;
    std::array<uint32_t, 4> side{};
    for (size_t i = 0; i < 4; ++i) {
        const V2 a = q[i], b = q[(i + 1) % 4], d = b - a;
        if (std::abs(d.x) < 1e-12) {
            side[i] = m.face(Surface::cylinder(at.o, at.z, a.x), d.y > 0 ? 1 : -1, ":root");
            continue;
        }
        Frame f = at;
        f.o = at.at(0, 0, z0 + a.y);
        side[i] = m.face(Surface::helix(f, a.x, std::atan2(d.y, d.x), rise), 1, ":flank");
    }
    std::array<std::vector<uint32_t>, 4> ring;
    for (size_t i = 0; i < 4; ++i)
        for (const double t : angle) ring[i].push_back(m.vert(at.at(q[i].x * std::cos(t), q[i].x * std::sin(t), z0 + q[i].y + rise * t / kTau)));
    for (size_t i = 0; i < 4; ++i) {
        const auto &a = ring[i], &b = ring[(i + 1) % 4];
        for (size_t k = 0; k + 1 < angle.size(); ++k) m.quad(a[k], a[k + 1], b[k + 1], b[k], side[i]);
    }
    std::vector<uint32_t> first, last;
    for (const auto& r : ring) first.push_back(r.front()), last.push_back(r.back());
    const V3 n1 = turned(at.y, at.z, angle.back());
    m.flat({first}, -at.y, m.face(Surface::plane(at.o, -at.y), 1, ":end"));
    m.flat({last}, n1, m.face(Surface::plane(at.o, n1), 1, ":end"));
    return m.done("thread");
}

}  // namespace bro::cad
