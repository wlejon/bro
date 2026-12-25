// Booleans. The mesh of facets goes through manifold, the library bromesh has its
// booleans from, whose outcome is a solid whatever the input touches or shares;
// each triangle comes back knowing the face it was cut from, and finish() finds
// the exact faces, edges and corners again.

#include "cad/body.h"

#ifdef BRO_CAD_MANIFOLD
#include <manifold/manifold.h>
#include <manifold/polygon.h>
#endif

#include <algorithm>
#include <map>
#include <numeric>
#include <set>
#include <unordered_map>

namespace bro::cad {

namespace {

#ifdef BRO_CAD_MANIFOLD

// The boolean goes by exact places, and what was put on a face is off it by the
// rounding of how the face was found: 4e-15 mm of air keep a boss from its block.
// So a solid takes over the corners of those before it where they are that near,
// however it is turned, and for its other corners the x, y and z.
class Levels {
public:
    explicit Levels(double scale) : near_(1e-10 * scale) {}
    void add(const Body& b) {
        corners_.insert(corners_.end(), b.p.begin(), b.p.end());
        std::sort(corners_.begin(), corners_.end(), [](const V3& p, const V3& q) { return p.x < q.x; });
        for (int k = 0; k < 3; ++k) {
            auto& l = at_[k];
            for (const V3& p : b.p) l.push_back(part(p, k));
            std::sort(l.begin(), l.end());
            l.erase(std::unique(l.begin(), l.end()), l.end());
        }
    }
    void take(Body& b) const {
        for (V3& p : b.p)
            if (!cornerAt(p)) p = {snapped(p.x, 0), snapped(p.y, 1), snapped(p.z, 2)};
    }

private:
    bool cornerAt(V3& p) const {
        const V3 from = p;
        double best = near_;
        bool found = false;
        for (auto it = std::lower_bound(corners_.begin(), corners_.end(), from.x - near_, [](const V3& q, double x) { return q.x < x; }); it != corners_.end() && it->x <= from.x + near_; ++it)
            if (const double d = len(*it - from); d <= best) best = d, p = *it, found = true;
        return found;
    }
    static double part(const V3& p, int k) { return k == 0 ? p.x : k == 1 ? p.y : p.z; }
    double snapped(double v, int k) const {
        const auto& l = at_[k];
        const auto hi = std::lower_bound(l.begin(), l.end(), v);
        double best = v, far = near_;
        if (hi != l.end() && *hi - v <= far) best = *hi, far = *hi - v;
        if (hi != l.begin() && v - *(hi - 1) < far) best = *(hi - 1);
        return best;
    }
    double near_;
    std::vector<V3> corners_;   // by x
    std::vector<double> at_[3];
};

manifold::Manifold toManifold(const Body& b, size_t faceFrom) {
    manifold::MeshGL64 m;
    m.numProp = 3;
    m.vertProperties.reserve(b.p.size() * 3);
    for (const V3& p : b.p) {
        m.vertProperties.push_back(p.x);
        m.vertProperties.push_back(p.y);
        m.vertProperties.push_back(p.z);
    }
    m.triVerts.reserve(b.tri.size() * 3);
    m.faceID.reserve(b.tri.size());
    for (size_t t = 0; t < b.tri.size(); ++t) {
        for (const uint32_t v : b.tri[t]) m.triVerts.push_back(v);
        m.faceID.push_back(faceFrom + b.of[t]);
    }
    manifold::Manifold r(m);
    if (r.Status() != manifold::Manifold::Error::NoError) fail("a part's mesh is not closed (manifold error " + std::to_string(static_cast<int>(r.Status())) + ")");
    return r;
}

void meshFrom(Body& out, const manifold::Manifold& r) {
    if (r.Status() != manifold::Manifold::Error::NoError) fail("the boolean gave no solid (manifold error " + std::to_string(static_cast<int>(r.Status())) + ")");
    const manifold::MeshGL64 m = r.GetMeshGL64();
    const size_t stride = static_cast<size_t>(m.numProp);
    for (size_t i = 0; i + stride <= m.vertProperties.size(); i += stride) out.p.push_back({m.vertProperties[i], m.vertProperties[i + 1], m.vertProperties[i + 2]});
    for (size_t t = 0; t * 3 < m.triVerts.size(); ++t) {
        out.tri.push_back({static_cast<uint32_t>(m.triVerts[t * 3]), static_cast<uint32_t>(m.triVerts[t * 3 + 1]), static_cast<uint32_t>(m.triVerts[t * 3 + 2])});
        out.of.push_back(static_cast<uint32_t>(m.faceID[t]));
    }
}

#endif

std::vector<uint32_t> shellsOf(const Body& b, size_t& count) {
    std::vector<uint32_t> up(b.p.size());
    std::iota(up.begin(), up.end(), 0u);
    const auto root = [&](uint32_t i) {
        while (up[i] != i) i = up[i] = up[up[i]];
        return i;
    };
    for (const auto& t : b.tri) {
        up[root(t[0])] = root(t[1]);
        up[root(t[1])] = root(t[2]);
    }
    std::unordered_map<uint32_t, uint32_t> id;
    std::vector<uint32_t> r(b.tri.size());
    for (size_t t = 0; t < b.tri.size(); ++t) r[t] = id.try_emplace(root(b.tri[t][0]), static_cast<uint32_t>(id.size())).first->second;
    count = id.size();
    return r;
}

std::vector<double> volumesOf(const Body& b, const std::vector<uint32_t>& shell, size_t count) {
    std::vector<double> v(count, 0);
    const V3 o = b.p.empty() ? V3{} : b.p[0];
    for (size_t t = 0; t < b.tri.size(); ++t) v[shell[t]] += dot(b.p[b.tri[t][0]] - o, cross(b.p[b.tri[t][1]] - o, b.p[b.tri[t][2]] - o)) / 6;
    return v;
}

#ifdef BRO_CAD_MANIFOLD

// Shells of next to no volume are where two faces that coincide were not quite one.
void dropCrumbs(Body& b) {
    size_t n = 0;
    const auto shell = shellsOf(b, n);
    if (n < 2) return;
    const auto v = volumesOf(b, shell, n);
    const double s = b.scale(), least = 1e-8 * s * s;
    size_t to = 0;
    for (size_t t = 0; t < b.tri.size(); ++t) {
        if (std::abs(v[shell[t]]) < least) continue;
        b.tri[to] = b.tri[t];
        b.of[to++] = b.of[t];
    }
    b.tri.resize(to);
    b.of.resize(to);
}

// Solids that stand end to end, the flat end of one the same as that of the other,
// become one without a boolean: both ends go, and the rims are joined. To a boolean
// such ends are two planes that cross all over by their rounding, and it leaves
// slivers between them.
void weld(std::vector<Body>& all, double scale) {
    using Rim = std::vector<std::pair<uint32_t, uint32_t>>;
    std::map<std::array<double, 3>, uint32_t> ids;
    std::vector<std::vector<uint32_t>> id(all.size());
    std::map<Rim, std::pair<size_t, uint32_t>> ends;   // whose they are: body and face
    std::vector<std::vector<char>> gone(all.size());
    std::vector<size_t> up(all.size());
    std::iota(up.begin(), up.end(), size_t{0});
    const auto root = [&](size_t i) {
        while (up[i] != i) i = up[i] = up[up[i]];
        return i;
    };
    bool any = false;
    for (size_t i = 0; i < all.size(); ++i) {
        const Body& b = all[i];
        gone[i].assign(b.faces.size(), 0);
        for (const V3& p : b.p) id[i].push_back(ids.try_emplace({p.x, p.y, p.z}, static_cast<uint32_t>(ids.size())).first->second);
        std::vector<std::set<std::pair<uint32_t, uint32_t>>> open(b.faces.size());
        for (size_t t = 0; t < b.tri.size(); ++t) {
            const uint32_t f = b.of[t];
            if (!b.faces[f].s->flat()) continue;
            for (size_t k = 0; k < 3; ++k) {
                const uint32_t u = id[i][b.tri[t][k]], v = id[i][b.tri[t][(k + 1) % 3]];
                if (!open[f].erase({v, u})) open[f].insert({u, v});
            }
        }
        for (uint32_t f = 0; f < open.size(); ++f) {
            if (open[f].empty()) continue;
            Rim back;
            for (const auto& [u, v] : open[f]) back.push_back({v, u});
            std::sort(back.begin(), back.end());
            if (const auto it = ends.find(back); it != ends.end() && it->second.first != i) {
                gone[i][f] = gone[it->second.first][it->second.second] = 1;
                up[root(i)] = root(it->second.first);
                ends.erase(it);
                any = true;
            } else {
                ends.emplace(Rim(open[f].begin(), open[f].end()), std::pair{i, f});
            }
        }
    }
    if (!any) return;
    std::map<size_t, std::vector<size_t>> groups;
    for (size_t i = 0; i < all.size(); ++i) groups[root(i)].push_back(i);
    std::vector<Body> out;
    for (const auto& [first, of] : groups) {
        // Those that are in one place somewhere else as well are for the boolean.
        bool apart = true;
        for (size_t i = 0; i < of.size() && apart; ++i)
            for (size_t j = i + 1; j < of.size() && apart; ++j) {
                const Body &a = all[of[i]], &b = all[of[j]];
                if (a.box().meets(b.box(), -1e-9 * scale)) apart = std::abs((toManifold(a, 0) ^ toManifold(b, 0)).Volume()) < 1e-8 * scale * scale;
            }
        if (of.size() == 1 || !apart) {
            for (const size_t i : of) out.push_back(std::move(all[i]));
            continue;
        }
        Body one;
        std::unordered_map<uint32_t, uint32_t> joined;   // the corners of the ends that went
        for (const size_t i : of) {
            const Body& b = all[i];
            std::vector<char> atEnd(b.p.size(), 0);
            for (size_t t = 0; t < b.tri.size(); ++t)
                if (gone[i][b.of[t]])
                    for (const uint32_t v : b.tri[t]) atEnd[v] = 1;
            std::vector<uint32_t> to(b.p.size());
            for (size_t v = 0; v < b.p.size(); ++v) {
                to[v] = static_cast<uint32_t>(one.p.size());
                if (atEnd[v]) to[v] = joined.try_emplace(id[i][v], to[v]).first->second;
                if (to[v] == one.p.size()) one.p.push_back(b.p[v]);
            }
            const auto from = static_cast<uint32_t>(one.faces.size());
            for (size_t t = 0; t < b.tri.size(); ++t) {
                if (gone[i][b.of[t]]) continue;
                one.tri.push_back({to[b.tri[t][0]], to[b.tri[t][1]], to[b.tri[t][2]]});
                one.of.push_back(from + b.of[t]);
            }
            one.faces.insert(one.faces.end(), b.faces.begin(), b.faces.end());
            one.threads.insert(one.threads.end(), b.threads.begin(), b.threads.end());
            one.tol = std::max(one.tol, b.tol);
        }
        out.push_back(std::move(one));
    }
    all = std::move(out);
}

Body settleOutcome(Body out, const char* what) {
    dropCrumbs(out);
    if (out.tri.empty()) fail(std::string(what) + ": nothing is left");
    finish(out);
    return out;
}

#endif

}  // namespace

#ifdef BRO_CAD_MANIFOLD

std::vector<std::array<uint32_t, 3>> triangulate(const std::vector<std::vector<V2>>& rings) {
    manifold::PolygonsIdx polys;
    int i = 0;
    for (const auto& r : rings) {
        manifold::SimplePolygonIdx one;
        for (const V2& p : r) one.push_back({manifold::vec2(p.x, p.y), i++});
        polys.push_back(std::move(one));
    }
    std::vector<std::array<uint32_t, 3>> out;
    for (const manifold::ivec3& t : manifold::TriangulateIdx(polys)) out.push_back({static_cast<uint32_t>(t.x), static_cast<uint32_t>(t.y), static_cast<uint32_t>(t.z)});
    return out;
}

Body combine(const Body& a, const Body& b, Op op) {
    Body out;
    out.tol = std::max(a.tol, b.tol);
    out.threads = a.threads;
    if (op == Op::Add) out.threads.insert(out.threads.end(), b.threads.begin(), b.threads.end());
    out.faces = a.faces;
    for (Face f : b.faces) {
        if (op == Op::Subtract) f.sense = -f.sense;
        out.faces.push_back(std::move(f));
    }
    const manifold::OpType kind = op == Op::Add ? manifold::OpType::Add : op == Op::Subtract ? manifold::OpType::Subtract : manifold::OpType::Intersect;
    Levels levels(std::max(a.scale(), b.scale()));
    levels.add(a);
    Body other = b;
    levels.take(other);
    meshFrom(out, toManifold(a, 0).Boolean(toManifold(other, a.faces.size()), kind));
    return settleOutcome(std::move(out), op == Op::Add ? "add" : op == Op::Subtract ? "subtract" : "intersect");
}

Body unite(const std::vector<Body>& all) {
    if (all.empty()) fail("nothing to unite");
    if (all.size() == 1) return all[0];
    Body out;
    std::vector<manifold::Manifold> parts;
    double scale = 0;
    for (const Body& b : all) scale = std::max(scale, b.scale());
    Levels levels(scale);
    std::vector<Body> each = all;
    for (Body& b : each) {
        levels.take(b);
        levels.add(b);
    }
    weld(each, scale);
    for (const Body& b : each) {
        out.tol = std::max(out.tol, b.tol);
        parts.push_back(toManifold(b, out.faces.size()));
        out.faces.insert(out.faces.end(), b.faces.begin(), b.faces.end());
        out.threads.insert(out.threads.end(), b.threads.begin(), b.threads.end());
    }
    meshFrom(out, manifold::Manifold::BatchBoolean(parts, manifold::OpType::Add));
    return settleOutcome(std::move(out), "unite");
}

#else

std::vector<std::array<uint32_t, 3>> triangulate(const std::vector<std::vector<V2>>&) { fail(kNoManifold); }
Body combine(const Body&, const Body&, Op) { fail(kNoManifold); }
Body unite(const std::vector<Body>&) { fail(kNoManifold); }

#endif

Body moved(const Body& b, const Motion& m) {
    if (!m.valid()) fail("a part is moved, turned, mirrored and scaled alike in all directions, and not otherwise");
    Body r = b;
    for (V3& p : r.p) p = m.point(p);
    for (V3& p : r.x) p = m.point(p);
    std::unordered_map<const Surface*, SurfacePtr> went;
    const auto carried = [&](const SurfacePtr& s) {
        SurfacePtr& to = went[s.get()];
        if (!to) to = std::make_shared<const Surface>(s->moved(m));
        return to;
    };
    for (Face& f : r.faces) f.s = carried(f.s);
    if (m.mirrored())
        for (auto& t : r.tri) std::swap(t[1], t[2]);
    r.tol = b.tol * std::max(1.0, m.scale());
    for (Thread& t : r.threads) {
        t.o = m.point(t.o);
        t.axis = norm(m.dir(t.axis));
        const double k = m.scale();
        t.major *= k, t.minor *= k, t.pitch *= k, t.length *= k;
        if (m.mirrored()) t.left = !t.left;
    }
    // Where no length changes, the edges found before are the edges.
    if (m.rigid())
        for (Edge& e : r.edges) e.c = e.c.moved(m, carried);
    else finish(r);
    return r;
}

std::vector<Body> lumps(const Body& b) {
    size_t n = 0;
    const auto shell = shellsOf(b, n);
    const auto volume = volumesOf(b, shell, n);
    // A hollow belongs to the smallest lump whose box holds it.
    std::vector<Bounds> box(n);
    for (size_t t = 0; t < b.tri.size(); ++t)
        for (const uint32_t v : b.tri[t]) box[shell[t]].add(b.p[v]);
    std::vector<size_t> owner(n);
    for (size_t i = 0; i < n; ++i) {
        owner[i] = i;
        if (volume[i] >= 0) continue;
        double least = kInf;
        for (size_t j = 0; j < n; ++j) {
            const V3 l = box[i].lo - box[j].lo, h = box[j].hi - box[i].hi;
            if (volume[j] > 0 && std::min({l.x, l.y, l.z, h.x, h.y, h.z}) > -kTol && volume[j] < least) least = volume[j], owner[i] = j;
        }
    }
    std::vector<Body> out;
    for (size_t i = 0; i < n; ++i) {
        if (owner[i] != i) continue;
        Body one;
        one.p = b.p;
        one.faces = b.faces;
        one.tol = b.tol;
        for (size_t t = 0; t < b.tri.size(); ++t)
            if (owner[shell[t]] == i) one.tri.push_back(b.tri[t]), one.of.push_back(b.of[t]);
        finish(one);
        out.push_back(std::move(one));
    }
    return out;
}

}  // namespace bro::cad
