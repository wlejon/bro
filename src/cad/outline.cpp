// Flat faces as outlines, cuts, and the files a laser cutter takes.

#include "cad/files.h"

#include <cctype>
#include <charconv>

namespace bro::cad {

std::string numberOf(double v) {
    if (v == 0) return "0";
    char s[40];
    const auto r = std::to_chars(s, s + sizeof s, v);
    return std::string(s, r.ptr);
}

namespace {

std::string fixed(double v) {
    char s[64];
    const auto r = std::to_chars(s, s + sizeof s, v, std::chars_format::fixed, 6);
    return std::string(s, r.ptr);
}

}  // namespace

Profile outlineOf(const Body& b, int face, Frame& at) {
    if (face < 0 || static_cast<size_t>(face) >= b.faces.size()) fail("there is no face " + std::to_string(face));
    const Face& f = b.faces[static_cast<size_t>(face)];
    if (!f.s->flat()) fail(std::string("a ") + f.s->name() + " face has no outline; a flat one has");
    at = Frame::make(f.s->f.o, f.s->f.x, f.s->f.z * f.sense);
    const auto in = [&](V3 p) {
        const V3 l = at.local(p);
        return V2{l.x, l.y};
    };
    Profile p;
    for (const auto& loop : b.loops(face)) {
        Ring ring;
        for (const auto& [i, forward] : loop) {
            const Edge& e = b.edges[static_cast<size_t>(i)];
            const V2 a = in(e.at(forward ? 0 : 1)), z = in(e.at(forward ? 1 : 0));
            if (e.c.kind == CurveKind::Line) {
                ring.push_back(Seg::line(a, z));
            } else if (e.c.kind == CurveKind::Circle && std::abs(dot(e.c.f.z, at.z)) > 1 - 1e-9) {
                const bool ccw = (dot(e.c.f.z, at.z) > 0) == forward;
                Seg s = Seg::arc(a, z, in(e.c.f.o), ccw);
                s.sweep = (e.t1 - e.t0) * (ccw ? 1 : -1);
                ring.push_back(s);
            } else if (e.c.kind == CurveKind::Broken) {
                for (size_t k = 0; k + 1 < e.c.pts.size(); ++k) {
                    const size_t n = e.c.pts.size() - 1;
                    ring.push_back(Seg::line(in(e.c.pts[forward ? k : n - k]), in(e.c.pts[forward ? k + 1 : n - k - 1])));
                }
            } else {
                const int n = std::max(16, 2 * static_cast<int>(e.verts.size()));
                std::vector<V2> pts;
                for (int k = 0; k <= n; ++k) pts.push_back(in(e.at(static_cast<double>(forward ? k : n - k) / n)));
                ring.push_back(Seg::spline(pts));
            }
        }
        // Ends that are one corner are one number.
        for (size_t i = 0; i < ring.size() && ring.size() > 1; ++i) ring[i].b = ring[(i + 1) % ring.size()].a;
        p.rings.push_back(std::move(ring));
    }
    p.tidy();
    return p;
}

Cutting cutBy(const Body& b, V3 o, V3 normal) {
    Cutting c;
    const Bounds box = b.box();
    const V3 mid = (box.lo + box.hi) * 0.5, n = norm(normal);
    if (len(n) < 0.5) fail("the cut has no direction");
    const double size = 2 * b.scale() + 1, d = dot(o - mid, n);
    double far = -kInf, back = kInf;
    for (const auto& t : b.tri)
        for (const uint32_t v : t) far = std::max(far, dot(b.p[v] - o, n)), back = std::min(back, dot(b.p[v] - o, n));
    if (back >= -kTol) return c;
    if (far <= kTol) {
        c.rest = b;
    } else {
        Frame f = Frame::axis(mid + n * d, n);
        Profile p;
        p.rings.push_back({Seg::line({-size, -size}, {size, -size}), Seg::line({size, -size}, {size, size}), Seg::line({size, size}, {-size, size}), Seg::line({-size, size}, {-size, -size})});
        Body slab = extrude(std::move(p), f, 0, size + std::abs(d));
        slab.tag("cut");
        c.rest = combine(b, slab, Op::Subtract);
    }
    const Surface plane = Surface::plane(o, n);
    for (size_t i = 0; i < c.rest.faces.size(); ++i)
        if (same(*c.rest.faces[i].s, plane) * c.rest.faces[i].sense == 1) c.faces.push_back(static_cast<int>(i));
    return c;
}

namespace {

std::vector<V2> pointsOf(const Seg& g, double chord) {
    if (g.kind == Seg::Line) return {g.a, g.b};
    std::vector<V2> r{g.a};
    // Halved until each piece keeps to the curve.
    const auto go = [&](auto&& self, double t0, V2 a, double t1, V2 b, int deep) -> void {
        const double tm = (t0 + t1) / 2;
        const V2 m = g.at(tm);
        if (deep < 3 || (deep < 14 && len(m - (a + b) * 0.5) > chord)) {
            self(self, t0, a, tm, m, deep + 1);
            self(self, tm, m, t1, b, deep + 1);
        } else {
            r.push_back(b);
        }
    };
    go(go, 0, g.a, 1, g.b, 0);
    return r;
}

double degrees(double a) { return turnFrom(a, 0) * 180 / kPi; }

}  // namespace

std::string writeDxf(const std::vector<Sheet>& sheets, double chord) {
    std::string s;
    const auto put = [&](int code, const std::string& v) { s += std::to_string(code) + "\n" + v + "\n"; };
    const auto layerOf = [](const Sheet& h) {
        std::string n;
        for (const char c : h.layer.empty() ? std::string("0") : h.layer) n += std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' ? c : '_';
        return n;
    };
    put(0, "SECTION"), put(2, "HEADER"), put(9, "$ACADVER"), put(1, "AC1009"), put(9, "$INSUNITS"), put(70, "4"), put(0, "ENDSEC");
    put(0, "SECTION"), put(2, "TABLES"), put(0, "TABLE"), put(2, "LAYER"), put(70, std::to_string(sheets.size()));
    for (size_t i = 0; i < sheets.size(); ++i) put(0, "LAYER"), put(2, layerOf(sheets[i])), put(70, "0"), put(62, std::to_string(i % 6 + 1)), put(6, "CONTINUOUS");
    put(0, "ENDTAB"), put(0, "ENDSEC"), put(0, "SECTION"), put(2, "ENTITIES");
    for (const Sheet& h : sheets) {
        const std::string layer = layerOf(h);
        const auto point = [&](int code, V2 p) { put(code, fixed(p.x)), put(code + 10, fixed(p.y)), put(code + 20, "0.0"); };
        for (const Ring& r : h.outline.rings)
            for (const Seg& g : r) {
                if (g.kind == Seg::Line) {
                    put(0, "LINE"), put(8, layer), point(10, g.a), point(11, g.b);
                } else if (g.kind == Seg::Arc) {
                    const bool whole = std::abs(g.sweep) > kTau - 1e-9;
                    put(0, whole ? "CIRCLE" : "ARC"), put(8, layer), point(10, g.c), put(40, fixed(g.radius()));
                    if (whole) continue;
                    const V2 a = (g.sweep > 0 ? g.a : g.b) - g.c, z = (g.sweep > 0 ? g.b : g.a) - g.c;
                    put(50, fixed(degrees(std::atan2(a.y, a.x)))), put(51, fixed(degrees(std::atan2(z.y, z.x))));
                } else {
                    put(0, "POLYLINE"), put(8, layer), put(66, "1"), put(70, "0"), point(10, {});
                    for (const V2& p : pointsOf(g, chord)) put(0, "VERTEX"), put(8, layer), point(10, p);
                    put(0, "SEQEND"), put(8, layer);
                }
            }
    }
    put(0, "ENDSEC"), put(0, "EOF");
    return s;
}

std::string svgPath(const Profile& p, double chord) {
    std::string s;
    const auto n = [](double v) {
        const double r = std::round(v * 1e5) / 1e5;
        return numberOf(r);
    };
    const auto to = [&](V2 q) { return n(q.x) + " " + n(-q.y); };
    for (const Ring& r : p.rings) {
        s += (s.empty() ? "M" : " M") + to(r[0].a);
        for (const Seg& g : r) {
            if (g.kind == Seg::Line) {
                s += " L" + to(g.b);
            } else if (g.kind == Seg::Arc) {
                const std::string rad = n(g.radius()), way = g.sweep > 0 ? " 0 " : " 1 ";
                const auto arc = [&](double sweep, V2 q) { s += " A" + rad + " " + rad + " 0 " + (std::abs(sweep) > kPi + 1e-9 ? "1" : "0") + way + to(q); };
                if (std::abs(g.sweep) > kTau - 1e-6) arc(g.sweep / 2, g.at(0.5)), arc(g.sweep / 2, g.b);
                else arc(g.sweep, g.b);
            } else {
                const auto pts = pointsOf(g, chord);
                for (size_t i = 1; i < pts.size(); ++i) s += " L" + to(pts[i]);
            }
        }
        s += " Z";
    }
    return s;
}

}  // namespace bro::cad
