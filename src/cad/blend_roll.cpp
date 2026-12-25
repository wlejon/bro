// The ball rolled along an edge. At each place the ball's middle is found by steps
// (as far from both faces as its radius, and square to the edge), and with it where
// it touches. The arcs between the touching points are the rows of a spline surface,
// one for each edge of the chain, which goes on a little past the edge's ends.

#include "cad/blend_roll.h"

#include "cad/files.h"

namespace bro::cad {

namespace {

// The blend square to the edge at one place of it.
struct Slice {
    V3 q, t;            // on the edge, and the way along it
    V3 na, nb;          // the faces' ways out at the edge
    V3 c, pa, pb;       // the ball's middle, and where it touches
    V3 qa, qb, corner;  // beyond the faces
    double size = 0;

    double angle() const { return std::atan2(len(cross(pa - c, pb - c)), dot(pa - c, pb - c)); }
    // From one touching point to the other.
    V3 across(double k, bool round) const {
        if (!round) return lerp(pa, pb, k);
        return turnedAbout(pa, c, norm(cross(pa - c, pb - c)), angle() * k);
    }
    Slice shifted(V3 d) const {
        Slice s = *this;
        for (V3* p : {&s.q, &s.c, &s.pa, &s.pb, &s.qa, &s.qb, &s.corner}) *p += d;
        return s;
    }
};

// A stretch of one edge that gets a surface of its own.
struct Part {
    RollStep step;
    double u0 = 0, u1 = 1;
    int a = 0, b = 0;
    double w0 = 0, w1 = 0;     // the chamfer's widths on `a` and `b`
    std::vector<Slice> rows;   // along the edge
    std::vector<Slice> before, after;  // past its ends, the nearest first
    SurfacePtr surface;
    double off = 0;
};

class Roller {
public:
    Roller(const Body& b, const Tree& skin, const std::vector<std::vector<uint32_t>>& around, const Blend& how) : b_(b), skin_(skin), around_(around), how_(how) {}

    Body run(const std::vector<RollStep>& chain, bool closed) {
        out_ = edge(chain[0]).convex ? 1 : -1;
        for (const RollStep& s : chain) {
            const Edge& e = edge(s);
            if (!e.exact) fail("an edge that is not exact has no exact fillet or chamfer");
            Part p;
            p.step = s;
            p.a = s.forward ? e.f0 : e.f1;
            p.b = s.forward ? e.f1 : e.f0;
            p.w0 = s.forward ? how_.d0 : how_.d1;
            p.w1 = s.forward ? how_.d1 : how_.d0;
            // A ring is two halves, so that neither surface closes on itself.
            if (closed && chain.size() == 1) {
                p.u1 = 0.5;
                parts_.push_back(p);
                p.u0 = 0.5, p.u1 = 1;
            }
            parts_.push_back(p);
        }
        Stop first, last;
        if (!closed) {
            const Part &p = parts_.front(), &z = parts_.back();
            const Slice s = at(p, 0), e = at(z, 1);
            first = stopAt(vertex(p.step, false), -s.t, s, p, chain);
            last = stopAt(vertex(z.step, true), e.t, e, z, chain);
        }
        for (size_t i = 0; i < parts_.size(); ++i) {
            const bool begins = !closed && i == 0, ends = !closed && i + 1 == parts_.size();
            lay(parts_[i], begins ? first.by : 0, ends ? last.by : 0);
        }
        Body tool = build(closed);
        const auto trim = [&](const Stop& s) {
            if (!s.cut) return;
            Cutting c = cutBy(tool, s.o, s.n);
            if (c.rest.tri.empty()) fail("the fillet or chamfer is all beyond the face that its edge ends at");
            const double tol = tool.tol;
            tool = std::move(c.rest);
            tool.tol = tol;
        };
        trim(first);
        trim(last);
        return tool;
    }

private:
    struct Stop {
        double by = 0;     // how far to go on past the edge's end
        bool cut = false;  // then cut off at a face
        V3 o, n;
    };

    const Edge& edge(const RollStep& s) const { return b_.edges[static_cast<size_t>(s.edge)]; }
    const Face& face(int i) const { return b_.faces[static_cast<size_t>(i)]; }
    uint32_t vertex(const RollStep& s, bool end) const { return s.forward == end ? edge(s).verts.back() : edge(s).verts.front(); }
    std::string called(int i) const { return std::string("a ") + face(i).s->name() + " face" + (face(i).tags.empty() ? "" : " (" + face(i).tags.front() + ")"); }

    static double away(const Face& f, V3 p, V3& n) {
        const double d = f.s->distance(p, &n) * f.sense;
        n = n * f.sense;
        return d;
    }

    // The way from the edge a chamfer goes on a face: a point of it `w` away.
    V3 stepped(const Face& f, V3 q, V3 t, V3 in, double w) const {
        V3 p = q + in * w;
        for (int i = 0; i < 40; ++i) {
            LeastStep s;
            V3 n;
            const double d = away(f, p, n);
            s.row(n, d);
            s.row(t, dot(p - q, t));
            const V3 k = p - q;
            s.row(norm(k), len(k) - w);
            const V3 by = s.solve();
            if (!finite(by)) break;
            p += by;
            if (len(by) < 1e-13 * (1 + w)) break;
        }
        V3 n;
        if (std::abs(away(f, p, n)) > 1e-7 * (1 + w) || std::abs(len(p - q) - w) > 1e-6 * (1 + w) || dot(p - q, in) <= 0) fail("a chamfer of " + std::to_string(w) + " does not fit its edge");
        return p;
    }

    Slice slice(V3 q, V3 t, const Part& p) const {
        const Face &fa = face(p.a), &fb = face(p.b);
        Slice s;
        s.q = q;
        s.t = t;
        s.na = fa.out(q);
        s.nb = fb.out(q);
        if (len(cross(s.na, s.nb)) < 0.03) fail("the faces go on into each other somewhere along the edge between " + called(p.a) + " and " + called(p.b) + ", so it has no fillet or chamfer all along");
        V3 ma, mb;
        if (how_.round) {
            LeastStep k;
            k.row(s.na, out_ * how_.r);
            k.row(s.nb, out_ * how_.r);
            k.row(t, 0);
            s.c = q + k.solve();
            double worst = kInf;
            for (int i = 0; i < 60; ++i) {
                const double da = away(fa, s.c, ma) + out_ * how_.r, db = away(fb, s.c, mb) + out_ * how_.r, dt = dot(s.c - q, t);
                worst = std::max({std::abs(da), std::abs(db), std::abs(dt)});
                if (worst < 1e-12 * (1 + how_.r)) break;
                LeastStep n;
                n.row(ma, da);
                n.row(mb, db);
                n.row(t, dt);
                const V3 by = n.solve();
                if (!finite(by)) break;
                s.c += by;
            }
            if (!(worst < 1e-7 * (1 + how_.r)) || len(s.c - q) > 60 * how_.r) fail("a radius of " + std::to_string(how_.r) + " does not fit the edge between " + called(p.a) + " and " + called(p.b));
            s.pa = s.c + ma * (out_ * how_.r);
            s.pb = s.c + mb * (out_ * how_.r);
        } else {
            // The one face lies to the left of the way along, the other to the right.
            s.pa = stepped(fa, q, t, cross(s.na, t), p.w0);
            s.pb = stepped(fb, q, t, cross(t, s.nb), p.w1);
            away(fa, s.pa, ma);
            away(fb, s.pb, mb);
            s.c = q;
        }
        s.size = std::max(len(s.pa - q), len(s.pb - q));
        // Beyond the faces by more than they bulge between the edge and there.
        const auto sag = [&](V3 e, V3 n0, V3 n1) { return std::abs(dot(e - q, n0)) + std::abs(dot(e - q, n1)); };
        const double more = 0.05 * s.size + sag(s.pa, s.na, ma) + sag(s.pb, s.nb, mb);
        LeastStep k;
        k.row(s.na, -out_ * more);
        k.row(s.nb, -out_ * more);
        k.row(t, 0);
        s.corner = q + k.solve();
        s.qa = s.pa + ma * (out_ * more);
        s.qb = s.pb + mb * (out_ * more);
        return s;
    }

    // `u` from 0 to 1 along the step.
    Slice at(const Part& p, double u) const {
        const Edge& e = edge(p.step);
        const double k = p.step.forward ? u : 1 - u;
        return slice(e.at(k), e.along(k) * (p.step.forward ? 1.0 : -1.0), p);
    }

    // On past an end, where both surfaces go on; straight on where they do not.
    Slice onward(const Slice& s, double by, const Part& p) const {
        const V3 to = s.q + s.t * by;
        V3 q = to;
        const Surface &sa = *face(p.a).s, &sb = *face(p.b).s;
        try {
            if (settle({&sa, &sb}, q) < 1e-7 && len(q - to) < 0.5 * std::abs(by)) {
                V3 t = norm(cross(face(p.a).out(q), face(p.b).out(q)));
                if (dot(t, s.t) < 0) t = -t;
                if (dot(t, s.t) > 0.5) return slice(q, t, p);
            }
        } catch (const std::runtime_error&) {
        }
        return s.shifted(s.t * by);
    }

    Stop stopAt(uint32_t v, V3 way, const Slice& s, const Part& p, const std::vector<RollStep>& chain) const {
        const V3 o = b_.x[v];
        const Face* third = nullptr;
        double best = 0;
        for (const uint32_t f : around_[v]) {
            if (static_cast<int>(f) == p.a || static_cast<int>(f) == p.b || !b_.faces[f].s->flat()) continue;
            const double k = std::abs(dot(b_.faces[f].s->f.z, way));
            if (k > best) best = k, third = &b_.faces[f];
        }
        Stop r;
        const double most = 6 * s.size;
        const auto reach = [&](V3 n, double k) {
            double far = 0;
            for (const V3& e : {s.pa, s.pb, s.corner}) far = std::max(far, -dot(e - o, n) / k);
            return std::min(far, most) + 0.3 * s.size;
        };
        if (out_ > 0 && !skin_.inside(o + way * (0.02 * s.size) - norm(s.na + s.nb) * (0.01 * s.size))) {
            r.by = 1.8 * s.size;
            if (third && best > 0.05) {
                const V3 n = third->out(o);
                r.by = dot(way, n) > 0.05 ? std::max(reach(n, dot(way, n)), 0.3 * s.size) : 3 * s.size;
            }
            return r;
        }
        if (!third || best < 0.05) fail("an edge that is filleted or chamfered ends at a face that is not flat or does not cross it, which is not made here");
        r.cut = true;
        r.o = o;
        r.n = dot(third->s->f.z, way) > 0 ? third->s->f.z : -third->s->f.z;
        r.by = reach(r.n, dot(way, r.n));
        for (const RollStep& k : chain)
            for (const uint32_t w : edge(k).verts)
                if (dot(b_.x[w] - o, r.n) > 1e-4 * s.size + 10 * b_.tol) fail("an edge that is filleted or chamfered goes past the face it ends at, which is not made here");
        return r;
    }

    void lay(Part& p, double before, double after) {
        const Edge& e = edge(p.step);
        const double share = p.u1 - p.u0;
        size_t n = std::clamp<size_t>(static_cast<size_t>(static_cast<double>(e.verts.size()) * share), 8, 48);
        const double good = std::max(1e-5, 2e-7 * b_.scale());
        for (;; n *= 2) {
            p.rows.clear();
            const auto u = [&](double i) { return p.u0 + share * i / static_cast<double>(n); };
            for (size_t i = 0; i <= n; ++i) p.rows.push_back(at(p, u(static_cast<double>(i))));
            const double gap = std::max(e.length() * share / static_cast<double>(n), 1e-3 * p.rows[0].size);
            extend(p, true, before, gap);
            extend(p, false, after, gap);
            surface(p);
            // Off by how much half way between the rows?
            p.off = 0;
            for (size_t i = 0; i < n; ++i) {
                const Slice s = at(p, u(static_cast<double>(i) + 0.5));
                for (const double k : {0.0, 0.3, 0.75, 1.0}) p.off = std::max(p.off, std::abs(p.surface->distance(s.across(k, how_.round))));
            }
            if (p.off < good || n >= 96) break;
        }
        if (p.off > 2e-3 * p.rows[0].size) fail("the edge between " + called(p.a) + " and " + called(p.b) + " bends too tightly for a fillet or chamfer of this size: its surface would be " + std::to_string(p.off) + " off");
        for (size_t i = 0; i < p.rows.size(); i += std::max<size_t>(1, n / 4))
            for (const auto& [q, f] : {std::pair{p.rows[i].pa, p.a}, std::pair{p.rows[i].pb, p.b}}) {
                const double bend = face(f).s->bend(), size = p.rows[i].size;
                if (skin_.nearest(q, 2e-3 * size + (std::isfinite(bend) ? 2e-3 * bend : 0) + 10 * b_.tol).tri == ~0u)
                    fail((how_.round ? "a fillet of radius " + std::to_string(how_.r) : std::string("the chamfer")) + " runs off " + called(f) + ": take a smaller one");
            }
    }

    // Rows past an end: as far as the solid needs, else two for the surface alone.
    void extend(Part& p, bool front, double by, double gap) const {
        std::vector<Slice>& to = front ? p.before : p.after;
        to.clear();
        const size_t n = by > 0 ? std::clamp<size_t>(static_cast<size_t>(std::ceil(by / gap)), 3, 12) : 2;
        const double step = (by > 0 ? by / static_cast<double>(n) : gap) * (front ? -1 : 1);
        Slice s = front ? p.rows.front() : p.rows.back();
        for (size_t i = 0; i < n; ++i) to.push_back(s = onward(s, step, p));
    }

    size_t columns() const {
        if (!how_.round) return 2;
        double most = 0;
        for (const Part& p : parts_)
            for (const Slice& s : p.rows) most = std::max(most, s.angle());
        return std::max<size_t>(5, static_cast<size_t>(std::ceil(most / 0.12)) + 1);
    }

    void surface(Part& p) const {
        std::vector<const Slice*> all;
        for (size_t i = p.before.size(); i-- > 0;) all.push_back(&p.before[i]);
        for (const Slice& s : p.rows) all.push_back(&s);
        for (const Slice& s : p.after) all.push_back(&s);
        const size_t cols = how_.round ? 14 : 2;
        std::vector<double> us{0}, vs;
        for (size_t j = 0; j < cols; ++j) vs.push_back(static_cast<double>(j) / static_cast<double>(cols - 1));
        std::vector<V3> grid;
        for (size_t i = 0; i < all.size(); ++i) {
            if (i) us.push_back(us.back() + std::max(0.5 * (len(all[i]->pa - all[i - 1]->pa) + len(all[i]->pb - all[i - 1]->pb)), 1e-6));
            for (const double v : vs) grid.push_back(all[i]->across(v, how_.round));
        }
        p.surface = std::make_shared<const Surface>(Surface::nurbs(NurbsSurface::through(grid, all.size(), cols, us, vs)));
    }

    Body build(bool closed) {
        const size_t cols = columns(), round = cols + 3;
        Maker m;
        std::vector<uint32_t> first, before;
        const auto ring = [&](const Slice& s) {
            std::vector<uint32_t> r;
            for (size_t j = 0; j < cols; ++j) r.push_back(m.vert(s.across(static_cast<double>(j) / static_cast<double>(cols - 1), how_.round)));
            for (const V3& p : {s.qb, s.corner, s.qa}) r.push_back(m.vert(p));
            return r;
        };
        double off = 0;
        const Slice* end = nullptr;
        for (size_t i = 0; i < parts_.size(); ++i) {
            const Part& p = parts_[i];
            const Slice& mid = p.rows[p.rows.size() / 2];
            // Out of the tool: toward the ball's middle, or away from the corner.
            const V3 on = mid.across(0.5, how_.round), way = how_.round ? mid.c - on : on - mid.corner;
            const auto add = [&](SurfacePtr s, int sense, const char* tag) {
                Face f;
                f.s = std::move(s);
                f.sense = sense;
                if (*tag) f.tags.push_back(tag);
                m.b.faces.push_back(std::move(f));
                return static_cast<uint32_t>(m.b.faces.size() - 1);
            };
            const int flip = out_ > 0 ? -1 : 1;
            const uint32_t blend = add(p.surface, dot(p.surface->normal(on), way) > 0 ? 1 : -1, how_.round ? ":fillet" : ":chamfer");
            const uint32_t wa = add(face(p.a).s, face(p.a).sense * flip, ""), wb = add(face(p.b).s, face(p.b).sense * flip, "");
            const uint32_t fa = m.face(Surface::plane(mid.corner, mid.na * out_), 1, ""), fb = m.face(Surface::plane(mid.corner, mid.nb * out_), 1, "");
            off = std::max(off, p.off);
            const auto join = [&](const std::vector<uint32_t>& next) {
                for (size_t j = 0; j < round; ++j) {
                    const size_t k = (j + 1) % round;
                    m.quad(before[j], before[k], next[k], next[j], j + 1 < cols ? blend : j + 1 == cols ? wb : j == cols ? fb : j == cols + 1 ? fa : wa);
                }
                before = next;
            };
            std::vector<const Slice*> rows;
            if (!closed && i == 0)
                for (size_t k = p.before.size(); k-- > 0;) rows.push_back(&p.before[k]);
            for (const Slice& s : p.rows) rows.push_back(&s);
            if (!closed && i + 1 == parts_.size())
                for (const Slice& s : p.after) rows.push_back(&s);
            for (size_t k = 0; k < rows.size(); ++k) {
                if (i == 0 && k == 0) {
                    first = before = ring(*rows[0]);
                    continue;
                }
                if (k == 0) {
                    joined(*end, *rows[0], off);
                    continue;
                }
                if (closed && i + 1 == parts_.size() && k + 1 == rows.size()) {
                    joined(*rows[k], parts_[0].rows[0], off);
                    join(first);
                } else {
                    join(ring(*rows[k]));
                }
            }
            end = rows.back();
        }
        if (!closed) {
            const Slice &s = parts_.front().before.back(), &e = parts_.back().after.back();
            m.flat({first}, -s.t, m.face(Surface::plane(s.q, -s.t), 1, ""));
            m.flat({before}, e.t, m.face(Surface::plane(e.q, e.t), 1, ""));
        }
        // Rings that go clockwise, seen against the way along, have the outside inside.
        const Slice& s0 = parts_[0].rows[0];
        const std::vector<V3> loop{s0.pa, s0.across(0.5, how_.round), s0.pb, s0.qb, s0.corner, s0.qa};
        double area = 0;
        for (size_t i = 0; i < loop.size(); ++i) area += dot(cross(loop[i] - s0.corner, loop[(i + 1) % loop.size()] - s0.corner), s0.t);
        const size_t caps = closed ? 0 : 2;
        if (area < 0)
            for (size_t t = 0; t < m.b.tri.size(); ++t)
                if (m.b.of[t] + caps < m.b.faces.size()) std::swap(m.b.tri[t][1], m.b.tri[t][2]);
        m.b.tol = std::max(b_.tol, 4 * off);
        return m.done(how_.round ? "fillet" : "chamfer");
    }
    // Where two edges of the chain meet, the ball is in one place for both.
    static void joined(const Slice& a, const Slice& b, double& off) {
        const double d = std::max({len(a.pa - b.pa), len(a.pb - b.pb), len(a.c - b.c)});
        if (d > 1e-3 * a.size) fail("the fillet or chamfer jumps where one edge goes on into the next; do them one at a time, with chain: false");
        off = std::max(off, d);
    }

    const Body& b_;
    const Tree& skin_;
    const std::vector<std::vector<uint32_t>>& around_;
    const Blend how_;
    double out_ = 1;
    std::vector<Part> parts_;
};

}  // namespace

Body rollTool(const Body& b, const Tree& skin, const std::vector<std::vector<uint32_t>>& around, const std::vector<RollStep>& chain, bool closed, const Blend& how) {
    if (chain.empty()) fail("there is no edge to fillet or chamfer");
    return Roller(b, skin, around, how).run(chain, closed);
}

}  // namespace bro::cad
