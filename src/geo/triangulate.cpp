#include "geo/triangulate.h"

#include "geo/predicates.h"

#include <algorithm>
#include <array>
#include <deque>
#include <queue>

namespace bro::geo {

namespace {

constexpr int32_t kNone = -1;
constexpr int32_t kOutside = INT32_MIN;

int up(int k) { return k == 2 ? 0 : k + 1; }
int down(int k) { return k == 0 ? 2 : k - 1; }
double apart(Pt a, Pt b) { return std::hypot(a.x - b.x, a.y - b.y); }
/// c sees the edge a b under more than a right angle: it lies in the edge's circle.
bool crowds(Pt a, Pt b, Pt c) { return (a.x - c.x) * (b.x - c.x) + (a.y - c.y) * (b.y - c.y) < 0; }

/// Corner k's edge is the one across from it, from corner k + 1 to corner k + 2.
struct Tri {
    std::array<int32_t, 3> v, n{kNone, kNone, kNone}, s{kNone, kNone, kNone};  // corners, triangles beyond, given edges
    int32_t region = 0;
};

// The whole of a box far around everything is kept as triangles throughout, and
// what lies outside only marked: so no walk ever comes to an end of the world.
class Mesher {
public:
    explicit Mesher(const MeshInput& in) : in_(in) {}

    TriangleMesh run() {
        points();
        for (size_t e = 0; e < in_.edges.size(); ++e) {
            const MeshEdge& g = in_.edges[e];
            if (g.a >= same_.size() || g.b >= same_.size()) fail("triangulate: edge " + std::to_string(e) + " joins a point that there is not");
            ends_.push_back({same_[g.a], same_[g.b]});
            segment(same_[g.a], same_[g.b], static_cast<int32_t>(e));
        }
        if (in_.hull) hull();
        mark();
        if (in_.angle > 0 || in_.area > 0 || in_.size || std::any_of(in_.regions.begin(), in_.regions.end(), [](const MeshRegion& r) { return r.area > 0; })) refine();
        return result();
    }

private:
    const Pt& at(int32_t v) const { return p_[static_cast<size_t>(v)]; }
    Tri& tri(int32_t t) { return t_[static_cast<size_t>(t)]; }
    const Tri& tri(int32_t t) const { return t_[static_cast<size_t>(t)]; }
    double turn(int32_t a, int32_t b, int32_t c) const { return exactOrient(at(a), at(b), at(c)); }

    // ---- the parts everything is made of -----------------------------------------------

    int32_t add(Pt p) {
        p_.push_back(p);
        of_.push_back(kNone);
        on_.push_back(kNone);
        return static_cast<int32_t>(p_.size() - 1);
    }
    int32_t slot() {
        t_.emplace_back();
        return static_cast<int32_t>(t_.size() - 1);
    }
    void set(int32_t t, std::array<int32_t, 3> v, std::array<int32_t, 3> n, std::array<int32_t, 3> s, int32_t region) {
        tri(t) = {v, n, s, region};
        for (const int32_t c : v) of_[static_cast<size_t>(c)] = t;
    }
    void point(int32_t t, int32_t from, int32_t to) {  // t's neighbour `from` is now `to`
        if (t < 0) return;
        for (int32_t& n : tri(t).n)
            if (n == from) {
                n = to;
                return;
            }
    }
    int corner(int32_t t, int32_t v) const { return tri(t).v[0] == v ? 0 : tri(t).v[1] == v ? 1 : 2; }
    int facing(int32_t t, int32_t n) const { return tri(t).n[0] == n ? 0 : tri(t).n[1] == n ? 1 : 2; }

    /// The two triangles at corner i's edge, turned to share the other diagonal. The
    /// corner stays in both, as their first.
    void flip(int32_t t, int i) {
        const Tri T = tri(t);
        const int32_t u = T.n[static_cast<size_t>(i)];
        const int j = facing(u, t);
        const Tri U = tri(u);
        const auto a1 = static_cast<size_t>(up(i)), a2 = static_cast<size_t>(down(i)), b1 = static_cast<size_t>(up(j)), b2 = static_cast<size_t>(down(j));
        const int32_t p = T.v[static_cast<size_t>(i)], a = T.v[a1], b = T.v[a2], q = U.v[static_cast<size_t>(j)];
        set(t, {p, a, q}, {U.n[b1], u, T.n[a2]}, {U.s[b1], kNone, T.s[a2]}, T.region);
        set(u, {p, q, b}, {U.n[b2], T.n[a1], t}, {U.s[b2], T.s[a1], kNone}, T.region);
        point(U.n[b1], u, t);
        point(T.n[a1], t, u);
    }
    /// The edge across from corner i is not Delaunay's, and may be turned.
    bool wrong(int32_t t, int i) const {
        const Tri& T = tri(t);
        const int32_t u = T.n[static_cast<size_t>(i)];
        if (u < 0 || T.s[static_cast<size_t>(i)] >= 0) return false;
        return exactInCircle(at(T.v[0]), at(T.v[1]), at(T.v[2]), at(tri(u).v[static_cast<size_t>(facing(u, t))])) > 0;
    }
    void settle(int32_t v) {  // the new point's triangles are on work_
        while (!work_.empty()) {
            const int32_t t = work_.back();
            work_.pop_back();
            const int i = corner(t, v);
            if (tri(t).v[static_cast<size_t>(i)] != v || !wrong(t, i)) continue;
            const int32_t u = tri(t).n[static_cast<size_t>(i)];
            flip(t, i);
            work_.push_back(t);
            work_.push_back(u);
        }
    }
    void splitInside(int32_t t, int32_t m) {
        const Tri T = tri(t);
        const int32_t a = T.v[0], b = T.v[1], c = T.v[2], x = slot(), y = slot();
        set(t, {m, b, c}, {T.n[0], x, y}, {T.s[0], kNone, kNone}, T.region);
        set(x, {m, c, a}, {T.n[1], y, t}, {T.s[1], kNone, kNone}, T.region);
        set(y, {m, a, b}, {T.n[2], t, x}, {T.s[2], kNone, kNone}, T.region);
        point(T.n[1], t, x);
        point(T.n[2], t, y);
        work_ = {t, x, y};
        settle(m);
    }
    void splitEdge(int32_t t, int i, int32_t m) {
        const Tri T = tri(t);
        const int32_t u = T.n[static_cast<size_t>(i)], s = T.s[static_cast<size_t>(i)];
        const int j = facing(u, t);
        const Tri U = tri(u);
        const auto a1 = static_cast<size_t>(up(i)), a2 = static_cast<size_t>(down(i)), b1 = static_cast<size_t>(up(j)), b2 = static_cast<size_t>(down(j));
        const int32_t p = T.v[static_cast<size_t>(i)], a = T.v[a1], b = T.v[a2], q = U.v[static_cast<size_t>(j)], x = slot(), y = slot();
        set(t, {m, b, p}, {T.n[a1], x, y}, {T.s[a1], kNone, s}, T.region);
        set(x, {m, p, a}, {T.n[a2], u, t}, {T.s[a2], s, kNone}, T.region);
        set(u, {m, a, q}, {U.n[b1], y, x}, {U.s[b1], kNone, s}, U.region);
        set(y, {m, q, b}, {U.n[b2], t, u}, {U.s[b2], s, kNone}, U.region);
        point(T.n[a2], t, x);
        point(U.n[b2], u, y);
        work_ = {t, x, u, y};
        settle(m);
    }

    struct Place {
        int32_t t = kNone;
        int on = kNone;     // the corner across from the edge it lies on, or -1
        int32_t v = kNone;  // the point it lies on, or -1
        bool blocked = false;  // by the given edge across from corner `on`
    };
    /// Where p is, by a walk straight from the middle of triangle t. With `sight` the
    /// walk ends at a given edge.
    Place find(Pt p, int32_t t, bool sight) const {
        const Pt o{(at(tri(t).v[0]).x + at(tri(t).v[1]).x + at(tri(t).v[2]).x) / 3, (at(tri(t).v[0]).y + at(tri(t).v[1]).y + at(tri(t).v[2]).y) / 3};
        for (size_t steps = 0; steps < 3 * t_.size() + 10; ++steps) {
            const Tri& T = tri(t);
            int beyond = kNone, through = kNone, zeros = 0, zero = kNone;
            for (int k = 0; k < 3; ++k) {
                const Pt &a = at(T.v[static_cast<size_t>(up(k))]), &b = at(T.v[static_cast<size_t>(down(k))]);
                const double side = exactOrient(a, b, p);
                if (side == 0) ++zeros, zero = k;
                if (side >= 0) continue;
                beyond = k;
                if (exactOrient(o, p, a) <= 0 && exactOrient(o, p, b) >= 0) through = k;
            }
            if (beyond < 0) {
                Place out{t, zeros ? zero : kNone, kNone, false};
                if (zeros == 2)
                    for (const int32_t v : T.v)
                        if (at(v) == p) out.v = v;
                return out;
            }
            const int k = through >= 0 ? through : beyond;
            if (sight && T.s[static_cast<size_t>(k)] >= 0) return {t, k, kNone, true};
            t = T.n[static_cast<size_t>(k)];
            if (t < 0) break;
        }
        for (int32_t c = 0; c < static_cast<int32_t>(t_.size()); ++c) {  // (never needed yet: the walk is exact)
            int zero = kNone;
            bool in = true;
            for (int k = 0; k < 3 && in; ++k) {
                const double side = exactOrient(at(tri(c).v[static_cast<size_t>(up(k))]), at(tri(c).v[static_cast<size_t>(down(k))]), p);
                in = side >= 0;
                if (side == 0) zero = k;
            }
            if (!in) continue;
            Place out{c, zero, kNone, false};
            for (const int32_t v : tri(c).v)
                if (at(v) == p) out.v = v;
            return out;
        }
        fail("triangulate: a point is outside of everything");
    }
    /// The triangle that has the edge from a to b on its left, and the corner across.
    bool edge(int32_t a, int32_t b, int32_t& t, int& i) const {
        const int32_t first = of_[static_cast<size_t>(a)];
        t = first;
        do {
            const int k = corner(t, a);
            if (tri(t).v[static_cast<size_t>(up(k))] == b) {
                i = down(k);
                return true;
            }
            t = tri(t).n[static_cast<size_t>(up(k))];  // on, counterclockwise about a
        } while (t != first && t >= 0);
        return false;
    }

    // ---- points and edges ---------------------------------------------------------------

    void points() {
        const size_t n = in_.points.size();
        if (n < 3) fail("triangulate: fewer than three points");
        Box all;
        for (size_t i = 0; i < n; ++i) {
            const Pt p = in_.points[i];
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || std::fabs(p.x) > 1e60 || std::fabs(p.y) > 1e60) fail("triangulate: point " + std::to_string(i) + " is not a pair of numbers of a usable size");
            all.add(p);
        }
        span_ = std::max(all.x1 - all.x0, all.y1 - all.y0);
        if (!(span_ > 0)) fail("triangulate: all points are one");
        for (const Pt& p : in_.points) add(p);
        const Pt m = all.middle();
        const double far = 20 * span_;
        box_ = add({m.x - far, m.y - far});
        add({m.x + far, m.y - far}), add({m.x + far, m.y + far}), add({m.x - far, m.y + far});
        const int32_t a = slot(), b = slot();
        set(a, {box_, box_ + 1, box_ + 2}, {kNone, b, kNone}, {kNone, kNone, kNone}, 0);
        set(b, {box_, box_ + 2, box_ + 3}, {kNone, kNone, a}, {kNone, kNone, kNone}, 0);

        // Along a curve that keeps near ones near (Hilbert's), so each walk is short.
        std::vector<std::pair<uint32_t, int32_t>> order(n);
        for (size_t i = 0; i < n; ++i) {
            auto x = static_cast<uint32_t>((in_.points[i].x - all.x0) / span_ * 65535), y = static_cast<uint32_t>((in_.points[i].y - all.y0) / span_ * 65535), d = 0u;
            for (uint32_t s = 32768; s; s /= 2) {
                const uint32_t rx = (x & s) > 0, ry = (y & s) > 0;
                d += s * s * ((3 * rx) ^ ry);
                if (!ry) {
                    if (rx) x = 65535 - x, y = 65535 - y;
                    std::swap(x, y);
                }
            }
            order[i] = {d, static_cast<int32_t>(i)};
        }
        std::sort(order.begin(), order.end());
        same_.assign(n, 0);
        int32_t near = a;
        for (const auto& [d, v] : order) {
            const Place w = find(at(v), near, false);
            same_[static_cast<size_t>(v)] = w.v >= 0 ? w.v : v;
            if (w.v >= 0) continue;
            if (w.on >= 0) splitEdge(w.t, w.on, v);
            else splitInside(w.t, v);
            near = of_[static_cast<size_t>(v)];
        }
        given_.assign(p_.size(), 1);
    }

    std::string named(int32_t s) const {
        return s < static_cast<int32_t>(in_.edges.size()) ? "edge " + std::to_string(s) + " (points " + std::to_string(in_.edges[static_cast<size_t>(s)].a) + " and " + std::to_string(in_.edges[static_cast<size_t>(s)].b) + ")" : "the hull";
    }
    void fix(int32_t a, int32_t b, int32_t s) {
        int32_t t = kNone;
        int i = 0;
        if (!edge(a, b, t, i)) fail("triangulate: an edge could not be made");
        const int32_t u = tri(t).n[static_cast<size_t>(i)];
        if (tri(t).s[static_cast<size_t>(i)] >= 0) return;  // of two on one line the first has it
        tri(t).s[static_cast<size_t>(i)] = s;
        tri(u).s[static_cast<size_t>(facing(u, t))] = s;
    }

    void segment(int32_t a, const int32_t end, int32_t s) {
        while (a != end) {
            int32_t t = kNone;
            int i = 0;
            if (edge(a, end, t, i)) return fix(a, end, s);
            // Between which two of a's neighbours does it leave?
            const int32_t first = of_[static_cast<size_t>(a)];
            int32_t right = kNone, left = kNone, b = end;
            t = first;
            bool along = false;
            do {
                const int k = corner(t, a);
                const int32_t v = tri(t).v[static_cast<size_t>(up(k))], w = tri(t).v[static_cast<size_t>(down(k))];
                const double tv = turn(a, v, end);
                if (tv == 0 && !crowds(at(v), at(end), at(a))) {  // a point on the line: that far first
                    fix(a, v, s);
                    a = v, along = true;
                    break;
                }
                if (tv > 0 && turn(a, w, end) < 0) {
                    right = v, left = w;
                    break;
                }
                t = tri(t).n[static_cast<size_t>(up(k))];
            } while (t != first && t >= 0);
            if (along) continue;
            if (right < 0) fail("triangulate: an edge could not be placed");

            // Every edge in the way, up to the end or a point that lies on the line.
            std::deque<std::pair<int32_t, int32_t>> crossed;
            int32_t from = a;
            for (;;) {
                const int k = 3 - corner(t, right) - corner(t, left);
                if (const int32_t other = tri(t).s[static_cast<size_t>(k)]; other >= 0) fail("triangulate: " + named(s) + " crosses " + named(other));
                crossed.emplace_back(right, left);
                const int32_t u = tri(t).n[static_cast<size_t>(k)], q = tri(u).v[static_cast<size_t>(facing(u, t))];
                t = u;
                if (q == end) break;
                const double side = turn(from, end, q);
                if (side == 0) {
                    b = q;
                    break;
                }
                (side > 0 ? left : right) = q;
            }
            // Turned one after another until none crosses (Sloan).
            std::vector<std::pair<int32_t, int32_t>> made;
            for (size_t guard = 0; !crossed.empty(); ++guard) {
                if (guard > 1000 + 100 * t_.size()) fail("triangulate: an edge could not be cleared");
                const auto [x, y] = crossed.front();
                crossed.pop_front();
                if (!edge(x, y, t, i)) fail("triangulate: an edge was lost");
                const int32_t u = tri(t).n[static_cast<size_t>(i)], p = tri(t).v[static_cast<size_t>(i)], q = tri(u).v[static_cast<size_t>(facing(u, t))];
                if (!(turn(p, x, q) > 0 && turn(p, q, y) > 0)) {
                    crossed.emplace_back(x, y);
                    continue;
                }
                flip(t, i);
                const bool touches = p == a || p == b || q == a || q == b;
                if (!touches && (turn(a, b, p) > 0) != (turn(a, b, q) > 0)) crossed.emplace_back(p, q);
                else made.emplace_back(p, q);
            }
            fix(a, b, s);
            for (bool again = true; again;) {
                again = false;
                for (auto& [x, y] : made) {
                    if (!edge(x, y, t, i) || !wrong(t, i)) continue;
                    const int32_t u = tri(t).n[static_cast<size_t>(i)], p = tri(t).v[static_cast<size_t>(i)], q = tri(u).v[static_cast<size_t>(facing(u, t))];
                    flip(t, i);
                    x = p, y = q;
                    again = true;
                }
            }
            a = b;
        }
    }

    /// The convex hull's edges as if they had been given: within them the triangles
    /// are then Delaunay's own, whatever the box outside does.
    void hull() {
        std::vector<int32_t> v;
        for (size_t i = 0; i < same_.size(); ++i)
            if (same_[i] == static_cast<int32_t>(i)) v.push_back(same_[i]);
        std::sort(v.begin(), v.end(), [&](int32_t a, int32_t b) { return at(a).x != at(b).x ? at(a).x < at(b).x : at(a).y < at(b).y; });
        std::vector<int32_t> h;
        const auto chain = [&](auto from, auto to) {
            const size_t start = h.size();
            for (auto it = from; it != to; ++it) {
                while (h.size() >= start + 2 && turn(h[h.size() - 2], h.back(), *it) <= 0) h.pop_back();
                h.push_back(*it);
            }
            h.pop_back();
        };
        chain(v.begin(), v.end());
        chain(v.rbegin(), v.rend());
        if (h.size() < 3) fail("triangulate: all points are on one line");
        for (size_t i = 0; i < h.size(); ++i) {
            const auto s = static_cast<int32_t>(ends_.size());
            ends_.push_back({h[i], h[(i + 1) % h.size()]});
            segment(h[i], h[(i + 1) % h.size()], s);
        }
    }

    /// From triangle t as far as given edges allow.
    template <class F>
    void flood(int32_t t, F&& to) {
        std::vector<int32_t> open{t};
        while (!open.empty()) {
            const int32_t c = open.back();
            open.pop_back();
            if (!to(tri(c))) continue;
            for (size_t k = 0; k < 3; ++k)
                if (tri(c).n[k] >= 0 && tri(c).s[k] < 0) open.push_back(tri(c).n[k]);
        }
    }
    void mark() {
        const auto away = [](Tri& T) {
            if (T.region == kOutside) return false;
            T.region = kOutside;
            return true;
        };
        flood(of_[static_cast<size_t>(box_)], away);
        for (const Pt& h : in_.holes)
            if (inBox(h)) flood(find(h, 0, false).t, away);
        areas_.assign(in_.regions.size() + 1, in_.area);
        for (size_t r = 0; r < in_.regions.size(); ++r) {  // until the end a region is its number
            if (in_.regions[r].area > 0) areas_[r + 1] = in_.regions[r].area;
            if (!inBox(in_.regions[r].at)) continue;
            const auto id = static_cast<int32_t>(r + 1);
            flood(find(in_.regions[r].at, 0, false).t, [&](Tri& T) {
                if (T.region == kOutside || T.region == id) return false;
                T.region = id;
                return true;
            });
        }
        if (std::all_of(t_.begin(), t_.end(), [](const Tri& T) { return T.region == kOutside; })) fail("triangulate: the edges enclose nothing; { hull: true } keeps all between the points");
    }
    bool inBox(Pt p) const { return p.x > at(box_).x && p.x < at(box_ + 2).x && p.y > at(box_).y && p.y < at(box_ + 2).y; }

    // ---- refinement -------------------------------------------------------------------------

    struct Bad {
        double how;
        int32_t t;
        std::array<int32_t, 3> v;
        bool operator<(const Bad& b) const { return how < b.how; }
    };

    static Pt round(Pt a, Pt b, Pt c, double& radius) {
        const double bx = b.x - a.x, by = b.y - a.y, cx = c.x - a.x, cy = c.y - a.y, d = 2 * (bx * cy - by * cx), B = bx * bx + by * by, C = cx * cx + cy * cy;
        const double x = (cy * B - by * C) / d, y = (bx * C - cx * B) / d;
        radius = std::hypot(x, y);
        return {a.x + x, a.y + y};
    }
    /// Both ends of a short edge lie on given edges that meet, as far from there: the
    /// corner is what makes it short, and dividing would never end.
    bool cornered(int32_t p, int32_t q) const {
        const int32_t s = on_[static_cast<size_t>(p)], t = on_[static_cast<size_t>(q)];
        if (s < 0 || t < 0 || s == t) return false;
        for (const int32_t a : ends_[static_cast<size_t>(s)])
            for (const int32_t b : ends_[static_cast<size_t>(t)])
                if (a == b) {
                    const double x = apart(at(p), at(a)), y = apart(at(q), at(a));
                    if (std::fabs(x - y) < 1e-3 * x) return true;
                }
        return false;
    }
    /// Above zero when it is to be divided: the more, the sooner. `thin` when only the angle is wrong.
    double badness(int32_t t, bool& thin) const {
        const Tri& T = tri(t);
        thin = false;
        if (T.region == kOutside) return 0;
        const Pt &a = at(T.v[0]), &b = at(T.v[1]), &c = at(T.v[2]);
        const std::array<double, 3> l{apart(b, c), apart(c, a), apart(a, b)};
        const auto least = static_cast<size_t>(std::min_element(l.begin(), l.end()) - l.begin());
        const double most = std::max({l[0], l[1], l[2]}), area = std::fabs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 2;
        double how = 0;
        if (const double limit = areas_[static_cast<size_t>(T.region)]; limit > 0 && area > limit) how = 100 * area / limit;
        if (in_.size) {
            const double h = in_.size({(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3});
            if (!(h > 0)) fail("triangulate: the size wanted near " + std::to_string(a.x) + ", " + std::to_string(a.y) + " is not above zero");
            if (most > 1.5 * h) how = std::max(how, 100 * most / h);
        }
        if (ratio_ > 0) {
            const double radius = area > 0 ? l[0] * l[1] * l[2] / (4 * area) : kInf, r = radius / l[least];
            if (r > ratio_) {
                const bool help = !cornered(T.v[static_cast<size_t>(up(static_cast<int>(least)))], T.v[static_cast<size_t>(down(static_cast<int>(least)))]);
                if (how == 0) thin = true;
                if (help) how = std::max(how, r / ratio_);
            }
        }
        return how;
    }
    void judge(int32_t t) {
        const Tri& T = tri(t);
        if (T.region != kOutside)
            for (size_t k = 0; k < 3; ++k)
                if (T.s[k] >= 0 && crowds(at(T.v[static_cast<size_t>(up(static_cast<int>(k)))]), at(T.v[static_cast<size_t>(down(static_cast<int>(k)))]), at(T.v[k])))
                    crowded_.emplace_back(T.v[static_cast<size_t>(up(static_cast<int>(k)))], T.v[static_cast<size_t>(down(static_cast<int>(k)))]);
        bool thin = false;
        if (const double how = badness(t, thin); how > 0) bad_.push({how, t, T.v});
    }
    void judgeAround(int32_t v) {
        const int32_t first = of_[static_cast<size_t>(v)];
        int32_t t = first;
        do {
            judge(t);
            t = tri(t).n[static_cast<size_t>(up(corner(t, v)))];
        } while (t != first && t >= 0);
    }

    /// Divides the edge from a to b. False when it is gone, or too short to divide.
    bool divide(int32_t a, int32_t b) {
        int32_t t = kNone;
        int i = 0;
        if (!edge(a, b, t, i) || tri(t).s[static_cast<size_t>(i)] < 0) return false;
        const int32_t s = tri(t).s[static_cast<size_t>(i)], u = tri(t).n[static_cast<size_t>(i)];
        const Pt A = at(a), B = at(b);
        const double l = apart(A, B);
        double f = 0.5;
        const bool ga = given_[static_cast<size_t>(a)], gb = given_[static_cast<size_t>(b)];
        if (ga != gb) {  // at powers of two from a corner, so that edges meeting there are cut alike
            const double g = std::clamp(std::exp2(std::round(std::log2(l / 2))) / l, 0.25, 0.75);
            f = ga ? g : 1 - g;
        }
        const Pt m{A.x + f * (B.x - A.x), A.y + f * (B.y - A.y)};
        // It may lie a hair beside the edge; all four triangles must still be ones.
        const Pt p = at(tri(t).v[static_cast<size_t>(i)]), q = at(tri(u).v[static_cast<size_t>(facing(u, t))]);
        if (l < 1e-9 * span_ || !(exactOrient(m, B, p) > 0 && exactOrient(m, p, A) > 0 && exactOrient(m, A, q) > 0 && exactOrient(m, q, B) > 0)) return false;
        const int32_t v = add(m);
        on_[static_cast<size_t>(v)] = s;
        given_.push_back(0);
        splitEdge(t, i, v);
        judgeAround(v);
        return true;
    }

    void refine() {
        const double angle = std::clamp(in_.angle, 0.0, 33.0);
        ratio_ = angle > 0 ? 1 / (2 * std::sin(angle * kRad)) : 0;
        for (int32_t t = 0; t < static_cast<int32_t>(t_.size()); ++t) judge(t);
        std::vector<int32_t> open, seen;
        std::vector<int32_t> stamp;
        std::vector<std::pair<int32_t, int32_t>> cut;
        for (int32_t round_ = 1; !crowded_.empty() || !bad_.empty(); ++round_) {
            if (p_.size() >= in_.most) {
                complete_ = false;
                return;
            }
            if (!crowded_.empty()) {
                const auto [a, b] = crowded_.back();
                crowded_.pop_back();
                int32_t t = kNone;
                int i = 0;
                if (!edge(a, b, t, i) || tri(t).s[static_cast<size_t>(i)] < 0) continue;
                const int32_t u = tri(t).n[static_cast<size_t>(i)];
                const auto near = [&](int32_t c, int k) { return tri(c).region != kOutside && crowds(at(a), at(b), at(tri(c).v[static_cast<size_t>(k)])) && !apex(c, k); };
                if (near(t, i) || near(u, facing(u, t))) divide(a, b);
                continue;
            }
            const Bad b = bad_.top();
            bad_.pop();
            if (tri(b.t).v != b.v || tri(b.t).region == kOutside) continue;
            double radius = 0;
            const Pt c = round(at(b.v[0]), at(b.v[1]), at(b.v[2]), radius);
            if (!std::isfinite(c.x) || !std::isfinite(c.y)) continue;
            const Place w = find(c, b.t, true);
            cut.clear();
            if (w.v >= 0) continue;
            if (w.blocked) {
                cut.emplace_back(tri(w.t).v[static_cast<size_t>(up(w.on))], tri(w.t).v[static_cast<size_t>(down(w.on))]);
            } else {  // what it would take the place of, and the given edges it would be too near to
                stamp.resize(t_.size(), 0);
                open.assign(1, w.t);
                stamp[static_cast<size_t>(w.t)] = round_;
                while (!open.empty()) {
                    const int32_t t = open.back();
                    open.pop_back();
                    const Tri& T = tri(t);
                    for (size_t k = 0; k < 3; ++k) {
                        const int32_t x = T.v[static_cast<size_t>(up(static_cast<int>(k)))], y = T.v[static_cast<size_t>(down(static_cast<int>(k)))], n = T.n[k];
                        if (T.s[k] >= 0) {
                            if (crowds(at(x), at(y), c)) cut.emplace_back(x, y);
                            continue;
                        }
                        if (n < 0 || stamp[static_cast<size_t>(n)] == round_) continue;
                        if (exactInCircle(at(tri(n).v[0]), at(tri(n).v[1]), at(tri(n).v[2]), c) <= 0) continue;
                        stamp[static_cast<size_t>(n)] = round_;
                        open.push_back(n);
                    }
                }
            }
            if (!cut.empty()) {
                bool any = false;
                for (const auto& [x, y] : cut) any |= divide(x, y);
                if (any && tri(b.t).v == b.v) bad_.push(b);  // and see again
                continue;
            }
            const int32_t v = add(c);
            given_.push_back(0);
            if (w.on >= 0) splitEdge(w.t, w.on, v);
            else splitInside(w.t, v);
            judgeAround(v);
        }
    }
    /// The point across from corner k is near the edge only because both belong to one
    /// sharp corner: it lies on another given edge that meets this one.
    bool apex(int32_t t, int k) const {
        const int32_t s = tri(t).s[static_cast<size_t>(k)], v = tri(t).v[static_cast<size_t>(k)], o = on_[static_cast<size_t>(v)];
        if (o < 0 || o == s) return false;
        const int32_t a = tri(t).v[static_cast<size_t>(up(k))], b = tri(t).v[static_cast<size_t>(down(k))];
        for (const int32_t e : ends_[static_cast<size_t>(s)])
            for (const int32_t f : ends_[static_cast<size_t>(o)])
                if (e == f && (e == a || e == b)) return apart(at(v), at(e)) <= 1.001 * apart(at(a), at(b));
        return false;
    }

    TriangleMesh result() const {
        TriangleMesh out;
        out.complete = complete_;
        const auto given = static_cast<int32_t>(in_.points.size());
        const auto number = [&](int32_t v) { return static_cast<uint32_t>(v < given ? v : v - 4); };  // less the box
        for (int32_t v = 0; v < static_cast<int32_t>(p_.size()); ++v)
            if (v < given || v >= given + 4) out.points.push_back(at(v));
        std::vector<int32_t> id(t_.size(), kNone);
        int32_t count = 0;
        for (size_t t = 0; t < t_.size(); ++t)
            if (t_[t].region != kOutside) id[t] = count++;
        out.smallestAngle = 180;
        for (size_t t = 0; t < t_.size(); ++t) {
            if (id[t] < 0) continue;
            const Tri& T = t_[t];
            for (int k = 0; k < 3; ++k) {
                out.corner.push_back(number(T.v[static_cast<size_t>(k)]));
                // The edge from corner k to the next is across from corner k + 2.
                const auto across = static_cast<size_t>(down(k));
                const int32_t n = T.n[across];
                out.twin.push_back(n >= 0 && id[static_cast<size_t>(n)] >= 0 ? 3 * id[static_cast<size_t>(n)] + up(facing(n, static_cast<int32_t>(t))) : -1);
                if (const int32_t s = T.s[across]; s >= 0 && s < static_cast<int32_t>(in_.edges.size()) && (n < 0 || id[static_cast<size_t>(n)] < id[t]))
                    out.edges.push_back({number(T.v[static_cast<size_t>(k)]), number(T.v[static_cast<size_t>(up(k))]), in_.edges[static_cast<size_t>(s)].marker});
                const Pt &a = at(T.v[static_cast<size_t>(k)]), &b = at(T.v[static_cast<size_t>(up(k))]), &c = at(T.v[static_cast<size_t>(down(k))]);
                const double ux = b.x - a.x, uy = b.y - a.y, vx = c.x - a.x, vy = c.y - a.y;
                out.smallestAngle = std::min(out.smallestAngle, std::atan2(ux * vy - uy * vx, ux * vx + uy * vy) * kDeg);
            }
            out.region.push_back(T.region > 0 ? in_.regions[static_cast<size_t>(T.region) - 1].marker : 0);
            bool thin = false;
            if (ratio_ > 0) badness(static_cast<int32_t>(t), thin);
            out.thin += thin;
        }
        return out;
    }

    const MeshInput& in_;
    std::vector<Pt> p_;            // the given points, the box's four corners, those added
    std::vector<int32_t> of_;      // a triangle at each point
    std::vector<int32_t> on_;      // the given edge a point was added to, or -1
    std::vector<uint8_t> given_;
    std::vector<int32_t> same_;    // the first of equal points
    std::vector<Tri> t_;
    std::vector<std::array<int32_t, 2>> ends_;  // of each given edge
    std::vector<double> areas_;
    std::vector<int32_t> work_;
    std::vector<std::pair<int32_t, int32_t>> crowded_;
    std::priority_queue<Bad> bad_;
    double span_ = 0, ratio_ = 0;
    int32_t box_ = 0;
    bool complete_ = true;
};

}  // namespace

TriangleMesh triangulate(const MeshInput& input) {
    if (input.angle < 0 || input.angle > 33) fail("triangulate: an angle of " + std::to_string(input.angle) + "; above 33 degrees there may be no end");
    return Mesher(input).run();
}

}  // namespace bro::geo
