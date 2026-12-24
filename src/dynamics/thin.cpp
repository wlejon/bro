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
    const auto at = [&](std::int32_t i) { return &x[3 * static_cast<std::size_t>(i)]; };
    const auto edge = [&](std::int32_t a, std::int32_t b) {
        V e;
        sub(at(b), at(a), e);
        edges.push_back({a, b, len(e)});
        return edges.back().rest;
    };
    if (!sheet()) {
        const std::int32_t last = static_cast<std::int32_t>(n) - 1;
        for (std::int32_t i = 0; i < last; i++) edge(i, i + 1);
        if (desc.closed) edge(last, 0);
        for (const Edge& e : edges) made_ += e.rest;
        span();
    } else {
        source.resize(n);
        for (std::size_t i = 0; i < n; i++) source[i] = static_cast<std::int32_t>(i);
        weave();
    }
}

void Thin::span() {
    const std::size_t n = count();
    std::vector<double> share(n, 0.0);  // of the length
    along_.assign(n, 0.0);
    length_ = 0;
    for (const Edge& e : edges) {
        share[static_cast<std::size_t>(e.a)] += e.rest / 2;
        share[static_cast<std::size_t>(e.b)] += e.rest / 2;
        length_ += e.rest;
        if (e.b > e.a) along_[static_cast<std::size_t>(e.b)] = along_[static_cast<std::size_t>(e.a)] + e.rest;
    }
    bends.clear();
    if (desc.bend > 0) {
        const std::size_t turns = desc.closed ? edges.size() : edges.size() - 1;
        for (std::size_t i = 0; i < turns; i++) {
            const Edge &e = edges[i], &f = edges[(i + 1) % edges.size()];
            Bend b;
            b.p[0] = e.a; b.p[1] = e.b; b.p[2] = f.b;
            b.c[0] = 1 / e.rest; b.c[2] = 1 / f.rest; b.c[1] = -(b.c[0] + b.c[2]);
            b.compliance = (e.rest + f.rest) / 2 / desc.bend;
            if (desc.keepShape) {
                V s = {0, 0, 0};
                for (int k = 0; k < 3; k++) for (int m = 0; m < 3; m++) s[m] += b.c[k] * x[3 * static_cast<std::size_t>(b.p[k]) + static_cast<std::size_t>(m)];
                b.rest = len(s);
            }
            bends.push_back(b);
        }
    }
    w.resize(n);
    for (std::size_t i = 0; i < n; i++) w[i] = made_ / (static_cast<double>(desc.mass) * std::max(share[i], 1e-9 * made_));
}

namespace {
constexpr double kShort = 0.25;   // of an edge as made, about: how short the last may be hauled
constexpr double kRoom = 0.75;    // and how long it is to be, before what the next step takes, and again as much at most
}  // namespace

// (`share`: how much of the step is over with this substep.)
void Thin::haul(double seconds, double share) {
    if (hauls == 0 && hauled == 0) return;
    Edge& e = edges.back();
    // (Where it has parted nothing more comes in but its end.)
    const double each = made_ / (static_cast<double>(desc.points.size()) / 3 - 1), least = std::min(e.rest, kShort * each);
    e.rest = std::max(least, e.rest - (hauled + (hauls - hauled) * share) * seconds);
    wound_ = true;
}

bool Thin::rewind(double seconds) {
    const bool still = hauls == 0 && hauled == 0;
    hauled = hauls;
    if (still) return false;
    const double each = made_ / (static_cast<double>(desc.points.size()) / 3 - 1), takes = std::max(0.0, hauls) * seconds;
    bool any = false;
    const auto end = [&](std::ptrdiff_t by) {   // (what holds its last point holds it still)
        const auto last = static_cast<std::int32_t>(count()) - 1;
        if (!holds.empty() && holds.back().point == last - static_cast<std::int32_t>(by)) holds.back().point = last;
        any = true;
    };
    while (edges.size() > 2 && !edges.back().cut && !edges[edges.size() - 2].cut && edges.back().rest < kRoom * each + takes) {
        const double rest = edges.back().rest;
        const auto gone = static_cast<std::ptrdiff_t>(3 * (count() - 2));
        if (held(static_cast<std::int32_t>(count()) - 2)) break;
        for (auto* list : {&x, &v}) list->erase(list->begin() + gone, list->begin() + gone + 3);
        if (wind.size() > 3) wind.erase(wind.begin() + gone, wind.begin() + gone + 3);
        edges.pop_back();
        edges.back().rest += rest;
        end(-1);
    }
    while (!edges.back().cut && edges.back().rest > 2 * kRoom * each + takes && count() < 1u << 20) {
        Edge& e = edges.back();
        const std::size_t a = 3 * (count() - 2), b = a + 3;
        const double share = each / e.rest;
        double nx[3], nv[3];
        for (std::size_t k = 0; k < 3; k++) {
            nx[k] = x[a + k] + (x[b + k] - x[a + k]) * share;
            nv[k] = v[a + k] + (v[b + k] - v[a + k]) * share;
        }
        const auto at = static_cast<std::ptrdiff_t>(b);
        x.insert(x.begin() + at, nx, nx + 3);
        v.insert(v.begin() + at, nv, nv + 3);
        if (wind.size() > 3) {
            const float nw[3] = {wind[b], wind[b + 1], wind[b + 2]};
            wind.insert(wind.begin() + at, nw, nw + 3);
        }
        Edge next = e;
        next.a = e.b;
        next.b = e.b + 1;
        next.rest = e.rest - each;
        e.rest = each;
        edges.push_back(next);
        end(1);
    }
    span();
    return any;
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
    if (wound_) return (along(a) - along(b)) * (along(a) - along(b));   // (it was made with other points)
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

namespace { constexpr std::uint32_t kWound = 0x80000000u; }   // with how many hold it: it has been hauled, and how long its edges are follows

void Thin::write(std::vector<std::uint8_t>& out) const {
    const std::uint32_t head[3] = {static_cast<std::uint32_t>(count()), static_cast<std::uint32_t>(edges.size()),
                                   static_cast<std::uint32_t>(holds.size()) | (wound_ ? kWound : 0)};
    put(out, head, sizeof head);
    put(out, x.data(), x.size() * sizeof(double));
    put(out, v.data(), v.size() * sizeof(double));
    if (wound_) {
        put(out, &hauls, sizeof hauls);
        put(out, &hauled, sizeof hauled);
        for (const Edge& e : edges) put(out, &e.rest, sizeof e.rest);
    }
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
    if (!get(head, sizeof head)) return false;
    const bool wound = (head[2] & kWound) != 0;
    head[2] &= ~kWound;
    if (head[2] > head[0]) return false;
    // (What tears may have been in more pieces then, or in fewer.)
    const std::size_t made = desc.points.size() / 3;
    if (wound) {
        if (!winds() || head[0] < 2 || head[0] > 1u << 20 || head[1] != head[0] - 1) return false;
    } else if (!tears() && (head[0] != made || head[1] != (sheet() ? edges.size() : made - (desc.closed ? 0 : 1)))) {
        return false;
    }
    if (tears() && (head[0] > desc.triangles.size() + made || head[1] > desc.triangles.size() + edges.size())) return false;
    const std::size_t n = head[0];
    std::vector<double> nx(3 * n), nv(3 * n);
    if (!get(nx.data(), nx.size() * sizeof(double)) || !get(nv.data(), nv.size() * sizeof(double))) return false;
    for (const auto* list : {&nx, &nv}) for (double p : *list) if (!std::isfinite(p)) return false;
    std::vector<Edge> ne = edges;
    double nh0 = 0, nh1 = 0;
    if (wound || wound_) {
        ne.assign(head[1], {});
        if (wound && (!get(&nh0, sizeof nh0) || !std::isfinite(nh0) || !get(&nh1, sizeof nh1) || !std::isfinite(nh1))) return false;
        for (std::size_t i = 0; i < ne.size(); i++) {
            Edge& e = ne[i];
            e.a = static_cast<std::int32_t>(i);
            e.b = e.a + 1;
            V l;
            for (std::size_t k = 0; k < 3 && !wound; k++) l[k] = static_cast<double>(desc.points[3 * i + 3 + k]) - desc.points[3 * i + k];
            if (!wound) e.rest = len(l);
            else if (!get(&e.rest, sizeof e.rest) || !std::isfinite(e.rest) || !(e.rest > 0)) return false;
        }
    }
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
        if (wound || wound_) {
            wound_ = wound;
            hauls = nh0;
            hauled = nh1;
            if (wind.size() > 3) wind.resize(x.size(), 0.0f);
            span();
        }
    }
    return true;
}

}  // namespace bro::dynamics
