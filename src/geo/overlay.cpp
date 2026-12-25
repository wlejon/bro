#include "geo/overlay.h"

#include "geo/box_clip.h"
#include "geo/locate.h"

#include <algorithm>
#include <cstdlib>
#include <set>

namespace bro::geo {

namespace {

struct Gp {  // on the grid; within 2^29 of zero, so that no product overflows
    int32_t x = 0, y = 0;
    friend bool operator==(Gp a, Gp b) { return a.x == b.x && a.y == b.y; }
    friend bool operator<(Gp a, Gp b) { return a.x != b.x ? a.x < b.x : a.y < b.y; }
};
uint64_t keyOf(Gp p) { return uint64_t{static_cast<uint32_t>(p.x)} << 32 | static_cast<uint32_t>(p.y); }

/// Positive when `c` is left of the way from `a` to `b`.
int64_t orient(Gp a, Gp b, Gp c) {
    return int64_t{b.x - a.x} * (c.y - a.y) - int64_t{b.y - a.y} * (c.x - a.x);
}

struct Edge {
    Gp u, v;  // u < v
    int32_t turn[2] = {0, 0};   // what crossing it upward adds to each operand's winding
    int32_t below[2] = {0, 0};
};

class Overlay {
public:
    Overlay(const Rings& a, const Rings& b) {
        Box all;
        for (const Rings* rs : {&a, &b})
            for (const auto& r : *rs)
                for (const Pt& p : r) all.add(p);
        if (all.empty()) return;
        middle_ = all.middle();
        const double half = std::max({all.x1 - all.x0, all.y1 - all.y0, 1e-300}) / 2;
        // A power of two: whole numbers stay exact.
        scale_ = std::ldexp(1.0, std::clamp(28 - std::ilogb(half), -900, 900));
        for (const Rings* rs : {&a, &b})
            for (const auto& r : *rs) take(r, rs == &b);
        node();
        wind();
    }

    Rings rings(Op op, Fill fill) const {
        const auto in = [&](const int32_t* w) {
            const bool a = fill == Fill::NonZero ? w[0] != 0 : w[0] > 0, b = w[1] != 0;
            return op == Op::Union ? a || b : op == Op::Intersection ? a && b : a && !b;
        };
        struct Way {
            Gp from, to;
        };
        std::vector<Way> ways;  // with the inside on the left
        for (const Edge& e : edges_) {
            const int32_t above[2] = {e.below[0] + e.turn[0], e.below[1] + e.turn[1]};
            const bool up = in(above);
            if (up == in(e.below)) continue;
            ways.push_back(up ? Way{e.u, e.v} : Way{e.v, e.u});
        }
        std::sort(ways.begin(), ways.end(), [](const Way& a, const Way& b) { return a.from < b.from; });
        std::vector<uint8_t> used(ways.size());
        Rings out;
        std::vector<Gp> path;
        std::unordered_map<uint64_t, size_t> on;  // the path's vertices
        for (size_t s = 0; s < ways.size(); ++s) {
            if (used[s]) continue;
            path.clear();
            on.clear();
            for (size_t e = s; e != ways.size();) {
                used[e] = 1;
                const auto [it, fresh] = on.try_emplace(keyOf(ways[e].from), path.size());
                if (!fresh) {  // back where it was: that loop is a ring of its own
                    const size_t from = it->second;
                    emit(out, std::span<const Gp>(path).subspan(from));
                    for (size_t i = from + 1; i < path.size(); ++i) on.erase(keyOf(path[i]));
                    path.resize(from);
                }
                path.push_back(ways[e].from);
                const Gp at = ways[e].to, back = ways[e].from;
                // The first way out, clockwise from the way back, that is not used.
                size_t next = ways.size();
                for (auto k = static_cast<size_t>(std::lower_bound(ways.begin(), ways.end(), at, [](const Way& w, Gp p) { return w.from < p; }) - ways.begin());
                     k < ways.size() && ways[k].from == at; ++k)
                    if (!used[k] && (next == ways.size() || sooner(at, back, ways[k].to, ways[next].to))) next = k;
                e = next;
            }
            emit(out, path);
        }
        return out;
    }

private:
    struct Seg {
        Gp p, q;
        uint8_t of;
    };

    Gp grid(Pt p) const {
        return {static_cast<int32_t>(std::lround((p.x - middle_.x) * scale_)), static_cast<int32_t>(std::lround((p.y - middle_.y) * scale_))};
    }

    void take(const std::vector<Pt>& r, bool second) {
        if (r.size() < 3) return;
        Gp last = grid(r.back());
        for (const Pt& p : r) {
            const Gp g = grid(p);
            given_.try_emplace(keyOf(g), p);
            if (!(g == last)) segs_.push_back({last, g, second});
            last = g;
        }
    }

    static Box boxOf(Gp p, Gp q) {
        Box b;
        b.add(Pt{double(p.x), double(p.y)});
        b.add(Pt{double(q.x), double(q.y)});
        return b;
    }

    // Every segment cut at each vertex and crossing whose grid cell it passes.
    void node() {
        std::vector<Box> boxes;
        boxes.reserve(segs_.size());
        for (const Seg& s : segs_) boxes.push_back(boxOf(s.p, s.q));
        std::vector<std::pair<uint32_t, Gp>> cuts;
        std::vector<Gp> cells;
        for (const Seg& s : segs_) cells.push_back(s.p);
        const auto sign = [](int64_t v) { return (v > 0) - (v < 0); };
        {
            const BoxTree tree(boxes);
            for (uint32_t i = 0; i < segs_.size(); ++i)
                tree.query(boxes[i], [&](uint32_t j) {
                    if (j <= i) return;
                    const Seg &s = segs_[i], &t = segs_[j];
                    const int64_t a = orient(s.p, s.q, t.p), b = orient(s.p, s.q, t.q);
                    if (sign(a) * sign(b) >= 0 || sign(orient(t.p, t.q, s.p)) * sign(orient(t.p, t.q, s.q)) >= 0) return;
                    const double k = static_cast<double>(a) / (static_cast<double>(a) - static_cast<double>(b));
                    const Gp x{static_cast<int32_t>(std::lround(t.p.x + k * (double(t.q.x) - t.p.x))),
                               static_cast<int32_t>(std::lround(t.p.y + k * (double(t.q.y) - t.p.y)))};
                    cuts.emplace_back(i, x);
                    cuts.emplace_back(j, x);
                    cells.push_back(x);
                });
        }
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
        {
            std::vector<Box> at;
            at.reserve(cells.size());
            for (const Gp c : cells) at.push_back(boxOf(c, c));
            const BoxTree tree(at);
            for (uint32_t i = 0; i < segs_.size(); ++i) {
                const Seg& s = segs_[i];
                const int64_t reach = std::abs(int64_t{s.q.x} - s.p.x) + std::abs(int64_t{s.q.y} - s.p.y);
                tree.query(boxes[i], [&](uint32_t c) {
                    if (cells[c] == s.p || cells[c] == s.q) return;
                    if (2 * std::abs(orient(s.p, s.q, cells[c])) <= reach) cuts.emplace_back(i, cells[c]);
                });
            }
        }
        const auto along = [&](const std::pair<uint32_t, Gp>& c) {
            const Seg& s = segs_[c.first];
            return int64_t{s.q.x - s.p.x} * (c.second.x - s.p.x) + int64_t{s.q.y - s.p.y} * (c.second.y - s.p.y);
        };
        std::sort(cuts.begin(), cuts.end(), [&](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            const int64_t x = along(a), y = along(b);
            return x != y ? x < y : a.second < b.second;
        });
        size_t c = 0;
        for (uint32_t i = 0; i < segs_.size(); ++i) {
            Gp from = segs_[i].p;
            for (; c < cuts.size() && cuts[c].first == i; ++c) {
                edge(from, cuts[c].second, segs_[i].of);
                from = cuts[c].second;
            }
            edge(from, segs_[i].q, segs_[i].of);
        }
        segs_ = {};
        // By where they begin, then from the lowest up; equal ones become one.
        std::sort(edges_.begin(), edges_.end(), [](const Edge& a, const Edge& b) {
            if (!(a.u == b.u)) return a.u < b.u;
            const int64_t o = orient(a.u, a.v, b.v);
            return o != 0 ? o > 0 : a.v < b.v;
        });
        size_t n = 0;
        for (size_t i = 0; i < edges_.size();) {
            Edge e = edges_[i];
            for (++i; i < edges_.size() && edges_[i].u == e.u && edges_[i].v == e.v; ++i)
                for (int k = 0; k < 2; ++k) e.turn[k] += edges_[i].turn[k];
            if (e.turn[0] || e.turn[1]) edges_[n++] = e;
        }
        edges_.resize(n);
    }

    void edge(Gp p, Gp q, uint8_t of) {
        if (p == q) return;
        Edge e;
        const bool forward = p < q;
        e.u = forward ? p : q;
        e.v = forward ? q : p;
        e.turn[of] = forward ? 1 : -1;
        edges_.push_back(e);
    }

    // A sweep to the right over the edges it stands on, lowest first: the winding
    // over an edge is the winding under the next one up.
    void wind() {
        const auto lower = [&](uint32_t i, uint32_t j) {
            const Edge &a = edges_[i], &b = edges_[j];
            if (a.u == b.u) return orient(a.u, a.v, b.v) > 0;
            if (a.u < b.u) return orient(a.u, a.v, b.u) > 0;
            return orient(b.u, b.v, a.u) < 0;
        };
        std::multiset<uint32_t, decltype(lower)> on(lower);
        using Place = typename std::multiset<uint32_t, decltype(lower)>::iterator;
        std::vector<Place> place(edges_.size());
        std::vector<uint32_t> ending(edges_.size());
        for (uint32_t i = 0; i < ending.size(); ++i) ending[i] = i;
        std::sort(ending.begin(), ending.end(), [&](uint32_t a, uint32_t b) { return edges_[a].v < edges_[b].v; });
        size_t gone = 0;
        for (uint32_t i = 0; i < edges_.size();) {
            const Gp at = edges_[i].u;
            for (; gone < ending.size() && !(at < edges_[ending[gone]].v); ++gone) on.erase(place[ending[gone]]);
            uint32_t end = i;
            for (; end < edges_.size() && edges_[end].u == at; ++end) place[end] = on.insert(end);
            for (; i < end; ++i) {
                if (place[i] == on.begin()) continue;
                const Edge& under = edges_[*std::prev(place[i])];
                for (int k = 0; k < 2; ++k) edges_[i].below[k] = under.below[k] + under.turn[k];
            }
        }
    }

    /// Clockwise around `at` from the way to `back`, `a` comes before `b`.
    static bool sooner(Gp at, Gp back, Gp a, Gp b) {
        const auto half = [&](Gp p) {
            const int64_t o = orient(at, back, p);
            return o < 0 ? 0 : o > 0 ? 2 : p == back ? 3 : 1;
        };
        const int ha = half(a), hb = half(b);
        return ha != hb ? ha < hb : orient(at, a, b) < 0;
    }

    void emit(Rings& out, std::span<const Gp> r) const {
        if (r.size() < 3) return;
        std::vector<Pt> ring;
        ring.reserve(r.size());
        for (size_t i = 0; i < r.size(); ++i) {
            if (const auto it = given_.find(keyOf(r[i])); it != given_.end()) {
                ring.push_back(it->second);
                continue;
            }
            const Gp a = r[i ? i - 1 : r.size() - 1], b = r[(i + 1) % r.size()];
            // A cut that the result does not turn at.
            if (r.size() > 3 && std::abs(orient(a, b, r[i])) <= std::abs(int64_t{b.x} - a.x) + std::abs(int64_t{b.y} - a.y)) continue;
            ring.push_back({r[i].x / scale_ + middle_.x, r[i].y / scale_ + middle_.y});
        }
        if (ring.size() >= 3) out.push_back(std::move(ring));
    }

    Pt middle_;
    double scale_ = 1;
    std::vector<Seg> segs_;
    std::vector<Edge> edges_;
    std::unordered_map<uint64_t, Pt> given_;
};

/// The mask's rings near a box, for one feature.
class Near {
public:
    Near(const Layer& mask, const std::vector<uint32_t>& features, Box b) {
        const double pad = std::max({b.x1 - b.x0, b.y1 - b.y0, std::fabs(b.x0) * 1e-9, std::fabs(b.y0) * 1e-9, 1e-9}) * 0.01;
        b = {b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad};
        for (const uint32_t f : features)
            for (auto& r : ringsOf(mask, f)) {
                clipRing(r, b);
                if (r.size() > 2) rings.push_back(std::move(r));
            }
    }

    bool holds(Pt p) const {  // nonzero, as `combine` has it
        int w = 0;
        for (const auto& r : rings)
            for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
                if ((r[i].y > p.y) == (r[j].y > p.y)) continue;
                if (p.x < (r[j].x - r[i].x) * (p.y - r[i].y) / (r[j].y - r[i].y) + r[i].x) w += r[i].y > p.y ? 1 : -1;
            }
        return w != 0;
    }

    /// The pieces of a line within (or without) the rings.
    void cut(const Layer& l, size_t part, bool outside, Layer& out) {
        if (edges_.empty()) {
            std::vector<Box> boxes;
            for (const auto& r : rings)
                for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
                    edges_.emplace_back(r[j], r[i]);
                    boxes.emplace_back().add(r[j]);
                    boxes.back().add(r[i]);
                }
            tree_ = BoxTree(boxes);
        }
        const uint32_t from = l.partAt[part], end = l.partAt[part + 1];
        const auto z = [&](uint32_t i) { return l.z.empty() ? kNaN : l.z[i]; };
        bool open = false, known = false, kept = false;
        std::vector<double> at;
        for (uint32_t i = from + 1; i < end; ++i) {
            const Pt p = l.pts[i - 1], q = l.pts[i], d{q.x - p.x, q.y - p.y};
            Box b;
            b.add(p);
            b.add(q);
            at.assign(1, 0.0);
            tree_.query(b, [&](uint32_t e) {
                const auto& [u, v] = edges_[e];
                const Pt g{v.x - u.x, v.y - u.y}, w{u.x - p.x, u.y - p.y};
                const double den = d.x * g.y - d.y * g.x;
                if (den == 0) {  // along it: both ends may be where it changes
                    const double len = d.x * d.x + d.y * d.y;
                    if (len > 0 && w.x * d.y == w.y * d.x)
                        for (const Pt& c : {u, v}) at.push_back(((c.x - p.x) * d.x + (c.y - p.y) * d.y) / len);
                    return;
                }
                const double t = (w.x * g.y - w.y * g.x) / den, s = (w.x * d.y - w.y * d.x) / den;
                if (s >= -1e-12 && s <= 1 + 1e-12) at.push_back(t);
            });
            std::sort(at.begin(), at.end());
            at.push_back(1.0);
            double t0 = 0;
            for (const double raw : at) {
                const double t1 = std::clamp(raw, 0.0, 1.0);
                if (t1 - t0 < 1e-12 && t1 < 1) continue;
                if (t1 <= t0) continue;
                // Between crossings nothing changes, nor from one segment to the next.
                if (at.size() > 2 || !known) {
                    const double m = (t0 + t1) / 2;
                    kept = holds({p.x + m * d.x, p.y + m * d.y}) != outside;
                    known = true;
                }
                if (kept) {
                    const auto height = [&](double t) { return t <= 0 ? z(i - 1) : t >= 1 ? z(i) : z(i - 1) + t * (z(i) - z(i - 1)); };
                    if (!open) out.point(t0 == 0 ? p : Pt{p.x + t0 * d.x, p.y + t0 * d.y}, height(t0));
                    out.point(t1 >= 1 ? q : Pt{p.x + t1 * d.x, p.y + t1 * d.y}, height(t1));
                } else if (open) out.closePart(Part::Line);
                open = kept;
                t0 = t1;
            }
            if (at.size() > 2) known = false;
        }
        if (open) out.closePart(Part::Line);
    }

    Rings rings;

private:
    std::vector<std::pair<Pt, Pt>> edges_;
    BoxTree tree_;
};

/// Feature `f` against some of the mask's, onto the feature `out` is building.
bool pieces(const Layer& l, size_t f, const Layer& mask, const std::vector<uint32_t>& by, bool outside, Layer& out) {
    const size_t before = out.kinds.size();
    Near near(mask, by, l.box(f));
    bool areas = false;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] == Part::Points) {
            for (uint32_t i = l.partAt[p]; i < l.partAt[p + 1]; ++i)
                if (near.holds(l.pts[i]) != outside) out.point(l.pts[i], l.z.empty() ? kNaN : l.z[i]);
            if (out.pts.size() > out.partAt.back()) out.closePart(Part::Points);
        } else if (l.kinds[p] == Part::Line) near.cut(l, p, outside, out);
        else areas = true;
    }
    if (areas) nestRings(out, combine(ringsOf(l, f), near.rings, outside ? Op::Difference : Op::Intersection));
    return out.kinds.size() > before;
}

std::vector<uint32_t> meeting(const BoxTree& tree, const Box& b) {
    std::vector<uint32_t> out;
    if (!b.empty()) tree.query(b, [&](uint32_t g) { out.push_back(g); });
    std::sort(out.begin(), out.end());
    return out;
}

void sameSystem(const Layer& a, const Layer& b) {
    if (a.epsg != b.epsg && !(a.geographic() && b.geographic()))
        fail("the layers are in different coordinate systems (" + std::to_string(a.epsg) + " and " + std::to_string(b.epsg) + ")");
}

}  // namespace

Rings combine(const Rings& a, const Rings& b, Op op, Fill fill) { return Overlay(a, b).rings(op, fill); }

Rings ringsOf(const Layer& l, size_t f) {
    Rings out;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] < Part::Outer) continue;
        const auto r = l.part(p);
        out.emplace_back(r.begin(), r.end());
        if ((ringArea(r) > 0) != (l.kinds[p] == Part::Outer)) std::reverse(out.back().begin(), out.back().end());
    }
    return out;
}

Layer clip(const Layer& l, const Layer& mask, bool outside) {
    sameSystem(l, mask);
    Locator where(mask);
    Layer out = l.shell();
    for (size_t f = 0; f < l.size(); ++f) {
        if (std::string_view(l.type(f)) == "Point") {
            bool in = false;
            where.at(l.pts[l.partAt[l.firstPart(f)]], [&](uint32_t) { in = true; });
            if (in != outside) out.copyFeature(l, f);
            continue;
        }
        const auto by = meeting(where.tree(), l.box(f));
        if (by.empty()) {
            if (outside) out.copyFeature(l, f);
            continue;
        }
        if (!pieces(l, f, mask, by, outside, out)) continue;
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

Layer intersect(const Layer& a, const Layer& b, const std::string& prefix) {
    sameSystem(a, b);
    const BoxTree tree = featureTree(b);
    Layer out = a.shell();
    for (size_t f = 0; f < a.size(); ++f)
        for (const uint32_t g : meeting(tree, a.box(f))) {
            if (!pieces(a, f, b, {g}, false, out)) continue;
            out.copyCells(a, f);
            out.copyCells(b, g, prefix);
            out.closeFeature();
        }
    return out;
}

Layer dissolve(const Layer& l, const std::string& column) {
    const Column* c = nullptr;
    if (!column.empty() && !(c = l.find(column))) fail("the layer has no property '" + column + "'");
    std::vector<std::vector<uint32_t>> groups;
    std::unordered_map<std::string, size_t> ids;
    for (uint32_t f = 0; f < l.size(); ++f) {
        std::string key;
        if (c) {
            const Cell v = c->at(f);
            key = std::to_string(v.kind) + v.text;
            if (v.kind < Cell::Text) putNumber(key, v.num, -1);
        }
        const auto [it, added] = ids.try_emplace(key, groups.size());
        if (added) groups.emplace_back();
        groups[it->second].push_back(f);
    }
    Layer out;
    out.name = l.name;
    out.epsg = l.epsg;
    for (const auto& g : groups) {
        Rings all;
        for (const uint32_t f : g) {
            for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
                if (l.kinds[p] < Part::Outer) out.copyPart(l, p);
            // A hole takes away its own outline's winding only, so it does not cut
            // into what another feature covers.
            for (auto& r : ringsOf(l, f)) all.push_back(std::move(r));
        }
        if (!all.empty()) nestRings(out, combine(all, {}, Op::Union, Fill::Positive));
        if (c) out.cell(column, c->at(g[0]));
        out.cell("count", Cell::number(static_cast<double>(g.size())));
        out.closeFeature();
    }
    return out;
}

Layer repair(const Layer& l) {
    Layer out = l.shell();
    for (size_t f = 0; f < l.size(); ++f) {
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
            if (l.kinds[p] < Part::Outer) out.copyPart(l, p);
        if (const Rings r = ringsOf(l, f); !r.empty()) nestRings(out, combine(r, {}, Op::Union));
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
