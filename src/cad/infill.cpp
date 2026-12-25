#include "cad/infill.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace bro::cad {

namespace {

using Line = std::vector<V2>;

struct Box2 {
    V2 lo{kInf, kInf}, hi{-kInf, -kInf};
};

// The end of a piece, on an edge of the outline; -1 for one that is within it.
struct End {
    int edge = -1;
    double u = 0;
};
struct Piece {
    Line pts;
    End ends[2];
};

class Region {
public:
    explicit Region(const geo::Rings& r) {
        for (const auto& ring : r) {
            const size_t first = edges_.size();
            double along = 0;
            for (size_t i = 0; i < ring.size(); ++i) {
                const V2 a{ring[i].x, ring[i].y}, b{ring[(i + 1) % ring.size()].x, ring[(i + 1) % ring.size()].y};
                const double l = len(b - a);
                if (l < 1e-9) continue;
                edges_.push_back({a, b, static_cast<int>(rings_.size()), along, l});
                along += l;
                box_.lo = {std::min(box_.lo.x, a.x), std::min(box_.lo.y, a.y)};
                box_.hi = {std::max(box_.hi.x, a.x), std::max(box_.hi.y, a.y)};
            }
            if (edges_.size() > first) rings_.push_back({first, edges_.size(), along});
        }
        if (edges_.empty()) return;
        row_ = std::max(1.0, (box_.hi.y - box_.lo.y) / 500);
        rows_.resize(static_cast<size_t>((box_.hi.y - box_.lo.y) / row_) + 1);
        for (size_t i = 0; i < edges_.size(); ++i) {
            const auto [from, to] = rowsOf(edges_[i].a.y, edges_[i].b.y);
            for (size_t k = from; k < to; ++k) rows_[k].push_back(static_cast<int>(i));
        }
        seen_.assign(edges_.size(), 0);
    }

    bool empty() const { return edges_.empty(); }
    const Box2& box() const { return box_; }

    // What of a line is within the outline.
    void clip(const Line& p, std::vector<Piece>& out) {
        if (p.size() < 2) return;
        bool in = inside(p[0]);
        Piece now;
        if (in) now.pts.push_back(p[0]);
        const auto done = [&] {
            double l = 0;
            for (size_t i = 1; i < now.pts.size(); ++i) l += len(now.pts[i] - now.pts[i - 1]);
            if (l > 0.2) out.push_back(std::move(now));
            now = {};
        };
        struct At {
            double t;
            End end;
        };
        std::vector<At> hits;
        for (size_t i = 0; i + 1 < p.size(); ++i) {
            const V2 a = p[i], d = p[i + 1] - a;
            hits.clear();
            ++stamp_;
            const auto [from, to] = rowsOf(a.y, p[i + 1].y);
            for (size_t k = from; k < to; ++k)
                for (const int e : rows_[k]) {
                    size_t& seen = seen_[static_cast<size_t>(e)];
                    if (seen == stamp_) continue;
                    seen = stamp_;
                    const Edge& g = edges_[static_cast<size_t>(e)];
                    const V2 w = g.b - g.a;
                    const double p0 = cross(w, a - g.a), p1 = cross(w, p[i + 1] - g.a), e0 = cross(d, g.a - a), e1 = cross(d, g.b - a);
                    if ((p0 > 0) == (p1 > 0) || (e0 > 0) == (e1 > 0)) continue;
                    hits.push_back({p0 / (p0 - p1), {e, e0 / (e0 - e1)}});
                }
            std::sort(hits.begin(), hits.end(), [](const At& x, const At& y) { return x.t < y.t; });
            for (const At& h : hits) {
                now.pts.push_back(a + d * h.t);
                now.ends[in ? 1 : 0] = h.end;
                if (in) done();
                in = !in;
            }
            if (in) now.pts.push_back(p[i + 1]);
        }
        if (in) done();
    }

    // Ends that follow each other along the outline within `reach`, joined by it.
    std::vector<Line> joined(const std::vector<Piece>& all, double reach) const {
        struct Link {
            int to = -1;
            Line way;
        };
        std::vector<Link> link(2 * all.size());
        std::vector<std::vector<std::pair<double, int>>> on(rings_.size());
        for (size_t i = 0; i < all.size(); ++i)
            for (size_t k = 0; k < 2; ++k) {
                const End& e = all[i].ends[k];
                if (e.edge < 0) continue;
                const Edge& g = edges_[static_cast<size_t>(e.edge)];
                on[static_cast<size_t>(g.ring)].emplace_back(g.from + e.u * g.length, static_cast<int>(2 * i + k));
            }
        // Pieces that hang together already are not joined into a ring.
        std::vector<int> group(all.size());
        for (size_t i = 0; i < group.size(); ++i) group[i] = static_cast<int>(i);
        const auto groupOf = [&](int i) {
            while (group[static_cast<size_t>(i)] != i) i = group[static_cast<size_t>(i)] = group[static_cast<size_t>(group[static_cast<size_t>(i)])];
            return i;
        };
        for (size_t r = 0; r < on.size(); ++r) {
            auto& list = on[r];
            std::sort(list.begin(), list.end());
            for (size_t k = 0; k < list.size() && list.size() > 1; ++k) {
                const auto [from, a] = list[k];
                const auto [to, b] = list[(k + 1) % list.size()];
                Link &la = link[static_cast<size_t>(a)], &lb = link[static_cast<size_t>(b)];
                const double gap = to - from + (k + 1 == list.size() ? rings_[r].length : 0);
                const int ga = groupOf(a / 2), gb = groupOf(b / 2);
                if (la.to >= 0 || lb.to >= 0 || gap > reach || ga == gb) continue;
                group[static_cast<size_t>(ga)] = gb;
                la.to = b;
                lb.to = a;
                la.way = between(r, static_cast<size_t>(all[static_cast<size_t>(a / 2)].ends[a % 2].edge), from, gap);
                lb.way = Line(la.way.rbegin(), la.way.rend());
            }
        }
        std::vector<Line> out;
        std::vector<char> used(all.size(), 0);
        for (size_t first = 0; first < link.size(); ++first) {
            if (used[first / 2] || link[first].to >= 0) continue;
            Line l;
            const auto add = [&](V2 p) {
                if (l.empty() || len(l.back() - p) > 1e-6) l.push_back(p);
            };
            for (int at = static_cast<int>(first); at >= 0;) {
                const auto i = static_cast<size_t>(at / 2);
                const Line& p = all[i].pts;
                used[i] = 1;
                for (size_t k = 0; k < p.size(); ++k) add(at % 2 ? p[p.size() - 1 - k] : p[k]);
                const Link& next = link[static_cast<size_t>(at ^ 1)];
                for (const V2& q : next.way) add(q);
                at = next.to;
            }
            out.push_back(std::move(l));
        }
        return out;
    }

private:
    struct Edge {
        V2 a, b;
        int ring;
        double from, length;
    };
    struct Ends {
        size_t first, last;  // of its edges
        double length;
    };

    std::pair<size_t, size_t> rowsOf(double y0, double y1) const {
        if (y0 > y1) std::swap(y0, y1);
        const auto row = [&](double y) { return static_cast<size_t>(std::clamp((y - box_.lo.y) / row_, 0.0, static_cast<double>(rows_.size() - 1))); };
        return {row(y0), row(y1) + 1};
    }
    bool inside(V2 p) const {
        if (p.y < box_.lo.y || p.y > box_.hi.y) return false;
        bool in = false;
        for (const int e : rows_[rowsOf(p.y, p.y).first]) {
            const Edge& g = edges_[static_cast<size_t>(e)];
            if ((g.a.y > p.y) != (g.b.y > p.y) && p.x < g.a.x + (g.b.x - g.a.x) * (p.y - g.a.y) / (g.b.y - g.a.y)) in = !in;
        }
        return in;
    }
    // The corners of a ring on the way from a place on one of its edges.
    Line between(size_t ring, size_t edge, double from, double gap) const {
        const Ends& r = rings_[ring];
        Line out;
        double left = gap - (edges_[edge].from + edges_[edge].length - from);
        for (size_t n = r.first; left > 0 && n < r.last; ++n) {
            out.push_back(edges_[edge].b);
            edge = edge + 1 < r.last ? edge + 1 : r.first;
            left -= edges_[edge].length;
        }
        return out;
    }

    std::vector<Edge> edges_;
    std::vector<Ends> rings_;
    Box2 box_;
    double row_ = 1;
    std::vector<std::vector<int>> rows_;  // the edges at each height
    std::vector<size_t> seen_;
    size_t stamp_ = 0;
};

// Straight lines `gap` apart over a box, every other one going back.
void straight(const Box2& b, double angle, double gap, std::vector<Line>& out) {
    const V2 d{std::cos(angle), std::sin(angle)}, n{-d.y, d.x};
    double x0 = kInf, x1 = -kInf, y0 = kInf, y1 = -kInf;
    for (const V2& p : {b.lo, b.hi, V2{b.lo.x, b.hi.y}, V2{b.hi.x, b.lo.y}}) {
        x0 = std::min(x0, dot(p, d)), x1 = std::max(x1, dot(p, d));
        y0 = std::min(y0, dot(p, n)), y1 = std::max(y1, dot(p, n));
    }
    bool back = false;
    for (double k = std::ceil(y0 / gap); k * gap < y1; ++k, back = !back) {
        const V2 p = n * (k * gap + 1e-7), a = p + d * (x0 - 1), z = p + d * (x1 + 1);
        out.push_back(back ? Line{z, a} : Line{a, z});
    }
}

// Rows of half hexagons; where two rows meet their beads lie side by side.
void honeycomb(const Box2& b, double side, double width, std::vector<Line>& out) {
    const double high = side * std::sqrt(3.0) / 2, in = std::min(width / 2, high / 4), period = 3 * side;
    const double x0 = (std::floor(b.lo.x / period) - 1) * period;
    for (double k = std::floor(b.lo.y / high); k * high < b.hi.y; ++k) {
        const double low = k * high + in, top = (k + 1) * high - in;
        const bool odd = std::fmod(std::abs(k), 2.0) > 0.5;
        const double first = odd ? top : low, second = odd ? low : top;
        Line l;
        for (double x = x0; x < b.hi.x + period; x += period) {
            l.push_back({x, first});
            l.push_back({x + side, first});
            l.push_back({x + 1.5 * side, second});
            l.push_back({x + 2.5 * side, second});
        }
        if (odd) std::reverse(l.begin(), l.end());
        out.push_back(std::move(l));
    }
}

// Where sin x cos y + sin y cos z + sin z cos x is nothing, at one height.
void gyroid(const Box2& b, double period, double z, std::vector<Line>& out) {
    const double step = std::max(period / 16, std::max(b.hi.x - b.lo.x, b.hi.y - b.lo.y) / 3000), q = kTau / period;
    const double x0 = (std::floor(b.lo.x / step) - 1) * step, y0 = (std::floor(b.lo.y / step) - 1) * step;
    const auto nx = static_cast<size_t>((b.hi.x - x0) / step) + 3, ny = static_cast<size_t>((b.hi.y - y0) / step) + 3;
    const auto x = [&](size_t i) { return x0 + static_cast<double>(i) * step; };
    const auto y = [&](size_t j) { return y0 + static_cast<double>(j) * step; };
    std::vector<double> sx(nx), cx(nx), f(nx * ny);
    for (size_t i = 0; i < nx; ++i) sx[i] = std::sin(q * x(i)), cx[i] = std::cos(q * x(i));
    const double sz = std::sin(q * z), cz = std::cos(q * z);
    for (size_t j = 0; j < ny; ++j) {
        const double sy = std::sin(q * y(j)), cy = std::cos(q * y(j));
        for (size_t i = 0; i < nx; ++i) f[j * nx + i] = sx[i] * cy + sy * cz + sz * cx[i];
    }
    // The curve crosses the grid's edges: 2k from a corner to the right, 2k + 1 upward.
    std::vector<std::array<int, 2>> next(2 * nx * ny, {-1, -1});
    std::vector<int> met;
    const auto pair = [&](size_t a, size_t c) {
        for (const auto& [p, r] : {std::pair{a, c}, std::pair{c, a}}) {
            if (next[p][0] < 0) met.push_back(static_cast<int>(p));
            next[p][next[p][0] < 0 ? 0 : 1] = static_cast<int>(r);
        }
    };
    for (size_t j = 0; j + 1 < ny; ++j)
        for (size_t i = 0; i + 1 < nx; ++i) {
            const size_t k = j * nx + i;
            const double v0 = f[k], v1 = f[k + 1], v2 = f[k + nx + 1], v3 = f[k + nx];
            const bool s0 = v0 > 0, s1 = v1 > 0, s2 = v2 > 0, s3 = v3 > 0;
            if (s0 == s1 && s1 == s2 && s2 == s3) continue;
            const size_t low = 2 * k, right = 2 * (k + 1) + 1, top = 2 * (k + nx), left = 2 * k + 1;
            size_t e[4];
            size_t n = 0;
            if (s0 != s1) e[n++] = low;
            if (s1 != s2) e[n++] = right;
            if (s2 != s3) e[n++] = top;
            if (s3 != s0) e[n++] = left;
            if (n == 2) pair(e[0], e[1]);
            else if ((v0 + v1 + v2 + v3 > 0) == s0) pair(low, right), pair(top, left);
            else pair(left, low), pair(right, top);
        }
    const auto place = [&](int e) {
        const size_t k = static_cast<size_t>(e) / 2, i = k % nx, j = k / nx;
        const bool up = e % 2 != 0;
        const double a = f[k], c = f[up ? k + nx : k + 1], t = a / (a - c) * step;
        return up ? V2{x(i), y(j) + t} : V2{x(i) + t, y(j)};
    };
    std::vector<char> used(next.size(), 0);
    // First those with ends, at the box's border, then rings.
    for (const bool open : {true, false})
        for (const int e : met) {
            if (used[static_cast<size_t>(e)] || (open && next[static_cast<size_t>(e)][1] >= 0)) continue;
            Line l;
            int at = e;
            while (at >= 0) {
                used[static_cast<size_t>(at)] = 1;
                l.push_back(place(at));
                const auto& n = next[static_cast<size_t>(at)];
                at = n[0] >= 0 && !used[static_cast<size_t>(n[0])] ? n[0] : n[1] >= 0 && !used[static_cast<size_t>(n[1])] ? n[1] : -1;
            }
            if (!open) l.push_back(l.front());
            out.push_back(std::move(l));
        }
}

}  // namespace

std::vector<std::vector<V2>> infill(const geo::Rings& where, Pattern pattern, double share, double width, int layer, double z) {
    Region region(where);
    share = std::min(share, 1.0);
    if (region.empty() || !(share > 0)) return {};
    const Box2& b = region.box();
    // How far apart one way's beads are, were there no other way.
    const double gap = width / share;
    double reach = 3 * gap;
    std::vector<Line> lines;
    switch (pattern) {
        case Pattern::Grid:
            for (const double a : {kPi / 4, -kPi / 4}) straight(b, a, 2 * gap, lines);
            break;
        case Pattern::Triangles:
            for (const double a : {0.0, kPi / 3, -kPi / 3}) straight(b, a, 3 * gap, lines);
            break;
        case Pattern::Honeycomb: honeycomb(b, 4 / (1.5 * std::sqrt(3.0)) * gap, width, lines); break;
        // A gyroid has 3.09 of surface in a cube of one period, which a cut shows pi / 4 of.
        case Pattern::Gyroid: gyroid(b, 2.43 * gap, z, lines); break;
        default:
            straight(b, layer % 2 ? kPi / 4 : -kPi / 4, gap, lines);
            reach = 2 * gap;
    }
    std::vector<Piece> pieces;
    for (const Line& l : lines) region.clip(l, pieces);
    return region.joined(pieces, reach);
}

}  // namespace bro::cad
