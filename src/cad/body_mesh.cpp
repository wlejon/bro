// Triangles over faces: flat ones between rings, curved ones from their borders,
// and the skin of a solid as fine as it is asked for.

#include "cad/body.h"

#include <unordered_map>
#include <unordered_set>

namespace bro::cad {

namespace {

uint64_t pairKey(uint32_t a, uint32_t b) { return a < b ? static_cast<uint64_t>(a) << 32 | b : static_cast<uint64_t>(b) << 32 | a; }

double ringArea(const std::vector<V2>& r) {
    double s = 0;
    for (size_t i = 0; i < r.size(); ++i) s += cross(r[i], r[(i + 1) % r.size()]);
    return s / 2;
}

bool holds(const std::vector<V2>& r, V2 p) {
    bool in = false;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++)
        if ((r[i].y > p.y) != (r[j].y > p.y) && p.x < (r[j].x - r[i].x) * (p.y - r[i].y) / (r[j].y - r[i].y) + r[i].x) in = !in;
    return in;
}

// Splits every triangle whose edges have a middle in `mid`.
void split(std::vector<std::array<uint32_t, 3>>& tri, std::vector<uint32_t>* of, const std::unordered_map<uint64_t, uint32_t>& mid) {
    std::vector<std::array<uint32_t, 3>> out;
    std::vector<uint32_t> outOf;
    out.reserve(tri.size() * 2);
    for (size_t t = 0; t < tri.size(); ++t) {
        auto v = tri[t];
        uint32_t m[3];
        int n = 0;
        for (size_t i = 0; i < 3; ++i) {
            const auto it = mid.find(pairKey(v[i], v[(i + 1) % 3]));
            m[i] = it == mid.end() ? ~0u : it->second;
            n += m[i] != ~0u;
        }
        const size_t before = out.size();
        if (n == 0) out.push_back(v);
        else if (n == 3) {
            out.push_back({v[0], m[0], m[2]});
            out.push_back({m[0], v[1], m[1]});
            out.push_back({m[2], m[1], v[2]});
            out.push_back({m[0], m[1], m[2]});
        } else {
            // Turned until the first edge is split and, of two, the second as well.
            while (m[0] == ~0u || (n == 2 && m[1] == ~0u)) {
                v = {v[1], v[2], v[0]};
                const uint32_t k = m[0];
                m[0] = m[1], m[1] = m[2], m[2] = k;
            }
            if (n == 1) {
                out.push_back({v[0], m[0], v[2]});
                out.push_back({m[0], v[1], v[2]});
            } else {
                out.push_back({m[0], v[1], m[1]});
                out.push_back({v[0], m[0], m[1]});
                out.push_back({v[0], m[1], v[2]});
            }
        }
        if (of) outOf.insert(outOf.end(), out.size() - before, (*of)[t]);
    }
    tri.swap(out);
    if (of) of->swap(outOf);
}

// Turns the edges within a flat outline until no triangle's circle holds the corner
// beyond its edge. A triangulation may join three places of one arc of the border;
// on a ball such a triangle lies in the plane of the arc, on what is there, and the
// middles of its edges fall on the border again. `id` is which vertex each place is:
// where a face goes once round, one vertex has two, and no two are joined twice.
void turnEdges(const std::vector<V2>& p, const std::vector<uint32_t>& id, std::vector<std::array<uint32_t, 3>>& tri) {
    std::unordered_set<uint64_t> joined;
    for (const auto& t : tri)
        for (size_t i = 0; i < 3; ++i) joined.insert(pairKey(id[t[i]], id[t[(i + 1) % 3]]));
    const auto key = [](uint32_t a, uint32_t b) { return static_cast<uint64_t>(a) << 32 | b; };
    std::unordered_map<uint64_t, uint32_t> at;   // the triangle to the left of an edge
    std::vector<std::pair<uint32_t, uint32_t>> todo;
    for (uint32_t t = 0; t < tri.size(); ++t)
        for (size_t i = 0; i < 3; ++i) {
            const uint32_t a = tri[t][i], b = tri[t][(i + 1) % 3];
            if (!at.try_emplace(key(a, b), t).second) return;
            if (a < b) todo.push_back({a, b});
            else todo.push_back({b, a});
        }
    const auto third = [&](uint32_t t, uint32_t a, uint32_t b) {
        for (const uint32_t v : tri[t])
            if (v != a && v != b) return v;
        return a;
    };
    for (size_t left = 100 * tri.size(); !todo.empty() && left > 0; --left) {
        const auto [a, b] = todo.back();
        todo.pop_back();
        const auto l = at.find(key(a, b)), r = at.find(key(b, a));
        if (l == at.end() || r == at.end()) continue;
        const uint32_t s = l->second, t = r->second, c = third(s, a, b), d = third(t, a, b);
        if (c == d) continue;
        const V2 u = p[a] - p[d], v = p[b] - p[d], w = p[c] - p[d];
        const double uu = dot(u, u), vv = dot(v, v), ww = dot(w, w), size = uu + vv + ww;
        const double in = uu * cross(v, w) - vv * cross(u, w) + ww * cross(u, v);
        if (!(in > 1e-10 * size * size)) continue;
        if (!(cross(p[d] - p[a], p[c] - p[a]) > 1e-12 * size && cross(p[b] - p[d], p[c] - p[d]) > 1e-12 * size)) continue;
        if (id[c] == id[d] || !joined.insert(pairKey(id[c], id[d])).second) continue;
        joined.erase(pairKey(id[a], id[b]));
        at.erase(key(a, b));
        at.erase(key(b, a));
        tri[s] = {a, d, c};
        tri[t] = {d, b, c};
        at[key(a, d)] = at[key(d, c)] = at[key(c, a)] = s;
        at[key(d, b)] = at[key(b, c)] = at[key(c, d)] = t;
        for (const auto& e : {std::pair{a, d}, std::pair{d, b}, std::pair{b, c}, std::pair{c, a}}) todo.push_back(e);
    }
}

// Splits edges within a face until they keep to the surface.
void fit(const Surface& s, std::vector<V3>& pts, std::vector<std::array<uint32_t, 3>>& tri) {
    if (s.flat()) return;
    const double chord = 1.3 * s.bend() * (1 - std::cos(kStep / 2));
    for (int pass = 0; pass < 10; ++pass) {
        std::unordered_map<uint64_t, int> uses;
        for (const auto& t : tri)
            for (size_t i = 0; i < 3; ++i) ++uses[pairKey(t[i], t[(i + 1) % 3])];
        std::unordered_map<uint64_t, uint32_t> mid;
        for (const auto& [k, n] : uses) {
            if (n != 2) continue;  // the border stays as it is given
            const V3 a = pts[static_cast<uint32_t>(k >> 32)], b = pts[static_cast<uint32_t>(k)], m = (a + b) * 0.5, on = s.nearest(m);
            // An edge right across a tube or a ball leads nowhere by its middle.
            if (len(on - m) <= chord || !finite(on)) continue;
            mid[k] = static_cast<uint32_t>(pts.size());
            pts.push_back(on);
        }
        if (mid.empty() || tri.size() > 400000) return;
        split(tri, nullptr, mid);
    }
}

}  // namespace

uint32_t Maker::face(Surface s, int sense, std::string tag) {
    Face f;
    f.s = std::make_shared<const Surface>(std::move(s));
    f.sense = sense;
    if (!tag.empty()) f.tags.push_back(std::move(tag));
    b.faces.push_back(std::move(f));
    return static_cast<uint32_t>(b.faces.size() - 1);
}

void Maker::quad(uint32_t i, uint32_t j, uint32_t k, uint32_t l, uint32_t f) {
    // Cut the way that keeps nearer to a bent surface.
    if (i != j && j != k && k != l && l != i && len(b.p[j] - b.p[l]) < len(b.p[i] - b.p[k]) * (1 - 1e-9)) {
        tri(i, j, l, f);
        tri(j, k, l, f);
    } else {
        tri(i, j, k, f);
        tri(i, k, l, f);
    }
}

void Maker::flat(const std::vector<std::vector<uint32_t>>& rings, V3 out, uint32_t f) {
    if (rings.empty()) return;
    const Frame at = Frame::axis(b.p[rings[0][0]], out);
    std::vector<std::vector<V2>> flat;
    std::vector<uint32_t> ids;
    for (const auto& r : rings) {
        std::vector<V2> q;
        for (const uint32_t v : r) {
            const V3 l = at.local(b.p[v]);
            q.push_back({l.x, l.y});
        }
        flat.push_back(std::move(q));
    }
    for (size_t i = 0; i < rings.size(); ++i) {
        int deep = 0;
        for (size_t j = 0; j < rings.size(); ++j)
            if (j != i && holds(flat[j], flat[i][0])) ++deep;
        auto r = rings[i];
        if ((ringArea(flat[i]) > 0) != (deep % 2 == 0)) {
            std::reverse(r.begin(), r.end());
            std::reverse(flat[i].begin(), flat[i].end());
        }
        ids.insert(ids.end(), r.begin(), r.end());
    }
    for (const auto& t : triangulate(flat)) tri(ids[t[0]], ids[t[1]], ids[t[2]], f);
}

Body Maker::done(const std::string& what) {
    requireSolid(b, what);
    finish(b);
    return std::move(b);
}

void meshFace(const Surface& s, int sense, const std::vector<std::vector<uint32_t>>& rings, std::vector<V3>& pts, std::vector<std::array<uint32_t, 3>>& out) {
    if (rings.empty()) fail(std::string("a ") + s.name() + " face without a border is not read");
    std::vector<std::vector<V2>> flat;
    std::vector<std::vector<uint32_t>> ids;

    if (s.kind == SurfaceKind::Sphere) {
        // Seen from a point of the ball beyond the first ring, all of it is a plane.
        V3 up;
        for (size_t i = 0; i < rings[0].size(); ++i) up += cross(pts[rings[0][i]] - s.f.o, pts[rings[0][(i + 1) % rings[0].size()]] - s.f.o);
        const Frame f = Frame::axis(s.f.o, len(up) > 1e-12 ? up * static_cast<double>(sense) : s.f.z);
        for (const auto& r : rings) {
            std::vector<V2> q;
            for (const uint32_t v : r) {
                const V3 l = f.local(pts[v]);
                const double k = 2 / std::max(1 + l.z / s.r, 1e-9);
                q.push_back({l.x * k * sense, l.y * k});
            }
            flat.push_back(std::move(q));
            ids.push_back(r);
        }
    } else {
        double pu = 0, pv = 0;  // how far round each way is once round
        if (s.kind == SurfaceKind::Nurbs) {
            if (s.n->roundU()) pu = s.n->u1() - s.n->u0();
            if (s.n->roundV()) pv = s.n->v1() - s.n->v0();
        } else if (!s.flat() && s.kind != SurfaceKind::Helix) {
            pu = kTau;
            if (s.kind == SurfaceKind::Torus) pv = kTau;
        }
        const auto nearer = [](double x, double to, double period) { return period > 0 ? x - period * std::round((x - to) / period) : x; };
        std::vector<std::array<int, 2>> wound;
        for (const auto& r : rings) {
            std::vector<V2> q;
            for (size_t i = 0; i <= r.size(); ++i) {
                V2 t = s.uv(pts[r[i % r.size()]]);
                if (!q.empty()) t = {nearer(t.x, q.back().x, pu), nearer(t.y, q.back().y, pv)};
                q.push_back(t);
            }
            const V2 gone = q.back() - q.front();
            wound.push_back({pu > 0 ? static_cast<int>(std::lround(gone.x / pu)) : 0, pv > 0 ? static_cast<int>(std::lround(gone.y / pv)) : 0});
            flat.push_back(std::move(q));
            ids.push_back(r);
            ids.back().push_back(r[0]);
        }
        // A face that goes round the tube rather than the axis is turned a quarter.
        const bool across = std::any_of(wound.begin(), wound.end(), [](const auto& w) { return w[1] != 0; });
        const double period = across ? pv : pu, other = across ? pu : pv;
        for (size_t i = 0; i < flat.size(); ++i) {
            if (across) wound[i] = {wound[i][1], -wound[i][0]};
            wound[i][0] *= sense;
            for (V2& p : flat[i]) {
                if (across) p = {p.y, -p.x};
                p.x *= sense;
            }
        }
        // Now the face is to the left. Rings that go once round are joined in one,
        // or to the tip or pole that the face goes up to.
        size_t a = flat.size(), z = flat.size();
        for (size_t i = 0; i < flat.size(); ++i) {
            if (wound[i][1] != 0 || std::abs(wound[i][0]) > 1) fail(std::string("a ") + s.name() + " face winds in a way that is not read");
            if (wound[i][0] == 1) a = i;
            if (wound[i][0] == -1) z = i;
        }
        std::vector<V2> whole;
        std::vector<uint32_t> wholeIds;
        if (a < flat.size() || z < flat.size()) {
            const bool both = a < flat.size() && z < flat.size();
            const size_t first = a < flat.size() ? a : z;
            whole = flat[first];
            wholeIds = ids[first];
            if (both) {
                auto q = flat[z];
                auto qi = ids[z];
                q.pop_back();
                qi.pop_back();
                // Begun where the first ring ended, so that the join is short.
                size_t best = 0;
                double d = kInf;
                for (size_t i = 0; i < q.size(); ++i) {
                    const double e = std::abs(nearer(q[i].x, whole.back().x, period) - whole.back().x);
                    if (e < d) d = e, best = i;
                }
                std::rotate(q.begin(), q.begin() + static_cast<std::ptrdiff_t>(best), q.end());
                std::rotate(qi.begin(), qi.begin() + static_cast<std::ptrdiff_t>(best), qi.end());
                q.push_back(q[0]);
                qi.push_back(qi[0]);
                double up = 0;
                if (other > 0) up = turnFrom((q[0].y - whole.back().y) * kTau / other, 0) * other / kTau - (q[0].y - whole.back().y);
                V2 last = whole.back();
                for (size_t i = 0; i < q.size(); ++i) {
                    q[i] = {nearer(q[i].x, last.x, period), q[i].y + up};
                    last = q[i];
                }
                // The last is a whole turn back from the first.
                q.back().x = q.front().x - period;
                whole.insert(whole.end(), q.begin(), q.end());
                wholeIds.insert(wholeIds.end(), qi.begin(), qi.end());
            } else {
                if (s.kind != SurfaceKind::Cone) fail(std::string("a ") + s.name() + " face is open at one end");
                const double v = -s.r / std::tan(s.a);
                const auto tip = static_cast<uint32_t>(pts.size());
                pts.push_back(s.tip());
                whole.push_back({whole.back().x, v});
                whole.push_back({whole.front().x, v});
                wholeIds.insert(wholeIds.end(), 2, tip);
            }
        }
        std::vector<std::vector<V2>> kept;
        std::vector<std::vector<uint32_t>> keptIds;
        if (!whole.empty()) kept.push_back(whole), keptIds.push_back(wholeIds);
        for (size_t i = 0; i < flat.size(); ++i) {
            if (wound[i][0] != 0) continue;
            flat[i].pop_back();
            ids[i].pop_back();
            kept.push_back(flat[i]);
            keptIds.push_back(ids[i]);
        }
        // Holes beside the outline, not a turn away from it.
        size_t outer = 0;
        if (whole.empty())
            for (size_t i = 1; i < kept.size(); ++i)
                if (ringArea(kept[i]) > ringArea(kept[outer])) outer = i;
        const auto middle = [](const std::vector<V2>& r) {
            V2 lo{kInf, kInf}, hi{-kInf, -kInf};
            for (const V2& p : r) lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)}, hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
            return (lo + hi) * 0.5;
        };
        const V2 m = middle(kept[outer]);
        for (size_t i = 0; i < kept.size(); ++i) {
            if (i == outer) continue;
            const V2 c = middle(kept[i]);
            const double dx = nearer(c.x, m.x, period) - c.x, dy = nearer(c.y, m.y, other) - c.y;
            for (V2& p : kept[i]) p = {p.x + dx, p.y + dy};
        }
        flat.swap(kept);
        ids.swap(keptIds);
        // Both ways in lengths, near enough for the triangles to be good ones.
        if (!s.flat() && s.kind != SurfaceKind::Nurbs) {
            const double kx = across ? std::abs(s.r2) : std::max(std::abs(s.r), 1e-3), ky = across ? std::abs(s.r) : s.kind == SurfaceKind::Torus ? std::abs(s.r2) : 1;
            for (auto& r : flat)
                for (V2& p : r) p = {p.x * kx, p.y * ky};
        }
    }
    std::vector<uint32_t> all;
    for (const auto& r : ids) all.insert(all.end(), r.begin(), r.end());
    std::vector<std::array<uint32_t, 3>> made, plain = triangulate(flat);
    if (!s.flat()) {
        std::vector<V2> places;
        for (const auto& r : flat) places.insert(places.end(), r.begin(), r.end());
        turnEdges(places, all, plain);
    }
    for (const auto& t : plain) {
        const std::array<uint32_t, 3> v{all[t[0]], all[t[1]], all[t[2]]};
        if (v[0] != v[1] && v[1] != v[2] && v[2] != v[0]) made.push_back(v);
    }
    fit(s, pts, made);
    out.insert(out.end(), made.begin(), made.end());
}

Skin skin(const Body& b, double chord) {
    Skin s;
    s.p = b.x;
    s.tri = b.tri;
    s.of = b.of;
    if (!b.exact || !(chord > 0)) return s;
    struct Along {
        int edge;
        uint32_t from;
        double t0, t1;  // at `from`, and at the other end
    };
    std::unordered_map<uint64_t, Along> along;
    for (size_t e = 0; e < b.edges.size(); ++e)
        for (size_t i = 0; i + 1 < b.edges[e].verts.size(); ++i) {
            const uint32_t u = b.edges[e].verts[i], v = b.edges[e].verts[i + 1];
            along[pairKey(u, v)] = {static_cast<int>(e), u, b.edges[e].ts[i], b.edges[e].ts[i + 1]};
        }
    for (int pass = 0; pass < 8 && s.tri.size() < 4000000; ++pass) {
        std::unordered_map<uint64_t, uint32_t> mid;
        std::unordered_map<uint64_t, char> seen;
        for (size_t t = 0; t < s.tri.size(); ++t)
            for (size_t i = 0; i < 3; ++i) {
                const uint32_t u = s.tri[t][i], v = s.tri[t][(i + 1) % 3];
                const uint64_t k = pairKey(u, v);
                if (!seen.try_emplace(k, 1).second) continue;
                const V3 m = (s.p[u] + s.p[v]) * 0.5;
                const auto it = along.find(k);
                V3 on;
                if (it != along.end()) {
                    on = b.edges[static_cast<size_t>(it->second.edge)].c.at((it->second.t0 + it->second.t1) / 2);
                } else {
                    const Surface& f = *b.faces[s.of[t]].s;
                    if (f.flat()) continue;
                    on = f.nearest(m);
                }
                if (len(on - m) <= chord || !finite(on)) continue;
                const auto id = static_cast<uint32_t>(s.p.size());
                s.p.push_back(on);
                mid[k] = id;
                if (it != along.end()) {
                    const Along a = it->second;
                    const uint32_t to = a.from == u ? v : u;
                    const double tm = (a.t0 + a.t1) / 2;
                    along[pairKey(a.from, id)] = {a.edge, a.from, a.t0, tm};
                    along[pairKey(id, to)] = {a.edge, id, tm, a.t1};
                }
            }
        if (mid.empty()) break;
        split(s.tri, &s.of, mid);
    }
    return s;
}

}  // namespace bro::cad
