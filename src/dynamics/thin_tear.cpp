// Sheets that tear (thin.h).
//
// The pull in a sheet at a point is what its edges there carry, over the cloth that is the point's: a
// tensor, newtons a metre of width, the same however finely the sheet is cut into triangles. Where the
// most of it in any direction is more than the sheet holds, the point becomes two, the triangles ahead
// of it that way on the one and those behind on the other. That opens a slit along the edges between
// them, and the pull that went across it goes round its ends, where it is then the greatest: so a tear
// runs on by itself, a few edges a step.
#include "dynamics/thin.h"
#include "dynamics/thin_solve.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace bro::dynamics {

using namespace thin_detail;

namespace {

// No cloth is as strong everywhere: some of its points hold up to a tenth less than others.
constexpr double kUneven = 0.1;
constexpr double kRagged = 0.5;  // of what whole cloth holds: a point where it is torn
constexpr int kRuns = 5;         // edges a tear runs on each way, at most, in a step
constexpr double kEnds = 0.6;    // of what it holds: how hard a point is pulled for a tear that comes to it to go on

double strongAs(std::int32_t point) {
    auto h = static_cast<std::uint32_t>(point) * 2654435769u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return 1 - kUneven * (h & 0xffff) / 65535.0;
}

// The most `s` pulls in any direction, and that direction.
double most(const S3& s, D3& way) {
    const double by = std::sqrt(s.xx * s.xx + s.yy * s.yy + s.zz * s.zz + 2 * (s.xy * s.xy + s.xz * s.xz + s.yz * s.yz));
    if (!(by > 0)) return 0;
    D3 u = s.xx >= s.yy && s.xx >= s.zz ? D3{1, 0.01, 0.02} : s.yy >= s.zz ? D3{0.02, 1, 0.01} : D3{0.01, 0.02, 1};
    for (int i = 0; i < 48; i++) {
        u = s * u + u * by;   // (so that what is pressed hard one way is not taken for a pull)
        u = u * (1 / std::max(1e-300, length(u)));
    }
    way = u;
    return dot(u, s * u);
}

}  // namespace

bool Thin::tear() {
    if (!tears() || led()) return false;
    const std::size_t n = count();
    const auto at = [&](std::int32_t i) { return D3{x[3 * static_cast<std::size_t>(i)], x[3 * static_cast<std::size_t>(i) + 1], x[3 * static_cast<std::size_t>(i) + 2]}; };
    std::vector<S3> pull(n);
    for (const Edge& e : edges) {
        const D3 d = at(e.b) - at(e.a);
        const double l2 = dot(d, d);
        if (!(l2 > 0)) continue;
        const S3 s = S3{d.x * d.x, d.x * d.y, d.x * d.z, d.y * d.y, d.y * d.z, d.z * d.z} * (e.pull * e.rest / l2 / 2);
        pull[static_cast<std::size_t>(e.a)] += s;
        pull[static_cast<std::size_t>(e.b)] += s;
    }
    // What is torn goes on tearing more easily than it began: the points along a torn edge hold less.
    std::vector<bool> ragged(n, false);
    if (n > static_cast<std::size_t>(*std::max_element(source.begin(), source.end())) + 1) {
        std::vector<std::uint8_t> copies(n, 0);   // by point as made: 2, more than one is of it
        for (const std::int32_t p : source) if (auto& its = copies[static_cast<std::size_t>(p)]; its < 2) its++;
        std::map<std::pair<std::int32_t, std::int32_t>, const Edge*> one;   // by the points they were made between
        for (const Edge& e : edges) {
            if (copies[static_cast<std::size_t>(source[static_cast<std::size_t>(e.a)])] < 2 && copies[static_cast<std::size_t>(source[static_cast<std::size_t>(e.b)])] < 2) continue;
            const auto [it, first] = one.emplace(std::minmax(source[static_cast<std::size_t>(e.a)], source[static_cast<std::size_t>(e.b)]), &e);
            if (!first) for (const std::int32_t p : {e.a, e.b, it->second->a, it->second->b}) ragged[static_cast<std::size_t>(p)] = true;
        }
    }
    // By how much of what it holds each is pulled, and which way.
    std::vector<double> over(n, 0.0);
    std::vector<D3> way(n);
    bool any = false;
    for (std::size_t i = 0; i < n; i++) {
        over[i] = most(pull[i] * (w[i] * perArea_), way[i]) / (desc.strength * strongAs(source[i]) * (ragged[i] ? kRagged : 1));
        any = any || over[i] > 1;
    }
    if (!any) return false;
    auto& tri = desc.triangles;
    std::vector<std::vector<std::int32_t>> of(n);   // the triangles each point is in
    for (std::size_t t = 0; t < tri.size(); t++) of[static_cast<std::size_t>(tri[t])].push_back(static_cast<std::int32_t>(t / 3));
    const auto corner = [&](std::int32_t t, int k) -> std::int32_t& { return tri[3 * static_cast<std::size_t>(t) + static_cast<std::size_t>(k)]; };
    // Which of a point's triangles are ahead of it, the way it is pulled.
    const auto ahead = [&](std::int32_t p, const auto& where, std::size_t& many) {
        std::vector<bool> goes;
        many = 0;
        for (const std::int32_t t : of[static_cast<std::size_t>(p)]) {
            const D3 mid = (where(corner(t, 0)) + where(corner(t, 1)) + where(corner(t, 2))) * (1.0 / 3);
            goes.push_back(dot(mid - at(p), way[static_cast<std::size_t>(p)]) > 0);
            many += goes.back();
        }
        return goes;
    };
    std::vector<bool> parts(n);
    for (std::size_t i = 0; i < n; i++) {
        if (!(over[i] > 1)) continue;
        std::size_t many = 0;
        ahead(static_cast<std::int32_t>(i), at, many);
        parts[i] = many > 0 && many < of[i].size();   // (at a rim, pulled outward, there is nothing on that side)
    }
    // Of all that is pulled too hard in one place, a tear begins at the worst: it takes the pull off the rest.
    std::vector<std::int32_t> top(n);
    for (std::size_t i = 0; i < n; i++) top[i] = static_cast<std::int32_t>(i);
    const auto topOf = [&](std::int32_t i) {
        while (top[static_cast<std::size_t>(i)] != i) i = top[static_cast<std::size_t>(i)] = top[static_cast<std::size_t>(top[static_cast<std::size_t>(i)])];
        return i;
    };
    const auto less = [&](std::int32_t a, std::int32_t b) {   // (one that cannot part gives way to any that can)
        const auto u = static_cast<std::size_t>(a), v = static_cast<std::size_t>(b);
        if (parts[u] != parts[v]) return !parts[u];
        return over[u] != over[v] ? over[u] < over[v] : a > b;
    };
    for (const Edge& e : edges) {
        if (!(over[static_cast<std::size_t>(e.a)] > 1 && over[static_cast<std::size_t>(e.b)] > 1)) continue;
        const std::int32_t a = topOf(e.a), b = topOf(e.b);
        if (a != b) (less(a, b) ? top[static_cast<std::size_t>(a)] : top[static_cast<std::size_t>(b)]) = less(a, b) ? b : a;
    }
    struct Tip { std::int32_t point; int ran; };
    std::vector<Tip> tips;
    for (std::size_t i = 0; i < n; i++) if (parts[i] && topOf(static_cast<std::int32_t>(i)) == static_cast<std::int32_t>(i)) tips.push_back({static_cast<std::int32_t>(i), 0});

    std::vector<std::pair<std::int32_t, std::int32_t>> made;   // each new point, and the one it was of
    // (A new one is still where the one it was of is.)
    const auto where = [&](std::int32_t p) {
        while (static_cast<std::size_t>(p) >= n) p = made[static_cast<std::size_t>(p) - n].second;
        return at(p);
    };
    // Gives those of point p's triangles that `goes` says a point of their own.
    const auto part = [&](std::int32_t p, const std::vector<bool>& goes) {
        const auto fresh = static_cast<std::int32_t>(of.size());
        std::vector<std::int32_t> stay, go;
        const auto& its = of[static_cast<std::size_t>(p)];
        for (std::size_t i = 0; i < its.size(); i++) (goes[i] ? go : stay).push_back(its[i]);
        for (const std::int32_t t : go) for (int k = 0; k < 3; k++) if (corner(t, k) == p) corner(t, k) = fresh;
        of[static_cast<std::size_t>(p)] = std::move(stay);
        of.push_back(std::move(go));
        made.emplace_back(fresh, p);
    };
    // Which of p's triangles hang together there, edge to edge, with the first of them.
    const auto withFirst = [&](std::int32_t p) {
        const auto& its = of[static_cast<std::size_t>(p)];
        std::vector<bool> in(its.size(), false);
        std::vector<std::size_t> todo{0};
        in[0] = true;
        while (!todo.empty()) {
            const std::int32_t a = its[todo.back()];
            todo.pop_back();
            for (std::size_t j = 0; j < its.size(); j++) {
                if (in[j]) continue;
                int shared = 0;
                for (int k = 0; k < 3; k++) for (int m = 0; m < 3; m++) shared += corner(a, k) == corner(its[j], m);
                if (shared > 1) { in[j] = true; todo.push_back(j); }
            }
        }
        return in;
    };
    std::vector<bool> parted(n, false);
    for (std::size_t next = 0; next < tips.size(); next++) {
        const auto [p, ran] = tips[next];
        if (parted[static_cast<std::size_t>(p)]) continue;
        parted[static_cast<std::size_t>(p)] = true;
        const auto& its = of[static_cast<std::size_t>(p)];
        std::size_t many = 0;
        std::vector<bool> goes = ahead(p, where, many);
        if (many == 0 || many == its.size()) continue;
        if (2 * many > its.size()) goes.flip();
        std::vector<std::int32_t> about{p};
        for (const std::int32_t t : its) for (int k = 0; k < 3; k++) about.push_back(corner(t, k));
        // Its ends, where the pull that went across it goes now: it runs on there, if they were pulled near as hard.
        for (std::size_t i = 0; i < its.size() && ran < kRuns; i++)
            for (std::size_t j = 0; j < its.size(); j++)
                for (int k = 0; k < 9 && goes[i] && !goes[j]; k++) {
                    const std::int32_t end = corner(its[i], k / 3);
                    if (end == corner(its[j], k % 3) && end != p && static_cast<std::size_t>(end) < n && over[static_cast<std::size_t>(end)] > kEnds) tips.push_back({end, ran + 1});
                }
        part(p, goes);
        about.push_back(made.back().first);
        std::sort(about.begin(), about.end());
        about.erase(std::unique(about.begin(), about.end()), about.end());
        // What now hangs by a single point there is not joined.
        for (std::size_t q = 0; q < about.size(); q++) {
            std::vector<bool> in = withFirst(about[q]);
            if (std::find(in.begin(), in.end(), false) == in.end()) continue;
            in.flip();
            part(about[q], in);
            about.push_back(made.back().first);
        }
    }
    if (made.empty()) return false;

    // The new points are where the old ones were; their edges are the old ones' where nothing of those stays.
    const bool blown = wind.size() == x.size();
    for (const auto& [fresh, p] : made) {
        const std::size_t from = 3 * static_cast<std::size_t>(p);
        for (std::size_t k = 0; k < 3; k++) {
            desc.points.push_back(desc.points[from + k]);
            x.push_back(x[from + k]);
            v.push_back(v[from + k]);
            if (blown) wind.push_back(wind[from + k]);
        }
        source.push_back(source[static_cast<std::size_t>(p)]);
        along_.push_back(0);
    }
    std::map<std::pair<std::int32_t, std::int32_t>, bool> now;   // the pairs that are edges; whether one has it
    for (std::size_t t = 0; t < tri.size(); t += 3)
        for (std::size_t k = 0; k < 3; k++) now.emplace(std::minmax(tri[t + k], tri[t + (k + 1) % 3]), false);
    std::map<std::pair<std::int32_t, std::int32_t>, const Edge*> was;   // by the points they were made between
    const std::vector<Edge> old = edges;
    std::vector<std::size_t> gone;
    for (std::size_t i = 0; i < edges.size(); i++) {
        if (const auto it = now.find(std::minmax(edges[i].a, edges[i].b)); it != now.end()) it->second = true;
        else gone.push_back(i);
        was.emplace(std::minmax(source[static_cast<std::size_t>(old[i].a)], source[static_cast<std::size_t>(old[i].b)]), &old[i]);
    }
    std::size_t next = 0;
    for (const auto& [pair, has] : now) {
        if (has) continue;
        Edge e = *was.at(std::minmax(source[static_cast<std::size_t>(pair.first)], source[static_cast<std::size_t>(pair.second)]));
        e.a = pair.first;
        e.b = pair.second;
        if (next < gone.size()) edges[gone[next++]] = e;
        else edges.push_back(e);
    }
    weave();
    torn++;
    return true;
}

std::unique_ptr<Thin> Thin::pieced(const std::vector<std::int32_t>& from, const std::vector<std::int32_t>& triangles, const std::vector<Edge>& its) const {
    std::vector<std::int32_t> first(source.size(), -1);   // of each point as made: one that is of it now, for where it was made
    for (std::size_t i = 0; i < source.size(); i++) if (first[static_cast<std::size_t>(source[i])] < 0) first[static_cast<std::size_t>(source[i])] = static_cast<std::int32_t>(i);
    for (const std::int32_t s : from) if (s < 0 || static_cast<std::size_t>(s) >= first.size() || first[static_cast<std::size_t>(s)] < 0) return nullptr;
    std::vector<bool> used(from.size(), false);
    for (std::size_t t = 0; t < triangles.size(); t++) {
        const std::int32_t p = triangles[t];
        if (p < 0 || static_cast<std::size_t>(p) >= from.size() || from[static_cast<std::size_t>(p)] != source[static_cast<std::size_t>(desc.triangles[t])]) return nullptr;
        used[static_cast<std::size_t>(p)] = true;
    }
    if (std::find(used.begin(), used.end(), false) != used.end()) return nullptr;
    auto k = std::make_unique<Thin>(*this);
    k->desc.triangles = triangles;
    k->desc.points.clear();
    for (const std::int32_t s : from)
        for (std::size_t e = 0; e < 3; e++) k->desc.points.push_back(desc.points[3 * static_cast<std::size_t>(first[static_cast<std::size_t>(s)]) + e]);
    k->source = from;
    k->along_.assign(from.size(), 0.0);
    if (wind.size() > 3) k->wind.clear();   // (told again before the next step, by who tells it a point)
    k->edges = its;
    for (Edge& e : k->edges) {
        double l = 0;
        for (std::size_t c = 0; c < 3; c++) {
            const double d = static_cast<double>(k->desc.points[3 * static_cast<std::size_t>(e.b) + c]) - k->desc.points[3 * static_cast<std::size_t>(e.a) + c];
            l += d * d;
        }
        e.rest = std::sqrt(l);
        if (!(e.rest > 0)) return nullptr;
    }
    k->weave();
    std::map<std::pair<std::int32_t, std::int32_t>, bool> now;
    for (std::size_t t = 0; t < triangles.size(); t += 3)
        for (std::size_t c = 0; c < 3; c++) now.emplace(std::minmax(triangles[t + c], triangles[t + (c + 1) % 3]), false);
    if (now.size() != its.size() || k->edges.size() != its.size()) return nullptr;
    return k;
}

// What is known of what touches goes by the numbers of all edges, points and triangles there are: as
// some things have come to have more, the same ones' new numbers.
void ThinSolve::tears() {
    struct Many { std::size_t of[3]; };
    const auto many = [&] {
        std::vector<Many> all;
        for (const auto& k : t.things) all.push_back(k ? Many{{k->edges.size(), k->count(), k->desc.triangles.size() / 3}} : Many{{0, 0, 0}});
        return all;
    };
    const std::vector<Many> before = many();
    bool any = false;
    for (auto& k : t.things) if (k) any = k->tear() || any, any = k->rewind(T) || any;
    if (!any) return;
    const std::vector<Many> after = many();
    const auto now = [&](std::uint64_t id, int kind, int last) {
        std::uint64_t to = 0;
        for (; kind <= last; kind++)
            for (std::size_t q = 0; q < before.size(); q++) {
                if (id < before[q].of[kind]) return to + id;
                id -= before[q].of[kind];
                to += after[q].of[kind];
            }
        return to + id;
    };
    for (ThinSolver::Kept& k : t.kept) {
        const std::uint64_t high = k.key >> 32, low = k.key & 0xffffffffu;
        if (k.key & 1) {   // a point or an edge, by its number among its own kind, on a body
            const int kind = high & 1 ? 0 : 1;
            k.key = (now(high >> 1, kind, kind) * 2 + (high & 1)) << 32 | low;
        } else {
            k.key = now(high, 0, 2) << 32 | now(low >> 1, 0, 2) << 1;
        }
    }
}

}  // namespace bro::dynamics
