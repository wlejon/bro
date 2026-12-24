#include "dynamics/thin.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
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

}  // namespace

bool Thin::sound(const ThinDesc& d) {
    const std::size_t n = d.points.size() / 3;
    if (d.points.size() % 3 || d.triangles.size() % 3 || n < 2 || n > 1u << 20) return false;
    for (float p : d.points) if (!std::isfinite(p)) return false;
    for (float p : {d.radius, d.mass}) if (!std::isfinite(p) || !(p > 0)) return false;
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
        const auto& t = desc.triangles;
        std::map<std::pair<std::int32_t, std::int32_t>, std::int32_t> seen;  // an edge's first triangle's other point
        for (std::size_t i = 0; i < t.size(); i += 3) {
            V e, f;
            sub(at(t[i + 1]), at(t[i]), e);
            sub(at(t[i + 2]), at(t[i]), f);
            const double a = area2(e, f) / 2;
            all += a;
            for (int k = 0; k < 3; k++) share[static_cast<std::size_t>(t[i + static_cast<std::size_t>(k)])] += a / 3;
            for (std::size_t k = 0; k < 3; k++) {
                const std::int32_t p = t[i + k], q = t[i + (k + 1) % 3], o = t[i + (k + 2) % 3];
                const auto key = std::minmax(p, q);
                const auto [it, first] = seen.try_emplace({key.first, key.second}, o);
                if (first) {
                    edge(key.first, key.second);
                } else if (desc.bend > 0 && it->second >= 0 && it->second != o) {
                    // Bergou's isometric bending of the two triangles about this edge.
                    const std::int32_t s = it->second;
                    V e0, e1, e2, e3, e4, r0;
                    sub(at(q), at(p), e0);
                    sub(at(s), at(p), e1);
                    sub(at(o), at(p), e2);
                    sub(at(s), at(q), e3);
                    sub(at(o), at(q), e4);
                    for (int m = 0; m < 3; m++) r0[m] = -e0[m];
                    const double c1 = cot(e0, e1), c2 = cot(e0, e2), c3 = cot(r0, e3), c4 = cot(r0, e4);
                    Bend b;
                    b.p[0] = p; b.p[1] = q; b.p[2] = s; b.p[3] = o;
                    b.c[0] = c3 + c4; b.c[1] = c1 + c2; b.c[2] = -c1 - c3; b.c[3] = -c2 - c4;
                    b.compliance = (area2(e0, e1) + area2(e0, e2)) / 2 / (3 * static_cast<double>(desc.bend));
                    finish(b);
                    it->second = -1;
                }
            }
        }
    }
    w.resize(n);
    for (std::size_t i = 0; i < n; i++) w[i] = all / (static_cast<double>(desc.mass) * std::max(share[i], 1e-9 * all));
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
    if (!get(head, sizeof head) || head[0] != count() || head[1] != edges.size() || head[2] > count()) return false;
    std::vector<double> nx(x.size()), nv(v.size());
    if (!get(nx.data(), nx.size() * sizeof(double)) || !get(nv.data(), nv.size() * sizeof(double))) return false;
    for (const auto* list : {&nx, &nv}) for (double p : *list) if (!std::isfinite(p)) return false;
    std::vector<Edge> ne = edges;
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
        if (h.point <= before || static_cast<std::size_t>(h.point) >= count()) return false;
        if (h.body != 0xffffffffu && !bodyLives(h.body)) return false;
        for (double p : {h.at[0], h.at[1], h.at[2], h.from[0], h.from[1], h.from[2]}) if (!std::isfinite(p)) return false;
        before = h.point;
    }
    if (apply) {
        x = std::move(nx);
        v = std::move(nv);
        edges = std::move(ne);
        holds = std::move(nh);
    }
    return true;
}

}  // namespace bro::dynamics
