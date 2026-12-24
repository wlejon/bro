#include "dynamics/thin.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <utility>

namespace bro::dynamics {

namespace {

using V = double[3];

void sub(const double* a, const double* b, double* o) { for (int k = 0; k < 3; k++) o[k] = a[k] - b[k]; }
double dot(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double len(const double* a) { return std::sqrt(dot(a, a)); }
double area2(const double* a, const double* b) {
    const V c = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    return len(c);
}
double cot(const double* a, const double* b) { return dot(a, b) / std::max(1e-12, area2(a, b)); }

void put(std::vector<std::uint8_t>& out, const void* p, std::size_t n) {
    const auto* c = static_cast<const std::uint8_t*>(p);
    out.insert(out.end(), c, c + n);
}

// Of a triangle's area over an edge of it, as the width that edge carries: a strip of squares cut
// across then gives as it is told to.
constexpr double kWide = 0.9;

}  // namespace

bool Thin::sound(const ThinDesc& d) {
    const std::size_t n = d.points.size() / 3;
    if (d.points.size() % 3 || d.triangles.size() % 3 || n < 2 || n > 1u << 20) return false;
    for (float p : d.points) if (!std::isfinite(p)) return false;
    for (float p : {d.radius, d.mass, d.density}) if (!std::isfinite(p) || !(p > 0)) return false;
    for (float p : {d.friction, d.stretch, d.bend, d.damping, d.drag, d.strength}) if (!std::isfinite(p) || p < 0) return false;
    if (d.closed && n < 3) return false;
    const auto apart = [&](std::size_t a, std::size_t b) {
        const float* p = &d.points[3 * a];
        const float* q = &d.points[3 * b];
        return p[0] != q[0] || p[1] != q[1] || p[2] != q[2];
    };
    if (d.triangles.empty()) {
        for (std::size_t i = 0; i + 1 < n; i++) if (!apart(i, i + 1)) return false;
        return !d.closed || apart(0, n - 1);
    }
    std::vector<bool> used(n, false);
    for (std::size_t t = 0; t < d.triangles.size(); t += 3) {
        const std::int32_t* i = &d.triangles[t];
        for (int k = 0; k < 3; k++) {
            if (i[k] < 0 || static_cast<std::size_t>(i[k]) >= n) return false;
            used[static_cast<std::size_t>(i[k])] = true;
        }
        for (int k = 0; k < 3; k++)
            if (i[k] == i[(k + 1) % 3] || !apart(static_cast<std::size_t>(i[k]), static_cast<std::size_t>(i[(k + 1) % 3]))) return false;
    }
    return std::find(used.begin(), used.end(), false) == used.end();
}

Thin::Thin(ThinDesc d) : desc(std::move(d)) {
    const std::size_t n = desc.points.size() / 3;
    x.assign(desc.points.begin(), desc.points.end());
    v.assign(3 * n, 0.0);
    along_.assign(n, 0.0);
    std::vector<double> share(n, 0.0);  // of the length, or of the area
    const auto at = [&](std::int32_t i) { return &x[3 * static_cast<std::size_t>(i)]; };
    const auto edge = [&](std::int32_t a, std::int32_t b) {
        V e;
        sub(at(b), at(a), e);
        edges.push_back({a, b, len(e)});
        return edges.back().rest;
    };
    const auto finish = [&](Bend& b) {
        V s = {0, 0, 0};
        for (int k = 0; k < 4; k++) if (b.p[k] >= 0) for (int e = 0; e < 3; e++) s[e] += b.c[k] * at(b.p[k])[e];
        b.rest = desc.keepShape ? len(s) : 0.0;
        bends.push_back(b);
    };
    double all = 0;
    if (!sheet()) {
        const std::int32_t last = static_cast<std::int32_t>(n) - 1;
        for (std::int32_t i = 0; i < last; i++) {
            const double l = edge(i, i + 1);
            along_[static_cast<std::size_t>(i) + 1] = along_[static_cast<std::size_t>(i)] + l;
        }
        if (desc.closed) edge(last, 0);
        for (const Edge& e : edges) {
            share[static_cast<std::size_t>(e.a)] += e.rest / 2;
            share[static_cast<std::size_t>(e.b)] += e.rest / 2;
            all += e.rest;
        }
        length_ = all;
        if (desc.bend > 0) {
            const std::size_t turns = desc.closed ? edges.size() : edges.size() - 1;
            for (std::size_t i = 0; i < turns; i++) {
                const Edge &e = edges[i], &f = edges[(i + 1) % edges.size()];
                const double l = (e.rest + f.rest) / 2;
                Bend b;
                b.p[0] = e.a; b.p[1] = e.b; b.p[2] = f.b;
                b.c[0] = 1 / e.rest; b.c[2] = 1 / f.rest; b.c[1] = -(b.c[0] + b.c[2]);
                b.compliance = l / desc.bend;
                finish(b);
            }
        }
    } else {
        source.resize(n);
        for (std::size_t i = 0; i < n; i++) source[i] = static_cast<std::int32_t>(i);
        weave();
        return;
    }
    w.resize(n);
    for (std::size_t i = 0; i < n; i++) w[i] = all / (static_cast<double>(desc.mass) * std::max(share[i], 1e-9 * all));
}

// A sheet's edges, bends and masses from its triangles as they lay when made. The edges it has stay as
// they are, in their places.
void Thin::weave() {
    const auto& t = desc.triangles;
    const std::size_t n = desc.points.size() / 3;
    const auto side = [&](std::int32_t to, std::int32_t from, V o) {
        for (std::size_t k = 0; k < 3; k++) o[k] = static_cast<double>(desc.points[3 * static_cast<std::size_t>(to) + k]) - desc.points[3 * static_cast<std::size_t>(from) + k];
    };
    struct Seen { std::int32_t first; std::size_t edge; };
    std::map<std::pair<std::int32_t, std::int32_t>, Seen> seen;  // an edge, and its first triangle's other point; -2: none yet
    for (std::size_t i = 0; i < edges.size(); i++) seen.emplace(std::minmax(edges[i].a, edges[i].b), Seen{-2, i});
    std::vector<double> share(n, 0.0);
    double all = 0;
    bends.clear();
    for (Edge& e : edges) e.wide = 0;
    for (std::size_t i = 0; i < t.size(); i += 3) {
        V e, f;
        side(t[i + 1], t[i], e);
        side(t[i + 2], t[i], f);
        const double a = area2(e, f) / 2;
        all += a;
        for (std::size_t k = 0; k < 3; k++) share[static_cast<std::size_t>(t[i + k])] += a / 3;
        for (std::size_t k = 0; k < 3; k++) {
            const std::int32_t p = t[i + k], q = t[i + (k + 1) % 3], o = t[i + (k + 2) % 3];
            const auto key = std::minmax(p, q);
            const auto [it, fresh] = seen.try_emplace({key.first, key.second}, Seen{o, edges.size()});
            if (fresh) {
                V l;
                side(key.second, key.first, l);
                edges.push_back({key.first, key.second, len(l)});
            } else if (it->second.first == -2) {
                it->second.first = o;
            } else if (desc.bend > 0 && it->second.first >= 0 && it->second.first != o) {
                // Bergou's isometric bending of the two triangles about this edge.
                const std::int32_t s = it->second.first;
                V e0, e1, e2, e3, e4, r0;
                side(q, p, e0);
                side(s, p, e1);
                side(o, p, e2);
                side(s, q, e3);
                side(o, q, e4);
                for (int m = 0; m < 3; m++) r0[m] = -e0[m];
                const double c1 = cot(e0, e1), c2 = cot(e0, e2), c3 = cot(r0, e3), c4 = cot(r0, e4);
                Bend b;
                b.p[0] = p; b.p[1] = q; b.p[2] = s; b.p[3] = o;
                b.c[0] = c3 + c4; b.c[1] = c1 + c2; b.c[2] = -c1 - c3; b.c[3] = -c2 - c4;
                b.compliance = (area2(e0, e1) + area2(e0, e2)) / 2 / (3 * static_cast<double>(desc.bend));
                if (desc.keepShape) {
                    V c = {0, 0, 0};
                    for (int m = 0; m < 4; m++) for (std::size_t k2 = 0; k2 < 3; k2++) c[k2] += b.c[m] * desc.points[3 * static_cast<std::size_t>(b.p[m]) + k2];
                    b.rest = len(c);
                }
                bends.push_back(b);
                it->second.first = -1;
            }
            Edge& its = edges[it->second.edge];
            its.wide += kWide * a / its.rest;
        }
    }
    w.resize(n);
    for (std::size_t i = 0; i < n; i++) w[i] = all / (static_cast<double>(desc.mass) * std::max(share[i], 1e-9 * all));
    perArea_ = static_cast<double>(desc.mass) / all;
    margins();
}

double Thin::restDistance2(std::int32_t a, std::int32_t b) const {
    double s = 0;
    for (std::size_t k = 0; k < 3; k++) {
        const double e = static_cast<double>(desc.points[3 * static_cast<std::size_t>(a) + k]) - desc.points[3 * static_cast<std::size_t>(b) + k];
        s += e * e;
    }
    return s;
}

void Thin::hold(const Hold& h) {
    if (h.point < 0 || static_cast<std::size_t>(h.point) >= count()) return;
    const auto it = std::lower_bound(holds.begin(), holds.end(), h.point, [](const Hold& a, std::int32_t p) { return a.point < p; });
    if (it != holds.end() && it->point == h.point) *it = h;
    else holds.insert(it, h);
}

void Thin::lead(const std::vector<float>& to) {
    holds.resize(count());
    for (std::size_t i = 0; i < count(); i++) {
        Hold& h = holds[i];
        h.point = static_cast<std::int32_t>(i);
        h.body = 0xffffffffu;
        for (std::size_t e = 0; e < 3; e++) { h.from[e] = x[3 * i + e]; h.at[e] = to[3 * i + e]; }
    }
}

bool Thin::led() const {
    return holds.size() == count() && std::all_of(holds.begin(), holds.end(), [](const Hold& h) { return h.body == 0xffffffffu; });
}

void Thin::letGo(std::int32_t point) {
    std::erase_if(holds, [&](const Hold& h) { return h.point == point; });
}

void Thin::letGoOf(std::uint32_t body) {
    std::erase_if(holds, [&](const Hold& h) { return h.body == body; });
}

const Thin::Hold* Thin::held(std::int32_t point) const {
    for (const Hold& h : holds) if (h.point == point) return &h;
    return nullptr;
}

bool Thin::cut(std::int32_t edge) {
    if (sheet() || edge < 0 || static_cast<std::size_t>(edge) >= edges.size()) return false;
    Edge& e = edges[static_cast<std::size_t>(edge)];
    e.cut = true;
    e.pull = e.now = 0;
    return true;
}

void Thin::write(std::vector<std::uint8_t>& out) const {
    const std::uint32_t head[3] = {static_cast<std::uint32_t>(count()), static_cast<std::uint32_t>(edges.size()),
                                   static_cast<std::uint32_t>(holds.size())};
    put(out, head, sizeof head);
    put(out, x.data(), x.size() * sizeof(double));
    put(out, v.data(), v.size() * sizeof(double));
    if (tears()) {
        put(out, source.data(), source.size() * sizeof(std::int32_t));
        put(out, desc.triangles.data(), desc.triangles.size() * sizeof(std::int32_t));
        for (const Edge& e : edges) { put(out, &e.a, sizeof e.a); put(out, &e.b, sizeof e.b); }
    }
    for (const Edge& e : edges) {
        put(out, &e.pull, sizeof e.pull);
        put(out, &e.now, sizeof e.now);
        out.push_back(e.cut ? 1 : 0);
    }
    for (const Hold& h : holds) {
        put(out, &h.point, sizeof h.point);
        put(out, &h.body, sizeof h.body);
        put(out, h.at, sizeof h.at);
        put(out, h.from, sizeof h.from);
    }
}

bool Thin::read(const std::uint8_t* data, std::size_t size, std::size_t& pos, bool apply,
                const std::function<bool(std::uint32_t)>& bodyLives) {
    const auto get = [&](void* to, std::size_t n) {
        if (n > size || pos > size - n) return false;
        std::memcpy(to, data + pos, n);
        pos += n;
        return true;
    };
    std::uint32_t head[3];
    if (!get(head, sizeof head) || head[2] > head[0]) return false;
    // (What tears may have been in more pieces then, or in fewer.)
    if (!tears() && (head[0] != count() || head[1] != edges.size())) return false;
    if (head[0] > desc.triangles.size() + count() || head[1] > desc.triangles.size() + edges.size()) return false;
    const std::size_t n = head[0];
    std::vector<double> nx(3 * n), nv(3 * n);
    if (!get(nx.data(), nx.size() * sizeof(double)) || !get(nv.data(), nv.size() * sizeof(double))) return false;
    for (const auto* list : {&nx, &nv}) for (double p : *list) if (!std::isfinite(p)) return false;
    std::vector<Edge> ne = edges;
    std::unique_ptr<Thin> as;
    if (tears()) {
        std::vector<std::int32_t> from(n), tri(desc.triangles.size());
        ne.assign(head[1], {});
        if (!get(from.data(), n * sizeof(std::int32_t)) || !get(tri.data(), tri.size() * sizeof(std::int32_t))) return false;
        for (Edge& e : ne) {
            if (!get(&e.a, sizeof e.a) || !get(&e.b, sizeof e.b) || e.a < 0 || e.b <= e.a || static_cast<std::size_t>(e.b) >= n) return false;
        }
        if (from != source || tri != desc.triangles || edges.size() != ne.size() ||
            !std::equal(ne.begin(), ne.end(), edges.begin(), [](const Edge& a, const Edge& b) { return a.a == b.a && a.b == b.b; })) {
            as = pieced(from, tri, ne);
            if (!as) return false;
        }
        for (std::size_t i = 0; i < ne.size(); i++) ne[i].rest = (as ? as->edges : edges)[i].rest;
    }
    for (Edge& e : ne) {
        std::uint8_t cut = 0;
        if (!get(&e.pull, sizeof e.pull) || !get(&e.now, sizeof e.now) || !get(&cut, 1) || !std::isfinite(e.pull) ||
            !std::isfinite(e.now) || cut > 1) return false;
        e.cut = cut != 0;
    }
    std::vector<Hold> nh(head[2]);
    std::int32_t before = -1;
    for (Hold& h : nh) {
        if (!get(&h.point, sizeof h.point) || !get(&h.body, sizeof h.body) || !get(h.at, sizeof h.at) || !get(h.from, sizeof h.from)) return false;
        if (h.point <= before || static_cast<std::size_t>(h.point) >= n) return false;
        if (h.body != 0xffffffffu && !bodyLives(h.body)) return false;
        for (double p : {h.at[0], h.at[1], h.at[2], h.from[0], h.from[1], h.from[2]}) if (!std::isfinite(p)) return false;
        before = h.point;
    }
    if (apply) {
        if (as) {
            as->torn = torn + 1;
            as->begun = begun;
            *this = std::move(*as);
        }
        x = std::move(nx);
        v = std::move(nv);
        edges = std::move(ne);
        holds = std::move(nh);
    }
    return true;
}

}  // namespace bro::dynamics
