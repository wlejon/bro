// A folded sheet, made at once: its flat parts and its bends share their vertices, so
// that it closes at any angle, with nothing to unite.

#include "cad/build_parts.h"

#include <map>

namespace bro::cad {

namespace {

bool joins(const Seg& g) { return !g.name.empty() && g.name[0] == '|'; }

// A place of the sheet's outline, on its lower and on its upper side.
struct Ends {
    uint32_t lo = 0, hi = 0;
};

// Where a place of a strip laid flat is, `z` along the bend and `s` into it, `w` above
// the lower side.
class Round {
public:
    Round(const FoldBend& b, double t) : b_(b), t_(t), up_(b.angle > 0), a_(std::abs(b.angle)) {}
    double turn(double s) const { return s / b_.length * a_; }
    double radius(double w) const { return up_ ? b_.r + t_ - w : b_.r + w; }
    V3 middle() const { return b_.at.at(0, 0, up_ ? b_.r + t_ : -b_.r); }
    V3 at(double z, double s, double w) const {
        const double a = turn(s), h = std::sin(a / 2), q = radius(w);
        return b_.at.at(z, q * std::sin(a), w + (up_ ? 2 : -2) * q * h * h);
    }
    // Onward round the bend.
    V3 onward(double s) const {
        const double a = turn(s);
        return b_.at.dir(0, std::cos(a), up_ ? std::sin(a) : -std::sin(a));
    }
    // Where the facets of its cylinders are, on the flat strip.
    std::vector<double> facets() const {
        const V3 from = up_ ? -b_.at.z : b_.at.z, about = up_ ? b_.at.x : -b_.at.x;
        std::vector<double> r;
        for (const double t : stations(0, a_, phaseOf(from, about))) r.push_back(t / a_ * b_.length);
        r.front() = 0;
        r.back() = b_.length;
        return r;
    }

private:
    const FoldBend& b_;
    double t_;
    bool up_;
    double a_;
};

// The wall of the strip that a piece of its outline makes.
Surface wallOf(const Seg& g, const Round& to, double t, double r) {
    const V2 d = g.b - g.a;
    if (g.kind == Seg::Line && std::abs(d.y) < 1e-7) {
        const V3 on = to.onward(g.a.y);
        return Surface::plane(to.at(g.a.x, g.a.y, 0), d.x > 0 ? -on : on);
    }
    if (g.kind == Seg::Line && std::abs(d.x) < 1e-7) {
        const V3 z = to.at(1, 0, 0) - to.at(0, 0, 0);
        return Surface::plane(to.at(g.a.x, g.a.y, 0), d.y > 0 ? z : -z);
    }
    // Straight through the sheet, and as the outline goes along it: through rows of two,
    // which reach a little past both sides.
    double most = std::abs(to.turn(g.b.y) - to.turn(g.a.y));
    if (g.kind == Seg::Arc) most = std::max(most, std::abs(g.sweep));
    int n = std::max(4, static_cast<int>(std::ceil(2 * most / kStep)));
    if (g.kind == Seg::Spline) n = std::max(n, 16 * std::max(1, static_cast<int>(g.n->points.size()) - g.n->degree));
    const double past = std::min(0.1 * t, r / 2);
    std::vector<V3> grid;
    std::vector<double> us;
    for (int i = 0; i <= n; ++i) {
        us.push_back(static_cast<double>(i) / n);
        const V2 p = g.at(us.back());
        grid.push_back(to.at(p.x, p.y, -past));
        grid.push_back(to.at(p.x, p.y, t + past));
    }
    return Surface::nurbs(NurbsSurface::through(grid, us.size(), 2, us, {0, 1}));
}

// The points of a strip's ring: along each piece, and wherever it crosses a facet's border.
std::vector<Dot> dotsAcross(const Ring& ring, const std::vector<double>& facets) {
    std::vector<Dot> out;
    const auto put = [&](V2 p, size_t seg) {
        for (const double s : facets)
            if (std::abs(p.y - s) < 2.5e-6) p.y = s;
        out.push_back({p, seg});
    };
    for (size_t k = 0; k < ring.size(); ++k) {
        const Seg& g = ring[k];
        const int n = g.kind == Seg::Line  ? 1
                      : g.kind == Seg::Arc ? std::max(1, static_cast<int>(std::ceil(std::abs(g.sweep) / kStep - 1e-6)))
                                           : 8 * std::max(1, static_cast<int>(g.n->points.size()) - g.n->degree);
        for (int i = 0; i < n; ++i) {
            const double t0 = static_cast<double>(i) / n, t1 = static_cast<double>(i + 1) / n;
            const V2 a = g.at(t0), b = g.at(t1);
            put(a, k);
            std::vector<double> between;
            for (const double s : facets)
                if (s > std::min(a.y, b.y) + 2e-6 && s < std::max(a.y, b.y) - 2e-6) between.push_back(s);
            if (a.y > b.y) std::reverse(between.begin(), between.end());
            for (const double s : between) {
                double lo = t0, hi = t1;
                for (int j = 0; j < 60; ++j) {
                    const double mid = (lo + hi) / 2;
                    ((g.at(mid).y < s) == (a.y < s) ? lo : hi) = mid;
                }
                out.push_back({{g.at((lo + hi) / 2).x, s}, k});
            }
        }
    }
    return out;
}

struct Spot {
    V2 p;
    size_t next = 0;
};

// Triangles over what lies between two borders of facets, `low` and `high`.
void fillBand(const std::vector<Spot>& all, double low, double high, std::vector<std::array<uint32_t, 3>>& out) {
    std::multimap<size_t, size_t> go;
    for (size_t i = 0; i < all.size(); ++i) {
        const double a = all[i].p.y, b = all[all[i].next].p.y;
        if (std::min(a, b) >= low && std::max(a, b) <= high && !(a == b && (a == low || a == high))) go.emplace(i, all[i].next);
    }
    // Along a border, where the sheet goes on into the band from it.
    const auto border = [&](double s, bool above) {
        std::vector<size_t> on, cross;
        const auto by = [&](size_t i, size_t j) { return all[i].p.x < all[j].p.x; };
        for (size_t i = 0; i < all.size(); ++i) {
            if (all[i].p.y == s) on.push_back(i);
            const size_t j = all[i].next;
            const double a = all[i].p.y, b = all[j].p.y;
            if (above ? (a <= s) != (b <= s) : (a < s) != (b < s)) cross.push_back(a == s ? i : j);
        }
        std::sort(on.begin(), on.end(), by);
        std::sort(cross.begin(), cross.end(), by);
        for (size_t c = 0; c + 1 < cross.size(); c += 2) {
            size_t last = cross[c];
            for (const size_t i : on) {
                if (!(all[i].p.x > all[last].p.x) || all[i].p.x > all[cross[c + 1]].p.x) continue;
                above ? go.emplace(last, i) : go.emplace(i, last);
                last = i;
            }
        }
    };
    border(low, true);
    border(high, false);
    std::vector<std::vector<V2>> rings;
    std::vector<uint32_t> ids;
    while (!go.empty()) {
        const size_t start = go.begin()->first;
        std::vector<V2> ring;
        size_t at = start;
        do {
            const auto it = go.find(at);
            if (it == go.end()) fail("foldSheet: the outline of a bend crosses itself");
            ring.push_back(all[at].p);
            ids.push_back(static_cast<uint32_t>(at));
            at = it->second;
            go.erase(it);
        } while (at != start);
        rings.push_back(std::move(ring));
    }
    if (rings.empty()) return;
    for (const auto& t : triangulate(rings)) out.push_back({ids[t[0]], ids[t[1]], ids[t[2]]});
}

}  // namespace

Body fold(double t, std::vector<FoldFlat> flats, std::vector<FoldBend> bends) {
    if (!(t > kTol)) fail("foldSheet: the sheet needs a thickness");
    Maker m;
    // The ends of the lines where a flat part and a bend go on into each other, by the
    // name of the bend.
    std::map<std::string, std::vector<Ends>> known;

    for (FoldFlat& f : flats) {
        f.p.tidy();
        const double phase = phaseOf(f.at.x, f.at.z);
        std::vector<std::vector<uint32_t>> low, high;
        for (const Ring& ring : f.p.rings) {
            std::vector<uint32_t> side;
            for (const Seg& g : ring) {
                if (joins(g)) {
                    if (g.kind != Seg::Line) fail("foldSheet: a bend begins and ends at a straight line");
                    side.push_back(~0u);
                    continue;
                }
                Side s = straightSide(g, f.at, 0, t);
                side.push_back(m.face(std::move(s.s), s.sense, f.name + sideTag(g)));
            }
            const auto dots = dotsOf(ring, &phase);
            std::vector<uint32_t> a, b;
            for (const Dot& d : dots) {
                a.push_back(m.vert(f.at.at(d.p.x, d.p.y, 0)));
                b.push_back(m.vert(f.at.at(d.p.x, d.p.y, t)));
            }
            for (size_t i = 0; i < dots.size(); ++i) {
                const size_t j = (i + 1) % dots.size();
                if (side[dots[i].seg] != ~0u) {
                    m.quad(a[i], a[j], b[j], b[i], side[dots[i].seg]);
                    continue;
                }
                auto& list = known[ring[dots[i].seg].name];
                list.push_back({a[i], b[i]});
                list.push_back({a[j], b[j]});
            }
            low.push_back(std::move(a));
            high.push_back(std::move(b));
        }
        m.flat(low, -f.at.z, m.face(Surface::plane(f.at.o, -f.at.z), 1, f.name + ":bottom"));
        m.flat(high, f.at.z, m.face(Surface::plane(f.at.at(0, 0, t), f.at.z), 1, f.name + ":top"));
    }

    for (FoldBend& b : bends) {
        if (!(b.r > kTol && b.length > kTol && std::abs(b.angle) > 1e-6 && std::abs(b.angle) < kTau - 1e-3)) fail("foldSheet: a bend needs an inner radius, an angle and a length");
        // A whole circle becomes two arcs, whose walls have an end each.
        for (Ring& ring : b.p.rings) {
            if (ring.size() != 1 || ring[0].kind != Seg::Arc) continue;
            Seg one = ring[0], two = ring[0];
            one.b = two.a = ring[0].at(0.5);
            one.sweep = two.sweep = ring[0].sweep / 2;
            ring = {one, two};
        }
        b.p.tidy();
        const Round to(b, t);
        const auto facets = to.facets();
        std::vector<Spot> all;
        std::vector<Ends> ends;
        for (const Ring& ring : b.p.rings) {
            std::vector<uint32_t> side;
            for (const Seg& g : ring) side.push_back(joins(g) ? ~0u : m.face(wallOf(g, to, t, b.r), 1, b.name + sideTag(g)));
            const auto dots = dotsAcross(ring, facets);
            const size_t base = all.size(), n = dots.size();
            for (size_t i = 0; i < n; ++i) {
                const V2 p = dots[i].p;
                if (p.y < 0 || p.y > b.length) fail("foldSheet: the outline of a bend reaches past its " + std::to_string(b.length) + " mm");
                all.push_back({p, base + (i + 1) % n});
                const V3 lo = to.at(p.x, p.y, 0), hi = to.at(p.x, p.y, t);
                const Seg &g = ring[dots[i].seg], &before = ring[dots[(i + n - 1) % n].seg];
                if (!joins(g) && !joins(before)) {
                    const uint32_t v = m.vert(lo);
                    ends.push_back({v, m.vert(hi)});
                    continue;
                }
                const std::string& name = joins(g) ? g.name : before.name;
                const Ends* found = nullptr;
                for (const Ends& e : known[name])
                    if (len(m.b.p[e.lo] - lo) < 1e-5 && len(m.b.p[e.hi] - hi) < 1e-5) found = &e;
                if (!found) fail("foldSheet: the bend '" + name.substr(1) + "' does not begin or end where the flat part beside it does");
                ends.push_back(*found);
            }
            for (size_t i = 0; i < n; ++i) {
                const Ends &a = ends[base + i], &c = ends[base + (i + 1) % n];
                if (side[dots[i].seg] != ~0u) m.quad(a.lo, c.lo, c.hi, a.hi, side[dots[i].seg]);
            }
        }
        const bool up = b.angle > 0;
        const uint32_t lower = m.face(Surface::cylinder(to.middle(), b.at.x, to.radius(0)), up ? 1 : -1, b.name + (up ? ":side:outer" : ":side:inner"));
        const uint32_t upper = m.face(Surface::cylinder(to.middle(), b.at.x, to.radius(t)), up ? -1 : 1, b.name + (up ? ":side:inner" : ":side:outer"));
        std::vector<std::array<uint32_t, 3>> tri;
        for (size_t k = 0; k + 1 < facets.size(); ++k) fillBand(all, facets[k], facets[k + 1], tri);
        for (const auto& q : tri) {
            m.tri(ends[q[0]].hi, ends[q[1]].hi, ends[q[2]].hi, upper);
            m.tri(ends[q[2]].lo, ends[q[1]].lo, ends[q[0]].lo, lower);
        }
    }
    return m.done("foldSheet");
}

}  // namespace bro::cad
