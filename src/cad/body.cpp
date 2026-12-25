// What hangs together how, worked out from a labelled mesh: the faces, edges and
// corners of a solid, and their exact places.

#include "cad/body.h"

#include <cstdio>
#include <map>
#include <numeric>
#include <set>
#include <unordered_map>

namespace bro::cad {

namespace {

uint64_t key(uint32_t a, uint32_t b) { return static_cast<uint64_t>(a) << 32 | b; }

using Halves = std::unordered_map<uint64_t, uint32_t>;

Halves halves(const Body& b) {
    Halves h;
    h.reserve(b.tri.size() * 3);
    for (uint32_t t = 0; t < b.tri.size(); ++t)
        for (size_t i = 0; i < 3; ++i) h[key(b.tri[t][i], b.tri[t][(i + 1) % 3])] = t;
    return h;
}

struct Groups {
    std::vector<uint32_t> of;  // each triangle's group
    std::vector<uint32_t> face;  // a face each group had
    std::vector<std::set<std::string>> tags;
};

// Triangles that touch across an edge and are on one surface are one face.
Groups group(const Body& b, const Halves& h) {
    std::unordered_map<uint64_t, bool> known;
    const auto one = [&](uint32_t i, uint32_t j) {
        if (i == j) return true;
        if (i > j) std::swap(i, j);
        const auto [it, fresh] = known.try_emplace(key(i, j), false);
        if (fresh) it->second = same(*b.faces[i].s, *b.faces[j].s) * b.faces[i].sense * b.faces[j].sense == 1;
        return it->second;
    };
    Groups g;
    g.of.assign(b.tri.size(), ~0u);
    std::vector<uint32_t> stack;
    for (uint32_t s = 0; s < b.tri.size(); ++s) {
        if (g.of[s] != ~0u) continue;
        const auto id = static_cast<uint32_t>(g.face.size());
        g.face.push_back(b.of[s]);
        g.tags.emplace_back();
        std::set<uint32_t> from;
        g.of[s] = id;
        stack.push_back(s);
        while (!stack.empty()) {
            const uint32_t t = stack.back();
            stack.pop_back();
            from.insert(b.of[t]);
            for (size_t i = 0; i < 3; ++i) {
                const auto it = h.find(key(b.tri[t][(i + 1) % 3], b.tri[t][i]));
                if (it == h.end() || g.of[it->second] != ~0u || !one(b.of[t], b.of[it->second])) continue;
                g.of[it->second] = id;
                stack.push_back(it->second);
            }
        }
        for (const uint32_t f : from) g.tags[id].insert(b.faces[f].tags.begin(), b.faces[f].tags.end());
    }
    return g;
}

double areaOf(const Body& b, uint32_t t) {
    const auto& v = b.tri[t];
    return len(cross(b.p[v[1]] - b.p[v[0]], b.p[v[2]] - b.p[v[0]])) / 2;
}

// Strips too thin to be faces, left where facets that ought to coincide did not to
// the last bit, become part of the face they border most. True when there were any.
bool absorb(Body& b, const Groups& g, const Halves& h) {
    std::vector<double> area(g.face.size(), 0), round(g.face.size(), 0);
    std::vector<std::map<uint32_t, double>> border(g.face.size());
    for (uint32_t t = 0; t < b.tri.size(); ++t) {
        area[g.of[t]] += areaOf(b, t);
        for (size_t i = 0; i < 3; ++i) {
            const auto it = h.find(key(b.tri[t][(i + 1) % 3], b.tri[t][i]));
            if (it == h.end() || g.of[it->second] == g.of[t]) continue;
            const double l = len(b.p[b.tri[t][i]] - b.p[b.tri[t][(i + 1) % 3]]);
            round[g.of[t]] += l;
            border[g.of[t]][b.of[it->second]] += l;
        }
    }
    bool any = false;
    std::vector<uint32_t> to(g.face.size(), ~0u);
    for (size_t i = 0; i < area.size(); ++i) {
        if (border[i].empty() || 2 * area[i] > 1e-5 * round[i]) continue;
        double most = -1;
        for (const auto& [f, l] : border[i])
            if (l > most) most = l, to[i] = f;
        any = true;
    }
    if (any)
        for (uint32_t t = 0; t < b.tri.size(); ++t)
            if (to[g.of[t]] != ~0u) b.of[t] = to[g.of[t]];
    return any;
}

std::string called(const Face& f) {
    return std::string("a ") + f.s->name() + " face" + (f.tags.empty() ? "" : " (" + f.tags.front() + ")");
}

// The curve an edge is on, and where on it each of its vertices is.
void curveOf(Body& b, Edge& e, bool settled) {
    std::vector<V3> pts;
    for (const uint32_t v : e.verts) pts.push_back(b.x[v]);
    const SurfacePtr &s0 = b.faces[static_cast<size_t>(e.f0)].s, &s1 = b.faces[static_cast<size_t>(e.f1)].s;
    e.exact = settled;
    const double near = std::max(1e-4 * std::min({1.0, s0->bend(), s1->bend()}), 10 * b.tol);
    V3 p = pts[pts.size() / 2];
    if (pts.size() == 2) {
        p = lerp(pts[0], pts[1], 0.5);
        settle({s0.get(), s1.get()}, p);
    }
    const auto broken = [&] {
        e.c = settled ? Curve::meeting(pts, s0, s1) : Curve::broken(pts);
        e.ts = e.c.at_;
    };
    if (!settled || !meet(*s0, *s1, p, pts, near, e.c)) {
        broken();
    } else {
        e.ts.clear();
        for (size_t i = 0; i < pts.size(); ++i) {
            double t = e.c.nearest(pts[i]);
            if (i && e.c.turns()) t = turnFrom(t, e.ts.back() - kPi);
            e.ts.push_back(t);
        }
        if (e.ts.back() < e.ts.front()) {  // the curve runs as the edge does
            if (e.c.kind == CurveKind::Line) e.c.f.x = -e.c.f.x;
            else e.c.f.z = -e.c.f.z;
            e.c.f.y = -e.c.f.y;
            for (double& t : e.ts) t = -t;
        }
        const bool onward = std::is_sorted(e.ts.begin(), e.ts.end());
        if (!onward || e.ts.back() - e.ts.front() < 1e-12) broken();
        for (size_t i = e.ring ? 0 : 1; i + 1 < e.verts.size(); ++i) b.x[e.verts[i]] = e.c.at(e.ts[i]);
    }
    e.t0 = e.ts.front();
    e.t1 = e.ts.back();
    const V3 q = e.at(0.5), t = e.along(0.5);
    const V3 n0 = b.faces[static_cast<size_t>(e.f0)].out(q), n1 = b.faces[static_cast<size_t>(e.f1)].out(q);
    e.angle = std::atan2(len(cross(n0, n1)), dot(n0, n1));
    // Where a spline touches a face is found less nearly than where a cylinder does.
    e.smooth = e.angle < (e.c.kind == CurveKind::Meeting && b.tol > 2 * kTol ? kTouch : 0.003);
    e.convex = dot(n1, cross(n0, t)) < 0;
}

// Does a spline surface that comes by here several times (a coil beside the next) have
// a place close to `q` that looks the way `c` of a facet `wide` across?
bool passes(const Face& f, V3 q, V3 c, double wide) {
    if (f.s->kind != SurfaceKind::Nurbs) return false;
    const V3 way = c * static_cast<double>(f.sense);
    const V2 at = f.s->n->nearest(q, &way);
    V3 du, dv;
    const V3 p = f.s->n->at(at.x, at.y, &du, &dv);
    return dot(cross(du, dv), way) > 0 && len(p - q) < 0.05 * wide;
}

// How much of the skin faces the wrong way once its vertices are in place.
bool agrees(const Body& b) {
    double all = 0, wrong = 0;
    for (size_t t = 0; t < b.tri.size(); ++t) {
        const auto& v = b.tri[t];
        const V3 c = cross(b.x[v[1]] - b.x[v[0]], b.x[v[2]] - b.x[v[0]]);
        const double a = len(c);
        all += a;
        if (a < 1e-14) continue;
        const Face& f = b.faces[b.of[t]];
        const V3 q = (b.x[v[0]] + b.x[v[1]] + b.x[v[2]]) * (1.0 / 3);
        const double wide = std::max({len(b.x[v[1]] - b.x[v[0]]), len(b.x[v[2]] - b.x[v[1]]), len(b.x[v[0]] - b.x[v[2]])});
        if (dot(c, f.out(q)) <= 0 && !passes(f, q, c, wide)) wrong += a;
    }
    return wrong <= 1e-3 * all;
}

}  // namespace

double Edge::length() const {
    if (c.kind == CurveKind::Line) return std::abs(t1 - t0);
    if (c.kind == CurveKind::Circle) return c.r * std::abs(t1 - t0);
    double once = 0, twice = 0;
    for (size_t i = 0; i + 1 < ts.size(); ++i) {
        const V3 a = c.at(ts[i]), z = c.at(ts[i + 1]), m = c.at((ts[i] + ts[i + 1]) / 2);
        once += len(z - a);
        twice += len(m - a) + len(z - m);
    }
    return c.kind == CurveKind::Broken ? once : (4 * twice - once) / 3;
}

Bounds Body::box() const {
    Bounds r;
    for (const auto& t : tri)
        for (const uint32_t v : t) r.add(p[v]);
    return r;
}

void Body::tag(const std::string& feature) {
    for (Face& f : faces)
        for (std::string& t : f.tags)
            if (!t.empty() && t[0] == ':') t = feature + t;
}

std::vector<std::vector<uint32_t>> Body::facesOfVertex() const {
    std::vector<std::vector<uint32_t>> r(p.size());
    for (size_t t = 0; t < tri.size(); ++t)
        for (const uint32_t v : tri[t])
            if (std::find(r[v].begin(), r[v].end(), of[t]) == r[v].end()) r[v].push_back(of[t]);
    return r;
}

std::vector<std::vector<std::pair<int, bool>>> Body::loops(int face) const {
    std::vector<std::vector<std::pair<int, bool>>> r;
    std::multimap<uint32_t, std::pair<int, bool>> from;
    for (size_t i = 0; i < edges.size(); ++i) {
        const Edge& e = edges[i];
        if (e.f0 != face && e.f1 != face) continue;
        const std::pair<int, bool> one{static_cast<int>(i), e.f0 == face};
        if (e.ring) r.push_back({one});
        else from.emplace(one.second ? e.verts.front() : e.verts.back(), one);
    }
    while (!from.empty()) {
        std::vector<std::pair<int, bool>> ring;
        const uint32_t start = from.begin()->first;
        uint32_t at = start;
        do {
            const auto it = from.find(at);
            if (it == from.end()) fail("the edges of a face do not close");
            ring.push_back(it->second);
            const Edge& e = edges[static_cast<size_t>(it->second.first)];
            at = it->second.second ? e.verts.back() : e.verts.front();
            from.erase(it);
        } while (at != start);
        r.push_back(std::move(ring));
    }
    return r;
}

void requireSolid(const Body& b, const std::string& what) {
    if (b.tri.empty()) fail(what + ": nothing is left");
    const Halves h = halves(b);
    double volume = 0;
    if (h.size() != b.tri.size() * 3) fail(what + ": the outcome is not a solid (an edge is used twice)");
    const V3 o = b.p[b.tri[0][0]];
    for (const auto& t : b.tri) {
        for (size_t i = 0; i < 3; ++i) {
            if (!finite(b.p[t[i]])) fail(what + ": a number is not finite");
            if (!h.count(key(t[(i + 1) % 3], t[i]))) fail(what + ": the outcome does not close");
        }
        volume += dot(b.p[t[0]] - o, cross(b.p[t[1]] - o, b.p[t[2]] - o)) / 6;
    }
    if (!(volume > 0)) fail(what + ": the outcome has no inside; the outline may cross itself");
}

void finish(Body& b) {
    // Only vertices that are used.
    {
        std::vector<uint32_t> to(b.p.size(), ~0u);
        std::vector<V3> p;
        for (auto& t : b.tri)
            for (uint32_t& v : t) {
                if (to[v] == ~0u) to[v] = static_cast<uint32_t>(p.size()), p.push_back(b.p[v]);
                v = to[v];
            }
        b.p.swap(p);
    }
    const Halves h = halves(b);
    Groups g = group(b, h);
    for (int i = 0; i < 4 && absorb(b, g, h); ++i) g = group(b, h);
    std::vector<Face> faces;
    for (size_t i = 0; i < g.face.size(); ++i) {
        Face f = b.faces[g.face[i]];
        f.tags.assign(g.tags[i].begin(), g.tags[i].end());
        faces.push_back(std::move(f));
    }
    b.faces.swap(faces);
    b.of = g.of;
    b.exact = true;
    b.why.clear();
    b.edges.clear();

    // The mesh's edges between two faces, each with the lower face on its left.
    struct Piece {
        uint32_t u, v, f0, f1;
        bool used = false;
    };
    std::vector<Piece> pieces;
    std::vector<uint32_t> degree(b.p.size(), 0);
    std::unordered_multimap<uint32_t, size_t> starting;
    for (uint32_t t = 0; t < b.tri.size(); ++t)
        for (size_t i = 0; i < 3; ++i) {
            const uint32_t u = b.tri[t][i], v = b.tri[t][(i + 1) % 3];
            const auto it = h.find(key(v, u));
            if (it == h.end()) fail("the faces do not close");
            const uint32_t f0 = b.of[t], f1 = b.of[it->second];
            if (f0 >= f1) continue;
            starting.emplace(u, pieces.size());
            pieces.push_back({u, v, f0, f1});
            ++degree[u];
            ++degree[v];
        }
    const auto follow = [&](size_t i, bool ring) {
        Edge e;
        e.f0 = static_cast<int>(pieces[i].f0);
        e.f1 = static_cast<int>(pieces[i].f1);
        e.ring = ring;
        e.verts.push_back(pieces[i].u);
        for (;;) {
            pieces[i].used = true;
            e.verts.push_back(pieces[i].v);
            if (degree[pieces[i].v] != 2) break;
            const auto [lo, hi] = starting.equal_range(pieces[i].v);
            size_t next = pieces.size();
            for (auto it = lo; it != hi; ++it)
                if (!pieces[it->second].used) next = it->second;
            if (next == pieces.size()) break;
            i = next;
        }
        b.edges.push_back(std::move(e));
    };
    for (size_t i = 0; i < pieces.size(); ++i)
        if (!pieces[i].used && degree[pieces[i].u] != 2) follow(i, false);
    for (size_t i = 0; i < pieces.size(); ++i)
        if (!pieces[i].used) follow(i, true);

    // Every vertex onto the surfaces of all its faces.
    b.x = b.p;
    const double size = b.scale(), most = std::max(b.tol, 1e-9 * size);
    const auto around = b.facesOfVertex();
    std::vector<char> lost(b.p.size(), 0);
    std::map<std::string, std::string> where;  // between which faces, and the first such place
    for (size_t v = 0; v < b.p.size(); ++v) {
        std::vector<const Surface*> on;
        double room = 1e-5 * size + 10 * b.tol;
        for (const uint32_t f : around[v]) {
            const Surface* s = b.faces[f].s.get();
            if (std::any_of(on.begin(), on.end(), [&](const Surface* o) { return o == s || same(*o, *s) != 0; })) continue;
            on.push_back(s);
            if (!s->flat()) room = std::max(room, 0.03 * s->bend());
        }
        V3 x = b.p[v];
        // Where a spline touches a face the place is as good as it is, if it is on both.
        double off = kInf;
        if (on.size() > 1 && std::any_of(on.begin(), on.end(), [](const Surface* s) { return s->kind == SurfaceKind::Nurbs; })) off = settle(on, x, kTouchCut);
        if (!(off <= most && len(x - b.p[v]) <= room)) {
            x = b.p[v];
            off = settle(on, x);
        }
        if (off <= most && len(x - b.p[v]) <= room) {
            b.x[v] = x;
            continue;
        }
        lost[v] = 1;
        b.exact = false;
        std::string w;
        for (size_t i = 0; i < around[v].size() && i < 3; ++i) w += (i ? ", " : "") + called(b.faces[around[v][i]]);
        if (where.size() >= 4 || where.count(w)) continue;
        char at[160];
        std::snprintf(at, sizeof at, " at %.4f, %.4f, %.4f (%.2g off %zu surfaces, moved by %.2g)", b.p[v].x, b.p[v].y, b.p[v].z, off, on.size(), len(x - b.p[v]));
        where.emplace(w, at);
    }
    for (Edge& e : b.edges) curveOf(b, e, std::none_of(e.verts.begin(), e.verts.end(), [&](uint32_t v) { return lost[v] != 0; }));
    if (!b.exact) {
        b.why = "no exact corner or edge was found between ";
        for (auto it = where.begin(); it != where.end(); ++it) b.why += (it == where.begin() ? "" : "; ") + it->first + it->second;
    } else if (!agrees(b)) {
        b.exact = false;
        b.why = "the exact surfaces do not bound the solid that the mesh does";
        b.x = b.p;
        for (Edge& e : b.edges) curveOf(b, e, false);
    }
}

}  // namespace bro::cad
