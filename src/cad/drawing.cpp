#include "cad/drawing.h"

#include "cad/tree.h"

#include <map>
#include <unordered_map>

namespace bro::cad {

namespace {

uint64_t pairKey(uint32_t a, uint32_t b) { return a < b ? static_cast<uint64_t>(a) << 32 | b : static_cast<uint64_t>(b) << 32 | a; }

// Points on a line with those between left out.
std::vector<V2> straightened(const std::vector<V2>& p, double chord) {
    if (p.size() < 3) return p;
    std::vector<char> keep(p.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> todo{{0, p.size() - 1}};
    while (!todo.empty()) {
        const auto [i, j] = todo.back();
        todo.pop_back();
        const V2 d = p[j] - p[i];
        const double l = len(d);
        double most = chord;
        size_t at = 0;
        for (size_t k = i + 1; k < j; ++k) {
            // From the piece itself: a round edge seen from its side goes out past its ends and comes back.
            const V2 to = p[k] - p[i];
            const double e = len(to - d * (l > 1e-12 ? std::clamp(dot(to, d) / (l * l), 0.0, 1.0) : 0.0));
            if (e > most) most = e, at = k;
        }
        if (!at) continue;
        keep[at] = 1;
        todo.push_back({i, at});
        todo.push_back({at, j});
    }
    std::vector<V2> r;
    for (size_t i = 0; i < p.size(); ++i)
        if (keep[i]) r.push_back(p[i]);
    return r;
}

}  // namespace

std::vector<Stroke> project(const Body& b, const Frame& at, bool hidden, bool smooth) {
    const double size = b.scale(), chord = 5e-5 * size, lift = 3e-4 * size;
    const Tree tree(skin(b, chord));
    std::vector<Stroke> out;
    const auto paper = [&](V3 p) {
        const V3 l = at.local(p);
        return V2{l.x, l.y};
    };
    const auto seen = [&](V3 p, V3 way) { return !tree.ray(p + way * lift + at.z * lift, at.z); };
    // Cuts a line of points where it goes from seen to hidden, and keeps the pieces.
    const auto keep = [&](Stroke base, const std::vector<V3>& p, const std::vector<V3>& way) {
        std::vector<V3> run{p[0]};
        const auto flush = [&](bool vis) {
            if (run.size() > 1 && (vis || hidden)) {
                Stroke s = base;
                s.hidden = !vis;
                for (const V3& q : run) s.pts.push_back(paper(q));
                double l = 0;
                for (size_t i = 1; i < s.pts.size(); ++i) l += len(s.pts[i] - s.pts[i - 1]);
                s.pts = straightened(s.pts, chord);
                if (l > 1e-4 * size) out.push_back(std::move(s));
            }
        };
        // Asked in the middle of each step, since a step's ends are often corners.
        bool now = seen((p[0] + p[1]) * 0.5, norm(way[0] + way[1]));
        double t0 = 0.5;
        for (size_t i = 0; i + 1 < p.size(); ++i) {
            const double from = t0;
            const bool lastStep = i + 2 >= p.size();
            const bool next = lastStep ? now : seen((p[i + 1] + p[i + 2]) * 0.5, norm(way[i + 1] + way[i + 2]));
            if (next != now) {
                // Halved, on the way from this step's middle to the next one's.
                const auto along = [&](double t) { return t <= 1 ? lerp(p[i], p[i + 1], t) : lerp(p[i + 1], p[i + 2], t - 1); };
                const auto ways = [&](double t) { return norm(t <= 1 ? lerp(way[i], way[i + 1], t) : lerp(way[i + 1], way[i + 2], t - 1)); };
                double lo = from, hi = 1.5;
                for (int k = 0; k < 14; ++k) {
                    const double m = (lo + hi) / 2;
                    (seen(along(m), ways(m)) == now ? lo : hi) = m;
                }
                const double m = (lo + hi) / 2;
                if (m > 1) run.push_back(p[i + 1]);
                run.push_back(along(m));
                flush(now);
                run = {along(m)};
                if (m <= 1) run.push_back(p[i + 1]);
                now = next;
            } else {
                run.push_back(p[i + 1]);
            }
        }
        flush(now);
    };

    for (size_t i = 0; i < b.edges.size(); ++i) {
        const Edge& e = b.edges[i];
        if (e.smooth && !smooth) continue;
        const V3 along = e.along(0.5);
        if (e.c.kind == CurveKind::Line && std::abs(dot(along, at.z)) > 1 - 1e-9) continue;
        Stroke s;
        s.kind = e.smooth ? Stroke::Smooth : Stroke::Sharp;
        s.edge = static_cast<int>(i);
        if (e.c.kind == CurveKind::Circle && std::abs(dot(e.c.f.z, at.z)) > 1 - 1e-9) {
            s.round = true;
            s.c = paper(e.c.f.o);
            s.r = e.c.r;
        }
        const int n = e.c.kind == CurveKind::Line ? 32 : std::clamp(4 * static_cast<int>(e.verts.size()), 32, 400);
        std::vector<V3> p, way;
        for (int k = 0; k <= n; ++k) {
            const V3 q = e.at(static_cast<double>(k) / n);
            const V3 w = b.faces[static_cast<size_t>(e.f0)].out(q) + b.faces[static_cast<size_t>(e.f1)].out(q);
            p.push_back(q);
            way.push_back(len(w) > 1e-6 ? norm(w) : at.z);
        }
        keep(s, p, way);
    }

    // Where round faces turn away from the eye.
    const Skin& k = tree.skin();
    std::vector<std::vector<uint32_t>> of(b.faces.size());
    for (uint32_t t = 0; t < k.tri.size(); ++t) of[k.of[t]].push_back(t);
    for (size_t f = 0; f < b.faces.size(); ++f) {
        const Surface& s = *b.faces[f].s;
        if (s.flat() || (s.kind == SurfaceKind::Cylinder && std::abs(dot(s.f.z, at.z)) > 1 - 1e-9)) continue;
        // A spline that touches a wall along its border stands upright there only nearly.
        const double upright = s.kind == SurfaceKind::Nurbs ? 1e-3 : 1e-12;
        std::unordered_map<uint32_t, double> facing;
        const auto g = [&](uint32_t v) {
            const auto [it, fresh] = facing.try_emplace(v, 0);
            if (fresh) {
                const double d = dot(s.normal(k.p[v]), at.z);
                it->second = std::abs(d) < upright ? 1e-12 : d;
            }
            return it->second;
        };
        std::unordered_map<uint64_t, std::vector<uint64_t>> joins;
        std::unordered_map<uint64_t, V3> place;
        for (const uint32_t t : of[f]) {
            std::vector<uint64_t> ends;
            for (size_t i = 0; i < 3; ++i) {
                const uint32_t u = k.tri[t][i], v = k.tri[t][(i + 1) % 3];
                if ((g(u) > 0) == (g(v) > 0)) continue;
                const uint64_t id = pairKey(u, v);
                ends.push_back(id);
                if (place.count(id)) continue;
                double lo = 0, hi = 1;
                for (int j = 0; j < 30; ++j) {
                    const double m = (lo + hi) / 2;
                    ((dot(s.normal(lerp(k.p[u], k.p[v], m)), at.z) > 0) == (g(u) > 0) ? lo : hi) = m;
                }
                place[id] = s.nearest(lerp(k.p[u], k.p[v], (lo + hi) / 2));
            }
            if (ends.size() != 2) continue;
            joins[ends[0]].push_back(ends[1]);
            joins[ends[1]].push_back(ends[0]);
        }
        while (!joins.empty()) {
            // From an end where there is one, else round.
            uint64_t start = joins.begin()->first;
            for (const auto& [id, to] : joins)
                if (to.size() == 1) {
                    start = id;
                    break;
                }
            std::vector<V3> p, way;
            uint64_t id = start;
            for (;;) {
                p.push_back(place[id]);
                way.push_back(b.faces[f].out(p.back()));
                const auto it = joins.find(id);
                if (it == joins.end() || it->second.empty()) break;
                const uint64_t to = it->second.back();
                it->second.pop_back();
                if (it->second.empty()) joins.erase(it);
                const auto back = joins.find(to);
                if (back != joins.end()) {
                    auto& v = back->second;
                    const auto w = std::find(v.begin(), v.end(), id);
                    if (w != v.end()) v.erase(w);
                    if (v.empty()) joins.erase(back);
                }
                id = to;
            }
            if (p.size() < 2) continue;
            // Straight ones have few points; more, to tell where they are hidden.
            std::vector<V3> q, qw;
            const size_t more = p.size() < 32 ? 32 / p.size() + 1 : 1;
            for (size_t i = 0; i + 1 < p.size(); ++i)
                for (size_t j = 0; j < more; ++j) {
                    const double t = static_cast<double>(j) / static_cast<double>(more);
                    q.push_back(lerp(p[i], p[i + 1], t));
                    qw.push_back(norm(lerp(way[i], way[i + 1], t)));
                }
            q.push_back(p.back());
            qw.push_back(way.back());
            Stroke o;
            o.kind = Stroke::Outline;
            keep(o, q, qw);
        }
    }
    return out;
}

}  // namespace bro::cad
