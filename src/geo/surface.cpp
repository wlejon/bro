#include "geo/surface.h"

#include "geo/crs.h"
#include "geo/overlay.h"
#include "geo/predicates.h"

#include <algorithm>
#include <array>
#include <map>
#include <numeric>

namespace bro::geo {

// ---- Delaunay ------------------------------------------------------------------------
//
// The sweep of Delaunator: points by distance from a first triangle, each joined
// to the hull it can see, and edges flipped until no circle holds a point. On a
// grid of whole numbers, where the test of sides is exact; that of circles is
// predicates.h's.

namespace {

constexpr uint32_t kNone = ~0u;

class Sweep {
public:
    Sweep(std::vector<Pt> p) : p_(std::move(p)) { run(); }  // distinct points on the grid
    std::vector<uint32_t> tri, half;

private:
    /// Positive when a, b, c turn clockwise with y up.
    int64_t side(uint32_t a, uint32_t b, uint32_t c) const {
        const auto d = [](double u, double v) { return static_cast<int64_t>(u - v); };
        return d(p_[a].y, p_[c].y) * d(p_[b].x, p_[c].x) - d(p_[a].x, p_[c].x) * d(p_[b].y, p_[c].y);
    }
    static double square(Pt a, Pt b) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y); }
    static bool round(Pt a, Pt b, Pt c, Pt& centre, double& radius) {
        const double dx = b.x - a.x, dy = b.y - a.y, ex = c.x - a.x, ey = c.y - a.y, den = dx * ey - dy * ex;
        if (den == 0) return false;
        const double bl = dx * dx + dy * dy, cl = ex * ex + ey * ey, d = 0.5 / den;
        const double x = (ey * bl - dy * cl) * d, y = (dx * cl - ex * bl) * d;
        centre = {a.x + x, a.y + y};
        radius = x * x + y * y;
        return true;
    }
    bool within(uint32_t a, uint32_t b, uint32_t c, uint32_t q) const {
        return exactInCircle(p_[a], p_[b], p_[c], p_[q]) < 0;
    }
    size_t hash(Pt p) const {
        const double dx = p.x - mid_.x, dy = p.y - mid_.y, k = std::fabs(dx) + std::fabs(dy);
        const double a = k > 0 ? dx / k : 0;
        return static_cast<size_t>((dy > 0 ? 3 - a : 1 + a) / 4 * static_cast<double>(hash_.size())) % hash_.size();
    }
    void link(uint32_t a, uint32_t b) {
        half[a] = b;
        if (b != kNone) half[b] = a;
    }
    uint32_t add(uint32_t a, uint32_t b, uint32_t c, uint32_t ha, uint32_t hb, uint32_t hc) {
        const auto t = static_cast<uint32_t>(tri.size());
        tri.insert(tri.end(), {a, b, c});
        half.resize(t + 3, kNone);
        link(t, ha);
        link(t + 1, hb);
        link(t + 2, hc);
        return t;
    }
    uint32_t legalize(uint32_t a) {
        stack_.clear();
        for (;;) {
            const uint32_t b = half[a], a0 = a - a % 3, ar = a0 + (a + 2) % 3;
            if (b != kNone) {
                const uint32_t b0 = b - b % 3, al = a0 + (a + 1) % 3, bl = b0 + (b + 2) % 3;
                const uint32_t p0 = tri[ar], p1 = tri[bl];
                if (within(p0, tri[a], tri[al], p1)) {
                    tri[a] = p1;
                    tri[b] = p0;
                    const uint32_t hbl = half[bl];
                    if (hbl == kNone) {
                        uint32_t e = start_;
                        do {
                            if (hullTri_[e] == bl) {
                                hullTri_[e] = a;
                                break;
                            }
                            e = prev_[e];
                        } while (e != start_);
                    }
                    link(a, hbl);
                    link(b, half[ar]);
                    link(ar, bl);
                    if (stack_.size() < 512) stack_.push_back(b0 + (b + 1) % 3);
                    continue;
                }
            }
            if (stack_.empty()) return ar;
            a = stack_.back();
            stack_.pop_back();
        }
    }

    void run() {
        const auto n = static_cast<uint32_t>(p_.size());
        if (n < 3) return;
        Box all;
        for (const Pt& p : p_) all.add(p);
        const auto nearest = [&](Pt to, uint32_t but) {
            uint32_t best = kNone;
            for (uint32_t i = 0; i < n; ++i)
                if (i != but && (best == kNone || square(p_[i], to) < square(p_[best], to))) best = i;
            return best;
        };
        const uint32_t i0 = nearest(all.middle(), kNone);
        uint32_t i1 = nearest(p_[i0], i0), i2 = kNone;
        double least = kInf;
        for (uint32_t i = 0; i < n; ++i) {
            Pt c;
            double r = 0;
            if (i == i0 || i == i1 || side(i0, i1, i) == 0 || !round(p_[i0], p_[i1], p_[i], c, r) || r >= least) continue;
            least = r;
            i2 = i;
        }
        if (i2 == kNone) return;  // all on one line
        if (side(i0, i1, i2) < 0) std::swap(i1, i2);
        round(p_[i0], p_[i1], p_[i2], mid_, least);

        std::vector<double> far(n);
        std::vector<uint32_t> order(n);
        for (uint32_t i = 0; i < n; ++i) far[i] = square(p_[i], mid_), order[i] = i;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return far[a] != far[b] ? far[a] < far[b] : a < b; });
        hash_.assign(static_cast<size_t>(std::ceil(std::sqrt(n))), kNone);
        prev_.assign(n, 0), next_.assign(n, 0), hullTri_.assign(n, 0);
        start_ = i0;
        next_[i0] = prev_[i2] = i1;
        next_[i1] = prev_[i0] = i2;
        next_[i2] = prev_[i1] = i0;
        hullTri_[i0] = 0, hullTri_[i1] = 1, hullTri_[i2] = 2;
        for (const uint32_t i : {i0, i1, i2}) hash_[hash(p_[i])] = i;
        tri.reserve(size_t{n} * 6);
        half.reserve(size_t{n} * 6);
        add(i0, i1, i2, kNone, kNone, kNone);
        for (const uint32_t i : order) {
            if (i == i0 || i == i1 || i == i2) continue;
            uint32_t from = kNone;
            for (size_t j = 0, key = hash(p_[i]); j < hash_.size(); ++j) {
                from = hash_[(key + j) % hash_.size()];
                if (from != kNone && from != next_[from]) break;
            }
            if (from == kNone) from = start_;
            from = prev_[from];
            uint32_t e = from;
            while (side(i, e, next_[e]) >= 0) {
                e = next_[e];
                if (e == from) {
                    e = kNone;
                    break;
                }
            }
            if (e == kNone) continue;
            uint32_t t = add(e, i, next_[e], kNone, kNone, hullTri_[e]);
            hullTri_[i] = legalize(t + 2);
            hullTri_[e] = t;
            uint32_t m = next_[e];
            for (uint32_t q; q = next_[m], side(i, m, q) < 0; m = q) {
                t = add(m, i, q, hullTri_[i], kNone, hullTri_[m]);
                hullTri_[i] = legalize(t + 2);
                next_[m] = m;  // no longer of the hull
            }
            if (e == from)
                for (uint32_t q; q = prev_[e], side(i, q, e) < 0; e = q) {
                    t = add(q, i, e, kNone, hullTri_[e], hullTri_[q]);
                    legalize(t + 2);
                    hullTri_[q] = t;
                    next_[e] = e;
                }
            start_ = prev_[i] = e;
            next_[e] = prev_[m] = i;
            next_[i] = m;
            hash_[hash(p_[i])] = i;
            hash_[hash(p_[e])] = e;
        }
    }

    std::vector<Pt> p_;
    Pt mid_;
    std::vector<uint32_t> prev_, next_, hullTri_, hash_, stack_;
    uint32_t start_ = 0;
};

// Points on a grid of 2^30 steps, y down for the sweep's sake, and the first of
// each set of equal ones.
std::vector<Pt> onGrid(std::span<const Pt> pts, std::vector<uint32_t>& first) {
    Box all;
    for (const Pt& p : pts) all.add(p);
    const Pt m = all.middle();
    const double k = 536870911.0 / std::max({(all.x1 - all.x0) / 2, (all.y1 - all.y0) / 2, 1e-300});
    std::vector<Pt> g(pts.size());
    for (size_t i = 0; i < g.size(); ++i) g[i] = {std::round((pts[i].x - m.x) * k), std::round((m.y - pts[i].y) * k)};
    first.resize(g.size());
    std::iota(first.begin(), first.end(), 0u);
    std::sort(first.begin(), first.end(), [&](uint32_t a, uint32_t b) {
        return g[a].x != g[b].x ? g[a].x < g[b].x : g[a].y != g[b].y ? g[a].y < g[b].y : a < b;
    });
    first.erase(std::unique(first.begin(), first.end(), [&](uint32_t a, uint32_t b) { return g[a] == g[b]; }), first.end());
    std::vector<Pt> out;
    for (const uint32_t i : first) out.push_back(g[i]);
    return out;
}

}  // namespace

Triangles delaunay(std::span<const Pt> pts) {
    std::vector<uint32_t> first;
    Sweep s(onGrid(pts, first));
    for (uint32_t& c : s.tri) c = first[c];
    return {std::move(s.tri), std::move(s.half)};
}

Layer voronoi(const Layer& points, Box box) {
    std::vector<Pt> pts;
    std::vector<uint32_t> of;
    for (uint32_t f = 0; f < points.size(); ++f)
        for (size_t p = points.firstPart(f); p < points.endPart(f); ++p)
            if (points.kinds[p] == Part::Points)
                for (const Pt& q : points.part(p)) pts.push_back(q), of.push_back(f);
    Layer out = points.shell();
    if (pts.empty()) return out;
    Box all;
    for (const Pt& p : pts) all.add(p);
    const double flat = points.geographic() ? std::max(0.01, std::cos(all.middle().y * kRad)) : 1;
    for (Pt& p : pts) p.x *= flat;
    std::vector<uint32_t> first;
    const Sweep s(onGrid(pts, first));
    std::vector<std::vector<uint32_t>> beside(first.size());
    for (size_t e = 0; e < s.tri.size(); ++e) {
        const uint32_t a = s.tri[e], b = s.tri[e - e % 3 + (e + 1) % 3];
        beside[a].push_back(b);
        if (s.half[e] == kNone) beside[b].push_back(a);
    }
    if (s.tri.empty())  // on one line, in whose order they are
        for (uint32_t i = 1; i < first.size(); ++i) beside[i].push_back(i - 1), beside[i - 1].push_back(i);
    std::vector<uint32_t> order(first.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return first[a] < first[b]; });
    std::vector<Pt> cell, cut;
    for (const uint32_t i : order) {
        const Pt p = pts[first[i]];
        cell = {{box.x0 * flat, box.y0}, {box.x1 * flat, box.y0}, {box.x1 * flat, box.y1}, {box.x0 * flat, box.y1}};
        for (const uint32_t j : beside[i]) {
            const Pt q = pts[first[j]], m{(p.x + q.x) / 2, (p.y + q.y) / 2}, d{q.x - p.x, q.y - p.y};
            const auto over = [&](Pt c) { return (c.x - m.x) * d.x + (c.y - m.y) * d.y; };
            cut.clear();
            for (size_t k = 0, h = cell.size() - 1; k < cell.size(); h = k++) {
                const double u = over(cell[h]), v = over(cell[k]);
                if ((u > 0) != (v > 0)) {
                    const double t = u / (u - v);
                    cut.push_back({cell[h].x + t * (cell[k].x - cell[h].x), cell[h].y + t * (cell[k].y - cell[h].y)});
                }
                if (v <= 0) cut.push_back(cell[k]);
            }
            cell.swap(cut);
            if (cell.size() < 3) break;
        }
        if (cell.size() < 3) continue;  // outside the box
        for (Pt& c : cell) c.x /= flat;
        out.add(Part::Outer, cell);
        out.copyCells(points, of[first[i]]);
        out.closeFeature();
    }
    return out;
}

// ---- bins ------------------------------------------------------------------------------

Layer bins(const Layer& l, const BinOptions& o) {
    const bool globe = l.geographic();
    const double size = globe ? o.size / kEarth : o.size;
    if (!(size > 0)) fail("the size of a bin must be above 0");
    const Column* value = nullptr;
    if (!o.value.empty() && !(value = l.find(o.value))) fail("the layer has no property '" + o.value + "'");
    const double tall = o.hex ? size * std::sqrt(3.0) / 2 : size;  // from row to row
    const auto middle = [&](int64_t i, int64_t j) { return Pt{(static_cast<double>(i) + (o.hex && (j & 1) ? 0.5 : 0)) * size, static_cast<double>(j) * tall}; };
    struct Bin {
        double count = 0, sum = 0, valued = 0;
    };
    std::map<std::pair<int64_t, int64_t>, Bin> bins;
    for (size_t f = 0; f < l.size(); ++f)
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            if (l.kinds[p] != Part::Points) continue;
            for (Pt q : l.part(p)) {
                if (globe) q = equalEarth(std::remainder(q.x, 360.0) * kRad, std::clamp(q.y, -90.0, 90.0) * kRad);
                if (!std::isfinite(q.x) || !std::isfinite(q.y)) continue;
                std::pair<int64_t, int64_t> best;
                double least = kInf;
                const auto row = static_cast<int64_t>(std::floor(q.y / tall));
                for (int64_t j = o.hex ? row : std::llround(q.y / tall), end = o.hex ? row + 1 : j; j <= end; ++j) {
                    const int64_t i = std::llround(q.x / size - (o.hex && (j & 1) ? 0.5 : 0));
                    const Pt m = middle(i, j);
                    const double d = (q.x - m.x) * (q.x - m.x) + (q.y - m.y) * (q.y - m.y);
                    if (d < least) least = d, best = {i, j};
                }
                Bin& b = bins[best];
                ++b.count;
                if (value && value->kind(f) == Cell::Number) b.sum += value->num(f), ++b.valued;
            }
        }
    Layer out;
    out.name = l.name;
    out.epsg = l.epsg;
    for (const auto& [at, b] : bins) {
        const Pt m = middle(at.first, at.second);
        const int corners = o.hex ? 6 : 4;
        const double reach = o.hex ? size / std::sqrt(3.0) : size / std::sqrt(2.0);
        for (int k = 0; k < corners; ++k) {
            const double a = (k + 0.5) * 2 * kPi / corners;
            Pt c{m.x + reach * std::cos(a), m.y + reach * std::sin(a)};
            if (globe) {
                double lon = 0, lat = 0;
                equalEarthBack(c.x, c.y, lon, lat);
                c = {std::clamp(lon * kDeg, -180.0, 180.0), std::clamp(lat * kDeg, -90.0, 90.0)};
            }
            out.point(c);
        }
        out.closePart(Part::Outer);
        out.cell("count", Cell::number(b.count));
        if (value) {
            out.cell("sum", Cell::number(b.sum));
            out.cell("mean", Cell::number(b.valued > 0 ? b.sum / b.valued : kNaN));
        }
        out.closeFeature();
    }
    return out;
}

// ---- contours ----------------------------------------------------------------------------

namespace {

class Marcher {
public:
    Marcher(const Grid& g, double level, bool closed) : g_(g), level_(level), closed_(closed) {
        // With a frame of nothing around it, every way closes.
        const int64_t from = closed ? -1 : 0, w = g.w + (closed ? 0 : -1), h = g.h + (closed ? 0 : -1);
        for (int64_t j = from; j < h; ++j)
            for (int64_t i = from; i < w; ++i) cell(i, j);
    }

    /// The ways, those that end where they begin as rings.
    template <class F>
    void trace(F&& f) {
        std::vector<Pt> way;
        const auto follow = [&](uint64_t at) {
            way.assign(1, place(at));
            bool ring = false;
            const uint64_t first = at;
            for (auto it = next_.find(at); it != next_.end(); it = next_.find(at)) {
                at = it->second;
                next_.erase(it);
                if ((ring = at == first)) break;
                if (const Pt p = place(at); !(p == way.back())) way.push_back(p);
            }
            f(way, ring);
        };
        for (const uint64_t s : starts_)
            if (!ends_.contains(s) && next_.contains(s)) follow(s);
        for (const uint64_t s : starts_)
            if (next_.contains(s)) follow(s);
    }

private:
    double value(int64_t i, int64_t j) const {
        return i < 0 || j < 0 || i >= g_.w || j >= g_.h ? kNaN : g_.v[static_cast<size_t>(j) * g_.w + static_cast<size_t>(i)];
    }
    bool in(double v) const { return v >= level_; }
    // An edge between two samples: right of (i, j), or under it.
    uint64_t edge(int64_t i, int64_t j, bool down) const { return (static_cast<uint64_t>(j + 1) * (g_.w + 2ull) + static_cast<uint64_t>(i + 1)) * 2 + down; }

    void cell(int64_t i, int64_t j) {
        const double v[4] = {value(i, j), value(i + 1, j), value(i + 1, j + 1), value(i, j + 1)};
        const uint64_t e[4] = {edge(i, j, false), edge(i + 1, j, true), edge(i, j + 1, false), edge(i, j, true)};
        int inside = 0;
        for (const double x : v) {
            if (!closed_ && std::isnan(x)) return;
            inside += in(x);
        }
        if (inside == 0 || inside == 4) return;
        // Clockwise around the cell: a way comes in where outside turns to inside
        // and leaves at the next turn back, with the inside on its left.
        const bool saddle = inside == 2 && in(v[0]) == in(v[2]);
        const bool joined = saddle && in((v[0] + v[1] + v[2] + v[3]) / 4);
        for (int k = 0; k < 4; ++k) {
            if (in(v[k]) || !in(v[(k + 1) % 4])) continue;
            int out = (k + 1) % 4;
            if (joined) out = (k + 3) % 4;
            else while (in(v[(out + 1) % 4])) out = (out + 1) % 4;
            next_[e[k]] = e[out];
            starts_.push_back(e[k]);
            if (!closed_) ends_.insert({e[out], true});
        }
    }

    Pt place(uint64_t id) const {
        const bool down = id & 1;
        id >>= 1;
        const int64_t i = static_cast<int64_t>(id % (g_.w + 2ull)) - 1, j = static_cast<int64_t>(id / (g_.w + 2ull)) - 1;
        const double a = value(i, j), b = value(i + !down, j + down);
        const double t = std::isnan(a) ? 1 : std::isnan(b) ? 0 : std::isinf(a) || std::isinf(b) ? 0.5 : (level_ - a) / (b - a);
        const double x = static_cast<double>(i) + (down ? 0 : t), y = static_cast<double>(j) + (down ? t : 0);
        return {g_.box.x0 + x * (g_.box.x1 - g_.box.x0) / (g_.w - 1), g_.box.y1 - y * (g_.box.y1 - g_.box.y0) / (g_.h - 1)};
    }

    const Grid& g_;
    double level_;
    bool closed_;
    std::unordered_map<uint64_t, uint64_t> next_;
    std::unordered_map<uint64_t, bool> ends_;
    std::vector<uint64_t> starts_;
};

}  // namespace

Layer contours(const Grid& g, std::span<const double> levels, bool bands) {
    if (g.w < 2 || g.h < 2 || g.v.size() < size_t{g.w} * g.h) fail("a grid needs two columns and two rows, and a number for each");
    Layer out;
    const auto rings = [&](double level) {
        Rings r;
        Marcher(g, level, true).trace([&](const std::vector<Pt>& way, bool) { r.push_back(way); });
        return r;
    };
    Rings here;
    for (size_t k = 0; k < levels.size(); ++k) {
        if (!bands) {
            Marcher(g, levels[k], false).trace([&](const std::vector<Pt>& way, bool ring) {
                out.points(way);
                if (ring) out.point(Pt(way[0]));
                out.closePart(Part::Line);
            });
            if (out.kinds.size() == out.featAt.back()) continue;
            out.cell("value", Cell::number(levels[k]));
            out.closeFeature();
            continue;
        }
        if (!k) here = rings(levels[k]);
        Rings next = k + 1 < levels.size() ? rings(levels[k + 1]) : Rings();
        nestRings(out, combine(here, next, Op::Difference));
        here = std::move(next);
        if (out.kinds.size() == out.featAt.back()) continue;
        out.cell("from", Cell::number(levels[k]));
        out.cell("to", k + 1 < levels.size() ? Cell::number(levels[k + 1]) : Cell());
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
