// The cutting of polygons on the sphere follows d3-geo's (Mike Bostock, ISC
// licence): lines are cut first, and a polygon's pieces are then joined along the
// edge of the map in the order they meet it.

#include "geo/path.h"

#include "geo/box_clip.h"

#include <algorithm>
#include <memory>

namespace bro::geo {

namespace {

constexpr double kEps = 1e-6, kTau = 2 * kPi, kHalf = kPi / 2;

struct Pm {  // radians, and a mark on points where a cut only touches the edge
    double x = 0, y = 0;
    int m = 0;
};
bool same(const Pm& a, const Pm& b) { return std::fabs(a.x - b.x) < kEps && std::fabs(a.y - b.y) < kEps; }

struct V3 {
    double x, y, z;
};
V3 cartesian(double l, double p) { return {std::cos(p) * std::cos(l), std::cos(p) * std::sin(l), std::sin(p)}; }
Pm spherical(V3 v) { return {std::atan2(v.y, v.x), std::asin(std::clamp(v.z, -1.0, 1.0)), 0}; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 unit(V3 v) {
    const double k = std::sqrt(dot(v, v));
    return k > 0 ? V3{v.x / k, v.y / k, v.z / k} : v;
}

struct Sink {
    virtual ~Sink() = default;
    virtual void point(double x, double y, int m = 0) = 0;
    virtual void start() = 0;
    virtual void end() = 0;
};

// ---- to the screen ------------------------------------------------------------------

// The way between two points drawn as finely as its bend asks for.
class Bender final : public Sink {
public:
    Bender(const Projection& p, const DrawOptions& o, Paths& out) : p_(p), o_(o), out_(out) {
        if (!o.view.empty()) {
            const double pad = 32 + 0.05 * std::max(o.view.x1 - o.view.x0, o.view.y1 - o.view.y0);
            view_ = {o.view.x0 - pad, o.view.y0 - pad, o.view.x1 + pad, o.view.y1 + pad};
        }
    }
    bool ring = false;

    void start() override {
        run_.clear();
        any_ = false;
    }
    void point(double l, double p, int) override {
        const Stop s = stop(l, p);
        if (any_) bend(last_, s, 16);
        else first_ = s;
        put(s.at);
        last_ = s;
        any_ = true;
    }
    void end() override {
        if (ring && any_) bend(last_, first_, 16);
        flush();
    }
    void flush() {
        any_ = false;
        if (run_.empty()) return;
        if (!(run_.back() == final_)) run_.push_back(final_);
        const Paths::Kind kind = ring ? Paths::Ring : Paths::Line;
        const auto keep = [&](const std::vector<Pt>& r) {
            if (r.size() < (ring ? 3u : 2u)) return;
            out_.pts.insert(out_.pts.end(), r.begin(), r.end());
            out_.close(kind);
        };
        if (view_.empty()) keep(run_);
        else {
            Box b;
            for (const Pt& p : run_) b.add(p);
            if (b.x0 >= view_.x0 && b.x1 <= view_.x1 && b.y0 >= view_.y0 && b.y1 <= view_.y1) keep(run_);
            else if (!b.meets(view_)) return;
            else if (ring) clipRing(run_, view_), keep(run_);
            else clipLine(run_, view_, keep);
        }
    }
    void put(Pt p) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) return;
        final_ = p;
        if (!run_.empty() && std::fabs(p.x - run_.back().x) < o_.detail && std::fabs(p.y - run_.back().y) < o_.detail) return;
        run_.push_back(p);
    }
    void plane(std::span<const Pt> pts, bool closed) {
        ring = closed;
        start();
        for (const Pt& q : pts) put(p_.forward(q)), any_ = !run_.empty();
        flush();
    }
    bool shows(Pt p) const { return std::isfinite(p.x) && (view_.empty() || view_.holds(p)); }

private:
    struct Stop {
        Pt at;
        double l;
        V3 v;
    };
    Stop stop(double l, double p) const { return {p_.screen(l, p), l, cartesian(l, p)}; }

    void bend(const Stop& a, const Stop& b, int depth) {
        const double dx = b.at.x - a.at.x, dy = b.at.y - a.at.y, d2 = dx * dx + dy * dy;
        if (!(d2 > 4 * kNear) || !depth) return;
        // Both off the same side of the view: how it bends there is not seen.
        if (!view_.empty() && d2 < 1e10 &&
            ((a.at.x < view_.x0 && b.at.x < view_.x0) || (a.at.x > view_.x1 && b.at.x > view_.x1) || (a.at.y < view_.y0 && b.at.y < view_.y0) ||
             (a.at.y > view_.y1 && b.at.y > view_.y1)) && depth < 12) return;
        const V3 v = unit({a.v.x + b.v.x, a.v.y + b.v.y, a.v.z + b.v.z});
        const double p = std::asin(std::clamp(v.z, -1.0, 1.0));
        const double l = std::fabs(std::fabs(v.z) - 1) < kEps || std::fabs(a.l - b.l) < kEps ? (a.l + b.l) / 2 : std::atan2(v.y, v.x);
        const Stop m{p_.screen(l, p), l, v};
        const double ex = m.at.x - a.at.x, ey = m.at.y - a.at.y, off = dy * ex - dx * ey;
        if (off * off / d2 > kNear || std::fabs((dx * ex + dy * ey) / d2 - 0.5) > 0.3 || dot(a.v, b.v) < 0.8660254037844386) {
            bend(a, m, depth - 1);
            put(m.at);
            bend(m, b, depth - 1);
        }
    }

    static constexpr double kNear = 0.25;  // half a pixel, squared
    const Projection& p_;
    const DrawOptions& o_;
    Paths& out_;
    Box view_;
    std::vector<Pt> run_;
    Pt final_;
    Stop first_{}, last_{};
    bool any_ = false;
};

// ---- cutting ------------------------------------------------------------------------

using Segment = std::vector<Pm>;

struct Buffer final : Sink {
    std::vector<Segment> lines;
    void start() override { lines.emplace_back(); }
    void point(double x, double y, int m) override { lines.back().push_back({x, y, m}); }
    void end() override {}
};

// A line cut at the map's edge. After it, `clean` has 1 when it was not cut, and 2
// when its first and last pieces are one.
struct Cutter : Sink {
    Sink* to = nullptr;
    virtual int clean() const = 0;
    /// Along the edge from one point to another, or all around with none.
    virtual void along(const Pm* from, const Pm* till, int direction, Sink& s) const = 0;
    virtual Pm corner() const = 0;  // a point at the edge
};

struct Meridian final : Cutter {
    double l0 = kNaN, p0 = kNaN, s0 = kNaN;
    int whole = 1;

    void start() override {
        to->start();
        whole = 1;
    }
    void point(double l1, double p1, int) override {
        const double s1 = l1 > 0 ? kPi : -kPi, delta = std::fabs(l1 - l0);
        if (std::fabs(delta - kPi) < kEps) {  // over a pole
            p0 = (p0 + p1) / 2 > 0 ? kHalf : -kHalf;
            to->point(l0, p0);
            cut(s1);
            to->point(l1, p0);
        } else if (s0 != s1 && delta >= kPi) {
            if (std::fabs(l0 - s0) < kEps) l0 -= s0 * kEps;
            if (std::fabs(l1 - s1) < kEps) l1 -= s1 * kEps;
            const double sine = std::sin(l0 - l1);
            p0 = std::fabs(sine) > kEps
                     ? std::atan((std::sin(p0) * std::cos(p1) * std::sin(l1) - std::sin(p1) * std::cos(p0) * std::sin(l0)) / (std::cos(p0) * std::cos(p1) * sine))
                     : (p0 + p1) / 2;
            cut(s1);
        }
        to->point(l0 = l1, p0 = p1);
        s0 = s1;
    }
    void end() override {
        to->end();
        l0 = p0 = s0 = kNaN;
    }
    int clean() const override { return 2 - whole; }
    void along(const Pm* from, const Pm* till, int direction, Sink& s) const override {
        if (!from) {
            const double p = direction * kHalf;
            const Pt around[] = {{-kPi, p}, {0, p}, {kPi, p}, {kPi, 0}, {kPi, -p}, {0, -p}, {-kPi, -p}, {-kPi, 0}, {-kPi, p}};
            for (const Pt& q : around) s.point(q.x, q.y);
        } else if (std::fabs(from->x - till->x) > kEps) {
            const double l = from->x < till->x ? kPi : -kPi, p = direction * l / 2;
            s.point(-l, p);
            s.point(0, p);
            s.point(l, p);
        } else s.point(till->x, till->y);
    }
    Pm corner() const override { return {-kPi, -kHalf}; }

private:
    void cut(double s1) {
        to->point(s0, p0);
        to->end();
        to->start();
        to->point(s1, p0);
        whole = 0;
    }
};

struct Horizon final : Cutter {
    explicit Horizon(double radius) : r(radius), cr(std::cos(radius)), small(cr > 0), notHalf(std::fabs(cr) > kEps) {}
    double r, cr;
    bool small, notHalf;
    Pm last{};
    bool any = false, v0 = false, v00 = false;
    int c0 = 0, whole = 1;

    bool sees(double l, double p) const { return std::cos(l) * std::cos(p) > cr; }
    int code(double l, double p) const {
        const double e = small ? r : kPi - r;
        return (l < -e ? 1 : l > e ? 2 : 0) | (p < -e ? 4 : p > e ? 8 : 0);
    }
    /// Where the way from `a` to `b` meets the horizon; with `other`, only when it
    /// does so twice between them.
    bool meet(const Pm& a, const Pm& b, Pm& q, Pm* other = nullptr) const {
        const V3 n = cross(cartesian(a.x, a.y), cartesian(b.x, b.y));
        const double nn = dot(n, n), det = nn - n.x * n.x;
        if (!(det > 0)) {
            q = a;
            return !other;
        }
        const double c1 = cr * nn / det, c2 = -cr * n.x / det;
        const V3 u{0, -n.z, n.y}, A{c1 + n.x * c2, n.y * c2, n.z * c2};
        const double w = dot(A, u), uu = dot(u, u), t2 = w * w - uu * (dot(A, A) - 1);
        if (t2 < 0) return false;
        const double t = std::sqrt(t2);
        const auto at = [&](double k) { return spherical({A.x + u.x * k, A.y + u.y * k, A.z + u.z * k}); };
        q = at((-w - t) / uu);
        if (!other) return true;
        double la = a.x, lb = b.x, pa = a.y, pb = b.y;
        if (lb < la) std::swap(la, lb);
        const double delta = lb - la;
        const bool polar = std::fabs(delta - kPi) < kEps, meridian = polar || delta < kEps;
        if (!polar && pb < pa) std::swap(pa, pb);
        const bool between = meridian ? (polar ? (pa + pb > 0) != (q.y < (std::fabs(q.x - la) < kEps ? pa : pb)) : pa <= q.y && q.y <= pb)
                                      : (delta > kPi) != (la <= q.x && q.x <= lb);
        if (!between) return false;
        *other = at((-w + t) / uu);
        return true;
    }

    void start() override {
        v00 = v0 = false;
        whole = 1;
        any = false;
    }
    void point(double l, double p, int) override {
        Pm here{l, p, 0};
        const bool v = sees(l, p);
        const int c = small ? (v ? 0 : code(l, p)) : v ? code(l + (l < 0 ? kPi : -kPi), p) : 0;
        if (!any && (v00 = v0 = v)) to->start();
        Pm q;
        if (v != v0) {
            whole = 0;
            if (v) {
                to->start();
                if (!meet(here, last, q)) q = here;
                to->point(q.x, q.y);
            } else {
                if (!meet(last, here, q)) q = last;
                to->point(q.x, q.y, 2);
                to->end();
            }
            last = q;
        } else if (notHalf && any && small != v) {
            Pm t;
            if (!(c & c0) && meet(here, last, q, &t)) {
                whole = 0;
                if (small) {
                    to->start();
                    to->point(q.x, q.y);
                    to->point(t.x, t.y);
                    to->end();
                } else {
                    to->point(t.x, t.y);
                    to->end();
                    to->start();
                    to->point(q.x, q.y, 3);
                }
            }
        }
        if (v && (!any || !same(last, here))) to->point(l, p);
        last = here;
        any = true;
        v0 = v;
        c0 = c;
    }
    void end() override {
        if (v0) to->end();
        any = false;
    }
    int clean() const override { return whole | ((v00 && v0) ? 2 : 0); }

    double around(const Pm& q) const {
        V3 v = cartesian(q.x, q.y);
        v.x -= cr;
        v = unit(v);
        const double a = std::acos(std::clamp(-v.y, -1.0, 1.0));
        return std::fmod((-v.z < 0 ? -a : a) + kTau - kEps, kTau);
    }
    void along(const Pm* from, const Pm* till, int direction, Sink& s) const override {
        const double sr = std::sin(r), step = direction * 2 * kRad;
        double t0 = r + direction * kTau, t1 = r - step / 2;
        if (from) {
            t0 = around(*from);
            t1 = around(*till);
            if (direction > 0 ? t0 < t1 : t0 > t1) t0 += direction * kTau;
        }
        for (double t = t0; direction > 0 ? t > t1 : t < t1; t -= step) {
            const Pm q = spherical({cr, -sr * std::cos(t), -sr * std::sin(t)});
            s.point(q.x, q.y);
        }
    }
    Pm corner() const override { return small ? Pm{0, -r} : Pm{-kPi, r - kPi}; }
};

/// A point inside a polygon on the sphere, whose rings are clockwise.
bool holds(const std::vector<Segment>& polygon, Pm at) {
    const double l = at.x, sine = std::sin(at.y);
    double p = at.y, angle = 0, sum = 0;
    int winding = 0;
    if (sine == 1) p = kHalf + kEps;
    else if (sine == -1) p = -kHalf - kEps;
    const V3 normal{std::sin(l), -std::cos(l), 0};
    for (const Segment& ring : polygon) {
        if (ring.empty()) continue;
        Pm a = ring.back();
        double sa = std::sin(a.y / 2 + kPi / 4), ca = std::cos(a.y / 2 + kPi / 4);
        for (const Pm& b : ring) {
            const double sb = std::sin(b.y / 2 + kPi / 4), cb = std::cos(b.y / 2 + kPi / 4), delta = b.x - a.x;
            const double sign = delta >= 0 ? 1 : -1, size = sign * delta, k = sa * sb;
            const bool over = size > kPi;
            sum += std::atan2(k * sign * std::sin(size), ca * cb + k * std::cos(size));
            angle += over ? delta + sign * kTau : delta;  // less than nothing for a ring eastward about a pole
            if (over != ((a.x >= l) != (b.x >= l))) {
                const V3 arc = unit(cross(cartesian(a.x, a.y), cartesian(b.x, b.y)));
                const V3 meet = unit(cross(normal, arc));
                const bool east = over != (delta >= 0);
                const double height = (east ? -1 : 1) * std::asin(std::clamp(meet.z, -1.0, 1.0));
                if (p > height || (p == height && (arc.x != 0 || arc.y != 0))) winding += east ? 1 : -1;
            }
            a = b, sa = sb, ca = cb;
        }
    }
    return (angle < -kEps || (angle < kEps && sum < -kEps * kEps)) != ((winding & 1) != 0);
}

void rejoin(std::vector<Segment>& segments, const Cutter& edge, bool inside, Sink& s) {
    struct Meet {
        Pm x;
        const Segment* z = nullptr;
        Meet* o = nullptr;
        bool e = false, v = false;
        Meet *n = nullptr, *p = nullptr;
    };
    std::vector<std::unique_ptr<Meet>> own;
    std::vector<Meet*> subject, clip;
    const auto make = [&](const Pm& x, const Segment* z, Meet* o, bool e) {
        own.push_back(std::make_unique<Meet>());
        Meet* m = own.back().get();
        m->x = x, m->z = z, m->o = o, m->e = e;
        return m;
    };
    for (Segment& g : segments) {
        if (g.size() < 2) continue;
        Pm &a = g.front(), &b = g.back();
        if (same(a, b)) {
            if (!a.m && !b.m) {
                s.start();
                for (size_t i = 0; i + 1 < g.size(); ++i) s.point(g[i].x, g[i].y);
                s.end();
                continue;
            }
            b.x += 2 * kEps;  // it only touches the edge
        }
        Meet* x = make(a, &g, nullptr, true);
        subject.push_back(x);
        clip.push_back(x->o = make(a, nullptr, x, false));
        x = make(b, &g, nullptr, false);
        subject.push_back(x);
        clip.push_back(x->o = make(b, nullptr, x, true));
    }
    if (subject.empty()) return;
    const auto place = [](const Meet* m) { return m->x.x < 0 ? m->x.y - kHalf - kEps : kHalf - m->x.y; };
    std::stable_sort(clip.begin(), clip.end(), [&](const Meet* a, const Meet* b) { return place(a) < place(b); });
    for (auto* list : {&subject, &clip})
        for (size_t i = 0; i < list->size(); ++i) {
            (*list)[i]->n = (*list)[(i + 1) % list->size()];
            (*list)[(i + 1) % list->size()]->p = (*list)[i];
        }
    for (Meet* m : clip) m->e = inside = !inside;
    Meet* const first = subject[0];
    for (;;) {
        Meet* now = first;
        while (now->v)
            if ((now = now->n) == first) return;
        const Segment* z = now->z;
        bool own1 = true;
        s.start();
        do {
            now->v = now->o->v = true;
            if (now->e) {
                if (own1) for (const Pm& q : *z) s.point(q.x, q.y);
                else edge.along(&now->x, &now->n->x, 1, s);
                now = now->n;
            } else {
                if (own1) {
                    z = now->p->z;
                    for (size_t i = z->size(); i-- > 0;) s.point((*z)[i].x, (*z)[i].y);
                } else edge.along(&now->x, &now->p->x, -1, s);
                now = now->p;
            }
            now = now->o;
            z = now->z;
            own1 = !own1;
        } while (!now->v);
        s.end();
    }
}

void drawPolygon(const std::vector<Segment>& rings, Cutter& cut, Bender& to) {
    std::vector<Segment> segments;
    to.ring = true;
    for (const Segment& ring : rings) {
        Buffer b;
        cut.to = &b;
        cut.start();
        for (const Pm& q : ring) cut.point(q.x, q.y, 0);
        cut.point(ring[0].x, ring[0].y, 0);
        cut.end();
        const int clean = cut.clean();
        if (b.lines.empty()) continue;
        if (clean & 1) {
            const Segment& g = b.lines[0];
            if (g.size() < 2) continue;
            to.start();
            for (size_t i = 0; i + 1 < g.size(); ++i) to.point(g[i].x, g[i].y, 0);
            to.end();
            continue;
        }
        if (b.lines.size() > 1 && clean & 2) {
            Segment& end = b.lines.back();
            end.insert(end.end(), b.lines[0].begin(), b.lines[0].end());
            b.lines.erase(b.lines.begin());
        }
        for (Segment& g : b.lines)
            if (g.size() > 1) segments.push_back(std::move(g));
    }
    const bool inside = holds(rings, cut.corner());
    if (!segments.empty()) rejoin(segments, cut, inside, to);
    else if (inside) {
        to.start();
        cut.along(nullptr, nullptr, 1, to);
        to.end();
    }
}

// Clockwise as seen on a map, for outlines, and the other way for holes. A ring
// about a pole holds the pole it is nearer to.
bool clockwise(std::span<const Pt> r) {
    bool crosses = false;
    double x = 0, sum = 0, high = 0;
    for (size_t i = 0; i < r.size(); ++i) {
        const Pt a = r[i], b = r[(i + 1) % r.size()];
        if (std::fabs(b.x - a.x) > 180 && std::fabs(a.y + b.y) < 179.8) crosses = true;
    }
    if (!crosses) return ringArea(r) < 0;
    for (size_t i = 0; i < r.size(); ++i) {
        const Pt a = r[i], b = r[(i + 1) % r.size()];
        const double dx = std::remainder(b.x - a.x, 360.0);
        sum += x * (b.y - r[0].y) - (x + dx) * (a.y - r[0].y);
        x += dx;
        high += a.y;
    }
    if (std::fabs(x) > 180) return (x > 0) != (high > 0);
    return sum < 0;
}

std::unique_ptr<Cutter> cutterOf(const Projection& p) {
    if (p.horizon > 0) return std::make_unique<Horizon>(p.horizon * kRad);
    return std::make_unique<Meridian>();
}

}  // namespace

Box Paths::box() const {
    Box b;
    for (const Pt& p : pts) b.add(p);
    return b;
}

Pt Paths::middle() const {
    double best = -1;
    Pt at{kNaN, kNaN};
    for (size_t i = 0; i < size(); ++i) {
        const auto r = run(i);
        double w = 0, sx = 0, sy = 0;
        if (kind[i] == Ring) {
            for (size_t k = 0; k < r.size(); ++k) {
                const Pt a{r[k].x - r[0].x, r[k].y - r[0].y}, q = r[(k + 1) % r.size()], b{q.x - r[0].x, q.y - r[0].y};
                const double c = a.x * b.y - b.x * a.y;
                w += c, sx += (a.x + b.x) * c / 3, sy += (a.y + b.y) * c / 3;
            }
            if (w == 0) continue;
            sx /= w, sy /= w;
            w = std::fabs(w) + 1e9;  // before any line
        } else if (kind[i] == Line) {
            for (size_t k = 1; k < r.size(); ++k) w += std::hypot(r[k].x - r[k - 1].x, r[k].y - r[k - 1].y);
            double left = w / 2;
            for (size_t k = 1; k < r.size(); ++k) {
                const double d = std::hypot(r[k].x - r[k - 1].x, r[k].y - r[k - 1].y);
                if (d >= left && d > 0) {
                    sx = r[k - 1].x + (r[k].x - r[k - 1].x) * left / d - r[0].x;
                    sy = r[k - 1].y + (r[k].y - r[k - 1].y) * left / d - r[0].y;
                    break;
                }
                left -= d;
            }
        }
        if (w > best) best = w, at = {r[0].x + sx, r[0].y + sy};
    }
    return at;
}

void draw(const Projection& p, const Layer& l, size_t f, const DrawOptions& o, Paths& out) {
    Bender to(p, o, out);
    if (p.kind == Projection::Kind::Plane) {
        for (size_t k = l.firstPart(f); k < l.endPart(f); ++k) {
            if (l.kinds[k] != Part::Points) {
                to.plane(l.part(k), l.kinds[k] >= Part::Outer);
                continue;
            }
            for (const Pt& q : l.part(k))
                if (const Pt s = p.forward(q); to.shows(s)) out.pts.push_back(s), out.close(Paths::Point);
        }
        return;
    }
    const auto cut = cutterOf(p);
    for (size_t k = l.firstPart(f); k < l.endPart(f); ++k) {
        if (l.kinds[k] == Part::Points) {
            for (const Pt& q : l.part(k))
                if (const Pt s = p.forward(q); to.shows(s)) out.pts.push_back(s), out.close(Paths::Point);
        } else if (l.kinds[k] == Part::Line) {
            to.ring = false;
            cut->to = &to;
            cut->start();
            for (const Pt& q : l.part(k)) {
                const Pt t = p.turn(q);
                cut->point(t.x, t.y, 0);
            }
            cut->end();
        } else if (l.kinds[k] == Part::Outer) {
            std::vector<Segment> rings;
            Box b;
            for (const Pt& q : l.part(k)) b.add(q);
            for (size_t h = k; h < l.endPart(f) && (h == k || l.kinds[h] == Part::Hole); ++h) {
                const auto r = l.part(h);
                const bool turned = clockwise(r) != (h == k);
                Segment& g = rings.emplace_back();
                g.reserve(r.size());
                for (size_t i = 0; i < r.size(); ++i) {
                    const Pt t = p.turn(r[turned ? r.size() - 1 - i : i]);
                    // Points about a pole that turning made one are one.
                    if (const Pm q{t.x, t.y, 0}; g.empty() || std::fabs(q.x - g.back().x) > 1e-12 || std::fabs(q.y - g.back().y) > 1e-12) g.push_back(q);
                }
                if (g.size() < 3) rings.pop_back();
                if (rings.empty()) break;
            }
            if (b.x1 - b.x0 >= 359.99 && b.y1 - b.y0 >= 179.99) drawSphere(p, o, out);  // the whole world has no edge on it
            else if (!rings.empty()) drawPolygon(rings, *cut, to);
        }
    }
}

void drawSphere(const Projection& p, const DrawOptions& o, Paths& out) {
    if (p.kind == Projection::Kind::Plane) return;
    Bender to(p, o, out);
    to.ring = true;
    to.start();
    cutterOf(p)->along(nullptr, nullptr, 1, to);
    to.end();
}

void fit(Projection& p, std::span<const Layer* const> layers, const Box& box) {
    p.ready();
    for (int pass = 0; pass < 3; ++pass) {  // the bends are as fine as the scale asks
        p.at = {0, 0};
        if (!pass) p.scale = p.kind == Projection::Kind::Plane ? 1 : 150;
        Paths all;
        const DrawOptions o{{}, 0};
        for (const Layer* l : layers)
            for (size_t f = 0; f < l->size(); ++f) draw(p, *l, f, o, all);
        if (layers.empty()) drawSphere(p, o, all);
        const Box b = all.box();
        if (b.empty()) return;
        const double w = b.x1 - b.x0, h = b.y1 - b.y0;
        double k = std::min(w > 0 ? (box.x1 - box.x0) / w : kInf, h > 0 ? (box.y1 - box.y0) / h : kInf);
        if (!std::isfinite(k)) k = 1;  // a single point
        p.scale *= k;
        const Pt m = b.middle(), to = box.middle();
        p.at = {to.x - m.x * k, to.y - m.y * k};
    }
}

Layer graticule(double lonStep, double latStep, const Box& box) {
    if (!(lonStep >= 0.001) || !(latStep >= 0.001)) fail("the steps of a graticule must be above 0");
    Layer l;
    l.name = "graticule";
    const auto line = [&](bool lon, double v, double from, double to) {
        const int n = std::max(1, static_cast<int>(std::ceil((to - from) / 2.5)));
        for (int i = 0; i <= n; ++i) {
            const double t = from + (to - from) * i / n;
            l.point(lon ? Pt{v, t} : Pt{t, v});
        }
        if (!l.closePart(Part::Line)) return;
        l.cell("axis", Cell::string(lon ? "lon" : "lat"));
        l.cell("value", Cell::number(v));
        l.closeFeature();
    };
    if ((box.x1 - box.x0) / lonStep + (box.y1 - box.y0) / latStep > 100000) fail("the graticule has too many lines");
    const auto count = [](double from, double to, double step, auto&& each) {
        for (double k = std::ceil(from / step - 1e-9); k * step <= to + step * 1e-9; ++k) each(k * step + 0.0);
    };
    count(box.x0, box.x1, lonStep, [&](double v) {
        if (v == 180 && box.x0 <= -180) return;  // the same as -180
        line(true, v, box.y0, box.y1);
    });
    count(box.y0, box.y1, latStep, [&](double v) {
        if (std::fabs(v) < 90) line(false, v, box.x0, box.x1);
    });
    return l;
}

}  // namespace bro::geo
