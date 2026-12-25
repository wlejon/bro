// Fillets and chamfers. In the plane square to an edge its two faces are lines or
// circles, and stay the same all along it; the rolling ball is a circle there that
// touches both. What the ball leaves (or fills) is an outline, which is swept along
// the edge and cut off (or added), so the faces it makes are exact ones.

#include "cad/blend.h"

#include "cad/blend_roll.h"
#include "cad/tree.h"

#include <map>
#include <set>

namespace bro::cad {

namespace {

// A face as it is in the plane square to an edge.
struct Trace {
    bool round = false;
    V2 n;       // its way out, at the edge
    V2 c;       // round: the middle, radius, and whether out is away from it
    double r = 0;
    int sense = 1;

    V2 out(V2 p) const { return round ? norm(p - c) * sense : n; }
};

// An edge at one point, gone along one way. The frame's z is that way, and x the
// way out of the face to the left.
struct Cross {
    Frame f;
    int a = -1, b = -1;  // the faces to the left and right
    Trace ta, tb;
    bool convex = false;
};

std::string named(const Body& b, int face) {
    const Face& f = b.faces[static_cast<size_t>(face)];
    return std::string("a ") + f.s->name() + (f.tags.empty() ? " face" : " face (" + f.tags.front() + ")");
}

[[noreturn]] void unsupported(const Body& b, const Edge& e) {
    fail("an edge (" + std::string(e.c.name()) + ") between " + named(b, e.f0) + " and " + named(b, e.f1) +
         " has no fillet or chamfer that is a plane, cylinder, cone, torus or ball");
}

Trace traceOf(const Body& b, const Edge& e, int face, const Frame& f) {
    const Face& g = b.faces[static_cast<size_t>(face)];
    const Surface& s = *g.s;
    const auto flat = [&](V3 p) {
        const V3 l = f.local(p);
        return V2{l.x, l.y};
    };
    Trace t;
    const V3 n = g.out(f.o);
    t.n = norm(V2{dot(n, f.x), dot(n, f.y)});
    t.sense = g.sense;
    if (e.c.kind == CurveKind::Line) {
        if (s.kind == SurfaceKind::Plane) return t;
        if (s.kind != SurfaceKind::Cylinder || std::abs(dot(s.f.z, f.z)) < 1 - 1e-9) unsupported(b, e);
        t.round = true;
        t.c = flat(s.f.o + s.f.z * dot(f.o - s.f.o, s.f.z));
        t.r = s.r;
        return t;
    }
    if (e.c.kind != CurveKind::Circle) unsupported(b, e);
    const V3 axis = e.c.f.z, away = s.f.o - e.c.f.o;
    const bool along = std::abs(dot(s.f.z, axis)) > 1 - 1e-9, on = len(away - axis * dot(away, axis)) < 1e-5;
    switch (s.kind) {
        case SurfaceKind::Plane:
            if (along) return t;
            break;
        case SurfaceKind::Cylinder:
        case SurfaceKind::Cone:
            if (along && on) return t;
            break;
        case SurfaceKind::Sphere:
            if (!on) break;
            t.round = true;
            t.c = flat(s.f.o);
            t.r = s.r;
            return t;
        case SurfaceKind::Torus: {
            if (!along || !on) break;
            const V3 l = s.f.local(f.o);
            t.round = true;
            t.c = flat(s.f.o + norm(s.f.dir(l.x, l.y)) * s.r);
            t.r = s.r2;
            return t;
        }
        default: break;
    }
    unsupported(b, e);
}

Cross crossAt(const Body& b, const Edge& e, bool forward, double s) {
    Cross c;
    c.a = forward ? e.f0 : e.f1;
    c.b = forward ? e.f1 : e.f0;
    c.convex = e.convex;
    const V3 o = e.at(s), t = e.along(s) * (forward ? 1.0 : -1.0);
    c.f = Frame::make(o, b.faces[static_cast<size_t>(c.a)].out(o), t);
    c.ta = traceOf(b, e, c.a, c.f);
    c.tb = traceOf(b, e, c.b, c.f);
    return c;
}

// Where the faces moved by `off` along their ways out cross, nearest the edge.
bool crossing(const Trace& a, const Trace& b, double off, V2& out) {
    if (!a.round && !b.round) {
        const double k = cross(a.n, b.n);
        if (std::abs(k) < 1e-9) return false;
        out = {(off * b.n.y - off * a.n.y) / k, (off * a.n.x - off * b.n.x) / k};
        return true;
    }
    std::vector<V2> found;
    if (a.round != b.round) {
        const Trace &l = a.round ? b : a, &c = a.round ? a : b;
        const double r = c.r + c.sense * off, d = off - dot(l.n, c.c), h = r * r - d * d;
        if (r <= 0 || h < 0) return false;
        const V2 m = c.c + l.n * d, u{-l.n.y, l.n.x};
        found = {m + u * std::sqrt(h), m - u * std::sqrt(h)};
    } else {
        const double r0 = a.r + a.sense * off, r1 = b.r + b.sense * off;
        const V2 d = b.c - a.c;
        const double l = len(d);
        if (r0 <= 0 || r1 <= 0 || l < 1e-12) return false;
        const double x = (l * l + r0 * r0 - r1 * r1) / (2 * l), h = r0 * r0 - x * x;
        if (h < 0) return false;
        const V2 u = d * (1 / l), v{-u.y, u.x}, m = a.c + u * x;
        found = {m + v * std::sqrt(h), m - v * std::sqrt(h)};
    }
    out = len(found[0]) < len(found[1]) ? found[0] : found[1];
    return true;
}

// What is cut off or filled in: its outline, and where it touches the faces.
struct Tool {
    Ring ring;
    V2 pa, pb, c, corner;
    double size = 0, more = 0;
};

Tool toolAt(const Body& b, const Edge& e, const Cross& x, const Blend& how, bool forward) {
    const double out = x.convex ? 1 : -1;
    Tool t;
    const auto touch = [&](const Trace& s) { return s.round ? s.c + norm(t.c - s.c) * s.r : t.c + s.n * (out * how.r); };
    if (how.round) {
        if (!crossing(x.ta, x.tb, -out * how.r, t.c)) fail("a radius of " + std::to_string(how.r) + " does not fit the edge between " + named(b, e.f0) + " and " + named(b, e.f1));
        t.pa = touch(x.ta);
        t.pb = touch(x.tb);
    } else {
        // Into each face from the edge: to the left of the way along it, and to the right.
        const V2 ia{x.ta.n.y, -x.ta.n.x}, ib{-x.tb.n.y, x.tb.n.x};
        const auto step = [&](const Trace& s, V2 in, double d) {
            if (!s.round) return in * d;
            if (d >= 1.9 * s.r) fail("a chamfer of " + std::to_string(d) + " does not fit a face of radius " + std::to_string(s.r));
            const double a = 2 * std::asin(d / (2 * s.r)) * (cross(s.c * -1, in) > 0 ? 1 : -1);
            const V2 v = s.c * -1;
            return s.c + V2{v.x * std::cos(a) - v.y * std::sin(a), v.x * std::sin(a) + v.y * std::cos(a)};
        };
        t.pa = step(x.ta, ia, forward ? how.d0 : how.d1);
        t.pb = step(x.tb, ib, forward ? how.d1 : how.d0);
    }
    t.size = std::max(len(t.pa), len(t.pb));
    const auto sag = [&](const Trace& s, V2 p) { return s.round ? 0.7 * dot(p, p) / s.r : 0; };
    t.more = 0.05 * t.size + sag(x.ta, t.pa) + sag(x.tb, t.pb);
    if (!crossing(Trace{false, x.ta.n, {}, 0, 1}, Trace{false, x.tb.n, {}, 0, 1}, out * t.more, t.corner)) fail("the faces at the edge fold back on each other");
    const V2 qa = t.pa + x.ta.out(t.pa) * (out * t.more), qb = t.pb + x.tb.out(t.pb) * (out * t.more);
    if (how.round) t.ring.push_back(Seg::arc(t.pa, t.pb, t.c, cross(t.pa - t.c, t.pb - t.c) > 0, "fillet"));
    else t.ring.push_back(Seg::line(t.pa, t.pb, "chamfer"));
    t.ring.push_back(Seg::line(t.pb, qb, "b"));
    t.ring.push_back(Seg::line(qb, t.corner, "far"));
    t.ring.push_back(Seg::line(t.corner, qa, "far"));
    t.ring.push_back(Seg::line(qa, t.pa, "a"));
    return t;
}

struct Step {
    int edge;
    bool forward;
};

class Blender {
public:
    Blender(const Body& b, const Blend& how) : b_(b), how_(how), tree_(skin(b, 0)), around_(b.facesOfVertex()) {
        for (size_t i = 0; i < b.edges.size(); ++i) {
            const Edge& e = b.edges[i];
            if (e.ring) continue;
            at_[e.verts.front()].push_back(static_cast<int>(i));
            at_[e.verts.back()].push_back(static_cast<int>(i));
        }
    }

    Body run(const std::vector<int>& edges) {
        for (const int i : edges) {
            if (i < 0 || static_cast<size_t>(i) >= b_.edges.size()) fail("there is no edge " + std::to_string(i));
            const Edge& e = b_.edges[static_cast<size_t>(i)];
            if (e.smooth) continue;
            if (!e.exact) fail("an edge that is not exact has no exact fillet or chamfer");
            chosen_.insert(i);
        }
        if (chosen_.empty()) fail("there is no sharp edge among those given");
        if (how_.onward) spread();
        findCorners();
        rollOthers();
        for (const int i : chosen_) check(i);
        std::set<int> left = chosen_;
        while (!left.empty()) {
            std::vector<Step> chain{{*left.begin(), true}};
            left.erase(left.begin());
            bool closed = b_.edges[static_cast<size_t>(chain[0].edge)].ring;
            while (!closed) {
                Step n{};
                if (!next(chain.back(), n)) break;
                if (n.edge == chain[0].edge) {
                    closed = true;
                    break;
                }
                if (!left.erase(n.edge)) break;
                chain.push_back(n);
            }
            while (!closed) {
                Step n{};
                if (!next({chain[0].edge, !chain[0].forward}, n) || !left.erase(n.edge)) break;
                chain.insert(chain.begin(), {n.edge, !n.forward});
            }
            makeOrRoll(chain, closed);
        }
        Body r = b_;
        if (!cut_.empty()) r = combine(r, unite(cut_), Op::Subtract);
        if (!fill_.empty()) r = combine(r, unite(fill_), Op::Add);
        return r;
    }

private:
    const Edge& edge(int i) const { return b_.edges[static_cast<size_t>(i)]; }
    uint32_t last(const Step& s) const { return s.forward ? edge(s.edge).verts.back() : edge(s.edge).verts.front(); }
    V3 wayAt(const Step& s, double t) const {  // t along the step
        return edge(s.edge).along(s.forward ? t : 1 - t) * (s.forward ? 1.0 : -1.0);
    }
    Cross crossing(const Step& s, double t) const { return crossAt(b_, edge(s.edge), s.forward, s.forward ? t : 1 - t); }

    // Edges that go on from a chosen one without a corner are chosen too.
    void spread() {
        std::vector<int> todo(chosen_.begin(), chosen_.end());
        while (!todo.empty()) {
            const int i = todo.back();
            todo.pop_back();
            if (edge(i).ring) continue;
            for (const bool fwd : {true, false}) {
                const Step s{i, fwd};
                const uint32_t v = last(s);
                const V3 d = wayAt(s, 1);
                for (const int j : at_[v]) {
                    if (j == i || edge(j).smooth || chosen_.count(j) || edge(j).convex != edge(i).convex) continue;
                    const Step n{j, edge(j).verts.front() == v};
                    if (dot(d, wayAt(n, 0)) < 1 - 1e-6) continue;
                    chosen_.insert(j);
                    todo.push_back(j);
                }
            }
        }
    }

    // Of the edges, the one that goes on smoothly from a step.
    bool smoothNext(const Step& s, const std::set<int>& among, Step& out) const {
        if (edge(s.edge).ring) return false;
        const uint32_t v = last(s);
        const V3 d = wayAt(s, 1);
        for (const int j : at_.at(v)) {
            if (j == s.edge || !among.count(j) || edge(j).convex != edge(s.edge).convex) continue;
            out = {j, edge(j).verts.front() == v};
            if (dot(d, wayAt(out, 0)) > 1 - 1e-6) return true;
        }
        return false;
    }

    void roll(const std::vector<Step>& chain, bool closed) {
        std::vector<RollStep> steps;
        for (const Step& s : chain) steps.push_back({s.edge, s.forward});
        (edge(chain[0].edge).convex ? cut_ : fill_).push_back(rollTool(b_, tree_, around_, steps, closed, how_));
    }

    // Edges whose blend is no plane, cylinder, cone, torus or ball are rolled, and
    // with them those that they go on into.
    void rollOthers() {
        std::set<int> left;
        for (const int i : chosen_)
            if (!exactAt(i)) left.insert(i);
        std::vector<int> todo(left.begin(), left.end());
        while (!todo.empty()) {
            const int i = todo.back();
            todo.pop_back();
            for (const bool fwd : {true, false}) {
                Step n{};
                if (smoothNext({i, fwd}, chosen_, n) && left.insert(n.edge).second) todo.push_back(n.edge);
            }
        }
        for (const int i : left) chosen_.erase(i);
        while (!left.empty()) {
            std::vector<Step> chain{{*left.begin(), true}};
            left.erase(left.begin());
            bool closed = edge(chain[0].edge).ring;
            Step n{};
            while (!closed && smoothNext(chain.back(), left, n)) left.erase(n.edge), chain.push_back(n);
            // Come round to where it began?
            if (!closed && chain.size() > 1) closed = smoothNext(chain.back(), {chain[0].edge}, n) && n.forward == chain[0].forward;
            while (!closed && smoothNext({chain[0].edge, !chain[0].forward}, left, n)) left.erase(n.edge), chain.insert(chain.begin(), {n.edge, !n.forward});
            roll(chain, closed);
        }
    }

    // A chain whose ends the exact pieces do not manage may still be rolled.
    void makeOrRoll(const std::vector<Step>& chain, bool closed) {
        try {
            make(chain, closed);
        } catch (const std::runtime_error& e) {
            const std::string why = e.what();
            for (size_t i = 0; i < chain.size(); ++i) {
                Step n{};
                const bool corner = corners_.count(last(chain[i])) || corners_.count(last({chain[i].edge, !chain[i].forward}));
                const bool goes = i + 1 == chain.size() || (smoothNext(chain[i], {chain[i + 1].edge}, n) && n.forward == chain[i + 1].forward);
                if (corner || !goes) fail(why);
            }
            try {
                roll(chain, closed);
            } catch (const std::runtime_error&) {
                fail(why);
            }
        }
    }

    // Does the blend end on the faces, rather than past them?
    void check(int i) {
        const Edge& e = edge(i);
        const Cross x = crossAt(b_, e, true, 0.5);
        const Tool t = toolAt(b_, e, x, how_, true);
        for (const auto& [p, f] : {std::pair{t.pa, x.a}, std::pair{t.pb, x.b}}) {
            const double bend = b_.faces[static_cast<size_t>(f)].s->bend();
            const double room = 2e-3 * t.size + (std::isfinite(bend) ? 2e-3 * bend : 0) + 10 * b_.tol;
            if (tree_.nearest(x.f.at(p.x, p.y), room).tri == ~0u)
                fail((how_.round ? "a fillet of radius " + std::to_string(how_.r) : std::string("the chamfer")) + " runs off " + named(b_, f) + ": take a smaller one");
        }
    }

    // The middle of the ball that touches the three faces at a corner.
    bool ballAt(uint32_t v, bool out, V3& c) const {
        const double to = out ? -how_.r : how_.r;
        const V3 at = b_.x[v];
        LeastStep first;
        for (const uint32_t f : around_[v]) first.row(b_.faces[f].out(at), -to);
        c = at + first.solve();
        for (int i = 0; i < 60; ++i) {
            LeastStep s;
            double worst = 0;
            for (const uint32_t f : around_[v]) {
                const Face& g = b_.faces[f];
                V3 n;
                const double d = g.s->distance(c, &n) * g.sense - to;
                worst = std::max(worst, std::abs(d));
                s.row(n * static_cast<double>(g.sense), d);
            }
            if (worst < 1e-12 * (1 + how_.r + len(c))) break;
            const V3 step = s.solve();
            if (!finite(step)) return false;
            c += step;
        }
        for (const uint32_t f : around_[v])
            if (!(std::abs(b_.faces[f].s->distance(c) * b_.faces[f].sense - to) < 1e-7)) return false;
        return len(c - at) < 30 * how_.r;
    }

    // Three edges of flat faces, all hollow or all proud, end in a ball.
    void findCorners() {
        if (!how_.round) return;
        for (const auto& [v, on] : at_) {
            std::vector<int> mine;
            for (const int i : on)
                if (chosen_.count(i)) mine.push_back(i);
            if (mine.size() < 3) continue;
            const auto& faces = around_[v];
            const bool out = edge(mine[0]).convex;
            bool good = mine.size() == 3 && faces.size() == 3;
            for (const int i : mine) good = good && edge(i).convex == out && exactAt(i);
            for (const uint32_t f : faces) good = good && b_.faces[f].s->flat();
            V3 c;
            if (!good || !ballAt(v, out, c)) fail("the fillets meet at a corner that has no ball: only three edges of three flat faces, all proud or all hollow, do. Fillet some of the edges first");
            corners_[v] = c;
        }
    }
    // Is the edge's blend a plane, cylinder, cone, torus or ball?
    bool exactAt(int i) const {
        try {
            crossAt(b_, edge(i), true, 0.5);
            crossAt(b_, edge(i), true, 0);
            return true;
        } catch (const std::runtime_error&) {
            return false;
        }
    }
    // How far about a round leg's axis it is from its end `at` to beside a ball's middle.
    static double turnTo(const Leg& l, V3 at, V3 c) {
        const V3 a = at - l.o, b = c - l.o, u = a - l.axis * dot(a, l.axis), w = b - l.axis * dot(b, l.axis);
        if (len(u) < kTol || len(w) < kTol) fail("a fillet at a corner is as large as the round edge that ends there");
        return std::atan2(dot(cross3(u, w), l.axis), dot(u, w));
    }

    // The step that this one goes on into: smoothly, or round a mitred corner.
    bool next(const Step& s, Step& out) const {
        if (edge(s.edge).ring) return false;
        const uint32_t v = last(s);
        if (corners_.count(v)) return false;
        int other = -1, n = 0;
        for (const int j : at_.at(v))
            if (j != s.edge && chosen_.count(j)) other = j, ++n;
        if (n != 1) return false;
        out = {other, edge(other).verts.front() == v};
        if (edge(other).convex != edge(s.edge).convex) return false;
        const Cross a = crossing(s, 1), b = crossing(out, 0);
        const bool smooth = dot(a.f.z, b.f.z) > 1 - 1e-9;
        if (!smooth) {
            if (edge(other).c.kind != CurveKind::Line || edge(s.edge).c.kind != CurveKind::Line) return false;
            // About a corner only with one flat face to the same side of both.
            if (a.a != b.a && a.b != b.b) return false;
        }
        const Tool p = toolAt(b_, edge(s.edge), a, how_, s.forward), q = toolAt(b_, edge(other), b, how_, out.forward);
        if (len(p.pa - q.pa) > 1e-6 || len(p.pb - q.pb) > 1e-6 || len(p.corner - q.corner) > 1e-6) return false;
        // The outline as it arrives must be the one that leaves.
        V3 x = a.f.x;
        const V3 k = cross3(a.f.z, b.f.z);
        if (len(k) > 1e-12) x = turned(x, norm(k), std::atan2(len(k), dot(a.f.z, b.f.z)));
        return len(x - b.f.x) < 1e-6;
    }
    static V3 cross3(V3 a, V3 b) { return bro::cad::cross(a, b); }

    Leg legOf(const Step& s) const {
        const Edge& e = edge(s.edge);
        const V3 a = e.at(s.forward ? 0 : 1), z = e.at(s.forward ? 1 : 0);
        if (e.c.kind == CurveKind::Line) return Leg::line(a, z);
        return Leg::turn(a, e.c.f.o, e.c.f.z, (e.t1 - e.t0) * (s.forward ? 1 : -1));
    }

    // How an open chain ends at a vertex, going `way` out of the edge: how far to
    // go on (or back), and in what plane to stop.
    struct End {
        double by = 0;
        bool plane = false;
        V3 n;
    };
    End endAt(uint32_t v, V3 way, const Cross& x, const Tool& t, bool straight) const {
        End r;
        const V3 at = b_.x[v];
        if (const auto c = corners_.find(v); c != corners_.end()) {
            r.by = dot(c->second - at, way);
            return r;
        }
        const Face* third = nullptr;
        double best = 0;
        bool bent = false;
        for (const uint32_t f : around_[v]) {
            if (static_cast<int>(f) == x.a || static_cast<int>(f) == x.b) continue;
            const Face& g = b_.faces[f];
            if (!g.s->flat()) {
                bent = true;
                continue;
            }
            const double k = std::abs(dot(g.s->f.z, way));
            if (k > best) best = k, third = &g;
        }
        const V3 na = b_.faces[static_cast<size_t>(x.a)].out(at), nb = b_.faces[static_cast<size_t>(x.b)].out(at);
        const V3 ahead = at + way * (0.02 * t.size) - norm(na + nb) * (0.01 * t.size);
        if (x.convex && !tree_.inside(ahead)) {
            double far = bent || !third ? 1.5 * t.size : 0;
            if (third) {
                const V3 n = third->out(at);
                const double k = dot(way, n);
                if (k < 0.05) far = 3 * t.size;
                else
                    for (const V2& p : {t.pa, t.pb, t.corner}) far = std::max(far, -dot(x.f.dir(p.x, p.y), n) / k);
            }
            r.by = std::min(far, 6 * t.size) + 0.3 * t.size;
            return r;
        }
        if (!third || best < 0.05) fail("a filleted or chamfered edge ends at a face that is not flat or does not cross it, which is not made here");
        if (!straight && best < 1 - 1e-9) fail("a round edge ends at a face that is not square to it, which is not made here");
        r.plane = straight;
        r.n = third->s->f.z;
        return r;
    }

    void make(std::vector<Step> chain, bool closed) {
        const Step& s0 = chain.front();
        const Cross x = crossing(s0, 0);
        const Tool t = toolAt(b_, edge(s0.edge), x, how_, s0.forward);
        std::vector<Leg> path;
        for (const Step& s : chain) path.push_back(legOf(s));
        Frame f = x.f;
        End e0, e1;
        if (!closed) {
            const Step& sn = chain.back();
            const Cross y = crossing(sn, 1);
            e0 = endAt(last({s0.edge, !s0.forward}), -x.f.z, x, t, !path.front().arc);
            e1 = endAt(last(sn), y.f.z, y, toolAt(b_, edge(sn.edge), y, how_, sn.forward), !path.back().arc);
            const auto stretch = [&](bool front, double by) {
                Leg& l = front ? path.front() : path.back();
                const auto corner = corners_.find(front ? last({s0.edge, !s0.forward}) : last(sn));
                if (l.arc && corner != corners_.end()) {
                    // It ends in the plane through the axis and the ball's middle.
                    const double turn = turnTo(l, front ? l.a : l.b, corner->second), angle = front ? l.angle - turn : l.angle + turn;
                    if (!(angle * l.angle > 0) || std::abs(angle) * len(l.a - l.o) < 1e-6) fail("the fillets at two corners take more than the edge between them");
                    if (front) {
                        for (V3* d : {&f.x, &f.y, &f.z}) *d = turned(*d, l.axis, turn);
                        l = Leg::turn(turnedAbout(l.a, l.o, l.axis, turn), l.o, l.axis, angle);
                    } else {
                        l = Leg::turn(l.a, l.o, l.axis, angle);
                    }
                    return;
                }
                if (by == 0) return;
                const V3 d = front ? -l.startDir() : l.endDir();
                if (!l.arc) {
                    if (len(l.b - l.a) + by < 1e-6) fail("the fillets at two corners take more than the edge between them");
                    (front ? l.a : l.b) += d * by;
                } else {
                    const V3 p = front ? l.a : l.b;
                    if (front) path.insert(path.begin(), Leg::line(p + d * by, p));
                    else path.push_back(Leg::line(p, p + d * by));
                }
            };
            stretch(true, e0.by);
            stretch(false, e1.by);
            f.o += path.front().a - x.f.o;
        }
        Profile p;
        p.rings.push_back(t.ring);
        Body tool = sweep(std::move(p), f, path, e0.plane ? &e0.n : nullptr, e1.plane ? &e1.n : nullptr);
        dress(tool, chain, x.convex);
        (x.convex ? cut_ : fill_).push_back(std::move(tool));
        if (closed) return;
        for (const uint32_t v : {last({s0.edge, !s0.forward}), last(chain.back())})
            if (corners_.count(v) && balls_.insert(v).second) ball(v, x.convex, t.more);
    }

    // The tool's side walls stand on the lines where it touches the faces. What the
    // facets leave of a wall there is part of the face it stands on.
    void dress(Body& tool, const std::vector<Step>& chain, bool convex) const {
        std::vector<V3> mid(tool.faces.size());
        for (size_t i = 0; i < tool.tri.size(); ++i) mid[tool.of[i]] = tool.p[tool.tri[i][0]];
        for (size_t i = 0; i < tool.faces.size(); ++i) {
            Face& f = tool.faces[i];
            std::string tag = f.tags.empty() ? "" : f.tags.front();
            f.tags.clear();
            if (tag == ":side:fillet" || tag == ":side:chamfer") f.tags.push_back(tag.substr(5));
            if (tag != ":side:a" && tag != ":side:b") continue;
            double best = kInf;
            const Face* on = nullptr;
            for (const Step& s : chain) {
                const Edge& e = edge(s.edge);
                const double u = std::clamp(e.c.turns() ? turnFrom(e.c.nearest(mid[i]), e.t0 - 1e-6) : e.c.nearest(mid[i]), e.t0, e.t1), d = len(e.c.at(u) - mid[i]);
                if (d >= best) continue;
                best = d;
                on = &b_.faces[static_cast<size_t>((tag.back() == 'a') == s.forward ? e.f0 : e.f1)];
            }
            f.s = on->s;
            f.sense = convex ? -on->sense : on->sense;
        }
    }

    void ball(uint32_t v, bool convex, double more) {
        const V3 c = corners_.at(v), at = b_.x[v];
        const double out = convex ? 1 : -1;
        const auto& faces = around_[v];
        V3 n[3], s[3], q[3], far[3];
        for (size_t i = 0; i < 3; ++i) {
            n[i] = b_.faces[faces[i]].out(c);
            s[i] = c + n[i] * (out * how_.r);
        }
        // Beyond the faces, also where one of them bends away from the plane that it has where the ball touches.
        for (size_t i = 0; i < 3; ++i) more = std::max(more, 1.5 * std::abs(dot(at - s[i], n[i])));
        for (size_t i = 0; i < 3; ++i) q[i] = s[i] + n[i] * (out * more);
        LeastStep t;
        for (size_t i = 0; i < 3; ++i) t.row(n[i], -dot(q[i] - at, n[i]));
        const V3 tip = at + t.solve();
        for (size_t i = 0; i < 3; ++i) {
            // Across the edge between this face and the next, in the plane where that edge's fillet ends.
            const size_t j = (i + 1) % 3;
            const V3 d = norm(bro::cad::cross(n[i], n[j]));
            LeastStep k;
            k.row(n[i], -dot(q[i] - at, n[i]));
            k.row(n[j], -dot(q[j] - at, n[j]));
            k.row(d, -dot(c - at, d));
            far[i] = at + k.solve();
        }
        Maker m;
        uint32_t is[3], iq[3], ifar[3];
        for (size_t i = 0; i < 3; ++i) is[i] = m.vert(s[i]), iq[i] = m.vert(q[i]), ifar[i] = m.vert(far[i]);
        const uint32_t itip = m.vert(tip);
        const V3 centre = (c + tip) * 0.5;
        std::vector<uint32_t> rim;
        for (size_t i = 0; i < 3; ++i) {
            const size_t j = (i + 1) % 3;
            const V3 axis = norm(bro::cad::cross(s[i] - c, s[j] - c));
            const double a = std::atan2(len(bro::cad::cross(s[i] - c, s[j] - c)), dot(s[i] - c, s[j] - c));
            const int k = std::max(1, static_cast<int>(std::ceil(a / kStep - 1e-6)));
            std::vector<uint32_t> ring{is[i]};
            for (int l = 1; l < k; ++l) ring.push_back(m.vert(turnedAbout(s[i], c, axis, a * l / k)));
            rim.insert(rim.end(), ring.begin(), ring.end());
            ring.insert(ring.end(), {is[j], iq[j], ifar[i], iq[i]});
            V3 way = norm(bro::cad::cross(n[i], n[j]));
            if (dot(way, c - centre) < 0) way = -way;
            m.flat({ring}, way, m.face(Surface::plane(c, way), 1, ""));
        }
        for (size_t i = 0; i < 3; ++i) m.flat({{iq[i], ifar[i], itip, ifar[(i + 2) % 3]}}, n[i] * out, m.face(Surface::plane(q[i], n[i] * out), 1, ""));
        // The ball is outside what is cut off, and outside what is filled in.
        if (dot(bro::cad::cross(s[0] - c, s[1] - c), s[2] - c) > 0) std::reverse(rim.begin(), rim.end());
        const uint32_t f = m.face(Surface::sphere(c, how_.r), -1, ":fillet");
        std::vector<std::array<uint32_t, 3>> tri;
        meshFace(*m.b.faces[f].s, -1, {rim}, m.b.p, tri);
        for (const auto& k : tri) m.tri(k[0], k[1], k[2], f);
        (convex ? cut_ : fill_).push_back(m.done("fillet"));
    }

    const Body& b_;
    const Blend how_;
    Tree tree_;
    std::vector<std::vector<uint32_t>> around_;
    std::map<uint32_t, std::vector<int>> at_;
    std::set<int> chosen_;
    std::map<uint32_t, V3> corners_;
    std::set<uint32_t> balls_;
    std::vector<Body> cut_, fill_;
};

}  // namespace

Body blend(const Body& b, const std::vector<int>& edges, const Blend& how) {
    if (!(how.round ? how.r > kTol : how.d0 > kTol && how.d1 > kTol)) fail("a fillet or a chamfer needs a size above nothing");
    return Blender(b, how).run(edges);
}

}  // namespace bro::cad
