// Ways, matrices and what is in reach.

#include "geo/crs.h"
#include "geo/measure.h"
#include "geo/roads_reach.h"
#include "geo/surface.h"
#include "util/parallel.h"

#include <algorithm>

namespace bro::geo {

// ---- places on roads -------------------------------------------------------------------------

std::vector<Snap> Network::snap(Pt p, double reach, size_t most) const {
    std::vector<Snap> out;
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) return out;
    const auto nearest = [&](uint32_t road) {
        Snap s{road, 0, kInf, {}};
        const auto line = shape(road);
        double before = 0;
        for (size_t i = 1; i < line.size(); ++i) {
            Pt at;
            const double d = toSegment(p, line[i - 1], line[i], sphere_, &at);
            const auto apart = [&](Pt a, Pt b) { return sphere_ ? distance(a, b) : std::hypot(b.x - a.x, b.y - a.y); };
            if (d < s.away) s.away = d, s.at = at, s.t = before + apart(line[i - 1], at);
            before += apart(line[i - 1], line[i]);
        }
        s.t = before > 0 ? std::clamp(s.t / before, 0.0, 1.0) : 0;
        return s;
    };
    for (const bool any : {false, true}) {
        tree_.nearest([&](const Box& b) { return toBox(p, b, sphere_); }, [&](uint32_t r) { return cut_[r] && !any ? kInf : nearest(r).away; },
                      [&](uint32_t r, double d) {
                          if (!(d <= reach) || !std::isfinite(d)) return false;
                          if (cost_[r * 2] != kNever || cost_[r * 2 + 1] != kNever) out.push_back(nearest(r));
                          return out.size() < most;
                      });
        if (!out.empty()) break;
    }
    return out;
}

std::vector<Network::Start> Network::starts(const Snap& s, bool back) const {
    std::vector<Start> out;
    for (const uint32_t d : {s.road * 2, s.road * 2 + 1}) {
        if (cost_[d] == kNever) continue;
        const double done = d & 1 ? 1 - s.t : s.t, share = back ? done : 1 - done;
        const auto cost = static_cast<uint32_t>(std::lround(cost_[d] * share)), dm = static_cast<uint32_t>(std::lround(length_[s.road] * 10 * share));
        if (!back) out.push_back({head_[d], cost, dm, d});
        else
            for (uint32_t k = tailAt_[d]; k < tailAt_[d + 1]; ++k) out.push_back({tails_[k], cost, dm, d});
    }
    return out;
}

// Both on one road, without leaving it.
Leg Network::along(const Snap& a, const Snap& b, uint32_t* directed) const {
    if (a.road != b.road) return {};
    uint32_t d = a.road * 2 + (b.t < a.t);
    if (a.t == b.t && cost_[d] == kNever) d ^= 1;
    if (cost_[d] == kNever) return {};
    const double share = std::fabs(b.t - a.t);
    if (directed) *directed = d;
    return {seconds(d) * share, length_[a.road] * share};
}

// ---- searches ---------------------------------------------------------------------------------

void Network::climb(Reach& r, std::span<const Start> from, bool back) const {
    r.clear();
    for (uint32_t i = 0; i < from.size(); ++i) r.offer(from[i].node, from[i].cost, from[i].dm, Reach::kNone, i, nullptr);
    const auto &at = back ? downAt_ : upAt_, &otherAt = back ? upAt_ : downAt_;
    const auto &arcs = back ? down_ : up_, &others = back ? up_ : down_;
    for (uint32_t i = r.take(); i != Reach::kNone; i = r.take()) {
        const uint32_t v = r.e[i].node, cost = r.e[i].cost, dm = r.e[i].dm;
        // Reached at less from above: no shortest way goes on from here.
        bool stalled = false;
        for (uint32_t k = otherAt[v]; k < otherAt[v + 1] && !stalled; ++k)
            if (const uint32_t u = r.find(others[k].to); u != Reach::kNone) stalled = uint64_t{r.e[u].cost} + others[k].cost < cost;
        if (stalled) continue;
        for (uint32_t k = at[v]; k < at[v + 1]; ++k) {
            const Arc& a = arcs[k];
            if (uint64_t{cost} + a.cost < kNever) r.offer(a.to, cost + a.cost, dm + a.dm, i, 0, &a);
        }
    }
}

void Network::spread(Reach& r, std::span<const Start> from, uint64_t most, uint64_t far) const {
    r.clear();
    for (uint32_t i = 0; i < from.size(); ++i) r.offer(from[i].node, from[i].cost, from[i].dm, Reach::kNone, i, nullptr);
    for (uint32_t i = r.take(); i != Reach::kNone; i = r.take()) {
        const uint32_t v = r.e[i].node, cost = r.e[i].cost, dm = r.e[i].dm;
        for (uint32_t k = outAt_[v]; k < outAt_[v + 1]; ++k) {
            const Arc& a = out_[k];
            if (uint64_t{cost} + a.cost <= most && uint64_t{dm} + a.dm <= far) r.offer(a.to, cost + a.cost, dm + a.dm, i, 0, &a);
        }
    }
}

void Network::unpack(uint32_t a, uint32_t b, const Arc& arc, std::vector<uint32_t>& roads) const {
    if (arc.via >> 31) {
        roads.push_back(arc.via & 0x7FFFFFFFu);
        return;
    }
    const uint32_t m = arc.via;
    const auto find = [&](const std::vector<uint32_t>& at, const std::vector<Arc>& arcs, uint32_t to) -> const Arc& {
        for (uint32_t k = at[m]; k < at[m + 1]; ++k)
            if (arcs[k].to == to) return arcs[k];
        fail("the network is damaged");
    };
    unpack(a, m, find(downAt_, down_, a), roads);
    unpack(m, b, find(upAt_, up_, b), roads);
}

// The part of a road from share `t0` to `t1` of the way along it.
void Network::addPart(std::vector<Pt>& line, uint32_t directed, double t0, double t1) const {
    const auto s = shape(directed / 2);
    std::vector<Pt> p(s.begin(), s.end());
    if (directed & 1) std::reverse(p.begin(), p.end());
    const auto put = [&](Pt q) {
        if (line.empty() || !(line.back() == q)) line.push_back(q);
    };
    if (t0 <= 0 && t1 >= 1) {
        for (const Pt& q : p) put(q);
        return;
    }
    std::vector<double> at(p.size());
    for (size_t i = 1; i < p.size(); ++i) at[i] = at[i - 1] + (sphere_ ? distance(p[i - 1], p[i]) : std::hypot(p[i].x - p[i - 1].x, p[i].y - p[i - 1].y));
    const double all = at.back(), from = t0 * all, to = t1 * all;
    const auto place = [&](double d) {
        size_t i = 1;
        while (i + 1 < p.size() && at[i] < d) ++i;
        const double k = at[i] > at[i - 1] ? std::clamp((d - at[i - 1]) / (at[i] - at[i - 1]), 0.0, 1.0) : 0;
        return Pt{p[i - 1].x + (p[i].x - p[i - 1].x) * k, p[i - 1].y + (p[i].y - p[i - 1].y) * k};
    };
    put(place(from));
    for (size_t i = 1; i + 1 < p.size(); ++i)
        if (at[i] > from && at[i] < to) put(p[i]);
    put(place(to));
}

Route Network::route(const Snap& a, const Snap& b) const {
    Route out;
    if (a.road >= roads() || b.road >= roads()) return out;
    uint32_t direct = kNever;
    static_cast<Leg&>(out) = along(a, b, &direct);
    thread_local Reach there, back;
    const auto s = starts(a, false), t = starts(b, true);
    climb(there, s, false);
    climb(back, t, true);
    uint32_t mf = Reach::kNone, mb = Reach::kNone;
    uint64_t best = std::isfinite(out.seconds) ? static_cast<uint64_t>(std::llround(out.seconds * 100)) : ~0ull;
    for (uint32_t i = 0; i < there.e.size(); ++i)
        if (const uint32_t k = back.find(there.e[i].node); k != Reach::kNone && uint64_t{there.e[i].cost} + back.e[k].cost < best)
            best = uint64_t{there.e[i].cost} + back.e[k].cost, mf = i, mb = k;
    std::vector<std::pair<double, double>> parts;
    if (mf == Reach::kNone) {
        if (direct == kNever) return out;
        out.roads = {direct};
        parts.emplace_back(direct & 1 ? 1 - a.t : a.t, direct & 1 ? 1 - b.t : b.t);
    } else {
        out.seconds = static_cast<double>(best) / 100;
        out.metres = (there.e[mf].dm + static_cast<double>(back.e[mb].dm)) / 10;
        std::vector<uint32_t> ups;
        for (uint32_t i = mf; i != Reach::kNone; i = there.e[i].parent) ups.push_back(i);
        const uint32_t first = s[there.e[ups.back()].start].directed;
        out.roads.push_back(first);
        for (size_t k = ups.size() - 1; k-- > 0;) unpack(there.e[ups[k + 1]].node, there.e[ups[k]].node, *there.e[ups[k]].arc, out.roads);
        uint32_t i = mb;
        for (; back.e[i].parent != Reach::kNone; i = back.e[i].parent) unpack(back.e[i].node, back.e[back.e[i].parent].node, *back.e[i].arc, out.roads);
        const uint32_t last = t[back.e[i].start].directed;
        out.roads.push_back(last);
        parts.assign(out.roads.size(), {0, 1});
        parts.front().first = first & 1 ? 1 - a.t : a.t;
        parts.back().second = last & 1 ? 1 - b.t : b.t;
    }
    out.found = true;
    // The line, and a step wherever the road's name changes.
    const auto way = [&](size_t i) {
        const Pt p = out.line[i], q = out.line[i + 1];
        return sphere_ ? bearing(p, q) : std::atan2(q.x - p.x, q.y - p.y) * kDeg;
    };
    for (size_t k = 0; k < out.roads.size(); ++k) {
        const uint32_t d = out.roads[k];
        const auto from = static_cast<uint32_t>(out.line.empty() ? 0 : out.line.size() - 1);
        addPart(out.line, d, parts[k].first, parts[k].second);
        const double share = parts[k].second - parts[k].first;
        if (out.steps.empty() || out.steps.back().name != nameOf_[d / 2]) {
            Route::Step step{nameOf_[d / 2], 0, 0, from, 0};
            if (from > 0 && from + 1 < out.line.size()) step.turn = std::remainder(way(from) - way(from - 1), 360.0);
            out.steps.push_back(step);
        }
        out.steps.back().seconds += seconds(d) * share;
        out.steps.back().metres += length_[d / 2] * share;
    }
    if (out.line.size() == 1) out.line.push_back(Pt(out.line[0]));
    return out;
}

// Each search back from an end leaves what it reached in buckets by node, and each
// search from a beginning looks through those it meets (Knopp and others).
std::vector<Leg> Network::matrix(std::span<const Snap> from, std::span<const Snap> to) const {
    struct Mark {
        uint32_t node, column, cost, dm;
    };
    std::vector<std::vector<Mark>> each(to.size());
    util::parallelFor(to.size(), 1, [&](size_t k) {
        if (to[k].road == kNever) return;
        thread_local Reach r;
        climb(r, starts(to[k], true), true);
        for (const auto& e : r.e) each[k].push_back({e.node, static_cast<uint32_t>(k), e.cost, e.dm});
    });
    std::vector<Mark> marks;
    for (auto& m : each) marks.insert(marks.end(), m.begin(), m.end()), m = {};
    std::sort(marks.begin(), marks.end(), [](const Mark& a, const Mark& b) { return a.node != b.node ? a.node < b.node : a.column < b.column; });
    std::vector<uint32_t> nodes, at;
    for (uint32_t i = 0; i < marks.size(); ++i)
        if (!i || marks[i].node != marks[i - 1].node) nodes.push_back(marks[i].node), at.push_back(i);
    at.push_back(static_cast<uint32_t>(marks.size()));
    std::vector<Leg> out(from.size() * to.size());
    util::parallelFor(from.size(), 1, [&](size_t k) {
        if (from[k].road == kNever) return;
        thread_local Reach r;
        climb(r, starts(from[k], false), false);
        std::vector<uint64_t> cost(to.size(), ~0ull);
        std::vector<uint64_t> dm(to.size());
        for (const auto& e : r.e) {
            const auto it = std::lower_bound(nodes.begin(), nodes.end(), e.node);
            if (it == nodes.end() || *it != e.node) continue;
            const auto b = static_cast<size_t>(it - nodes.begin());
            for (uint32_t i = at[b]; i < at[b + 1]; ++i)
                if (const uint64_t c = uint64_t{e.cost} + marks[i].cost; c < cost[marks[i].column]) cost[marks[i].column] = c, dm[marks[i].column] = uint64_t{e.dm} + marks[i].dm;
        }
        for (size_t j = 0; j < to.size(); ++j) {
            Leg& leg = out[k * to.size() + j];
            if (to[j].road == kNever) continue;
            leg = along(from[k], to[j], nullptr);
            if (cost[j] != ~0ull && static_cast<double>(cost[j]) / 100 < leg.seconds) leg = {static_cast<double>(cost[j]) / 100, static_cast<double>(dm[j]) / 10};
        }
    });
    return out;
}

// ---- in reach ------------------------------------------------------------------------------------

Network::Reached Network::within(const Snap& from, double most) const {
    Reached out;
    if (from.road >= roads() || !(most > 0)) return out;
    const auto s = starts(from, false);
    thread_local Reach r;
    spread(r, s, static_cast<uint64_t>(std::min(most * 100, 4e9)), ~0ull);
    std::unordered_map<uint32_t, double> begins;  // by directed road
    const auto begin = [&](uint32_t d, double t) {
        const auto [it, added] = begins.try_emplace(d, t);
        if (!added) it->second = std::min(it->second, t);
    };
    for (const auto& e : r.e) {
        if (e.cost > most * 100) continue;
        for (uint32_t k = outAt_[e.node]; k < outAt_[e.node + 1]; ++k) begin(out_[k].via & 0x7FFFFFFFu, e.cost / 100.0);
    }
    // The first road began before the start.
    for (const uint32_t d : {from.road * 2, from.road * 2 + 1})
        if (cost_[d] != kNever) begin(d, -seconds(d) * (d & 1 ? 1 - from.t : from.t));
    std::vector<std::pair<uint32_t, double>> sorted(begins.begin(), begins.end());
    std::sort(sorted.begin(), sorted.end());
    for (const auto& [d, t] : sorted) {
        out.roads.push_back(d);
        out.t.emplace_back(t, std::clamp((most - t) / seconds(d), 0.0, 1.0));
    }
    return out;
}

Layer Network::reachedLines(const Reached& r, double) const {
    Layer out;
    out.name = "reached";
    out.epsg = sphere_ ? 4326 : 0;
    for (size_t k = 0; k < r.roads.size(); ++k) {
        const uint32_t d = r.roads[k];
        const auto [begin, share] = r.t[k];
        const double first = std::max(0.0, -begin / seconds(d));
        if (share <= first) continue;
        std::vector<Pt> line;
        addPart(line, d, first, share);
        out.points(line);
        if (!out.closePart(Part::Line)) continue;
        out.cell("from", Cell::number(std::max(0.0, begin)));
        out.cell("to", Cell::number(begin + seconds(d) * share));
        out.closeFeature();
    }
    return out;
}

Layer Network::isochrones(const Snap& from, std::span<const double> limits, double offRoad) const {
    Layer out;
    out.name = "isochrones";
    out.epsg = sphere_ ? 4326 : 0;
    if (limits.empty() || from.road >= roads()) return out;
    const double most = *std::max_element(limits.begin(), limits.end()), walk = std::max(0.5, offRoad) / 3.6;
    const Reached r = within(from, most);
    // Metres on a plane true at the start.
    const double kx = sphere_ ? kEarth * kRad * std::max(0.01, std::cos(from.at.y * kRad)) : 1, ky = sphere_ ? kEarth * kRad : 1;
    std::vector<std::array<double, 3>> marks;  // x, y, seconds
    Box b;
    for (size_t k = 0; k < r.roads.size(); ++k) {
        const uint32_t d = r.roads[k];
        const auto [begin, share] = r.t[k];
        const double first = std::max(0.0, -begin / seconds(d));
        if (share < first) continue;
        std::vector<Pt> line;
        addPart(line, d, first, share);
        const double cost = seconds(d) * (share - first);
        double all = 0;
        for (Pt& p : line) p = {(p.x - from.at.x) * kx, (p.y - from.at.y) * ky};
        for (size_t i = 1; i < line.size(); ++i) all += std::hypot(line[i].x - line[i - 1].x, line[i].y - line[i - 1].y);
        double done = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            if (i) done += std::hypot(line[i].x - line[i - 1].x, line[i].y - line[i - 1].y);
            marks.push_back({line[i].x, line[i].y, std::max(0.0, begin) + (all > 0 ? cost * done / all : 0)});
            b.add(line[i]);
        }
        marks.push_back({kNaN, 0, 0});  // the line ends
    }
    if (b.empty()) return out;
    const double cell = std::max({(b.x1 - b.x0) / 300, (b.y1 - b.y0) / 300, walk * most / 100, 5.0});
    const double pad = std::min(walk * most, cell * 60) + cell * 2;
    b = {b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad};
    const auto w = static_cast<uint32_t>(std::ceil((b.x1 - b.x0) / cell)) + 1, h = static_cast<uint32_t>(std::ceil((b.y1 - b.y0) / cell)) + 1;
    b.x1 = b.x0 + (w - 1) * cell, b.y0 = b.y1 - (h - 1) * cell;
    std::vector<double> t(size_t{w} * h, kInf);
    const auto mark = [&](double x, double y, double s) {
        const double c = (x - b.x0) / cell, q = (b.y1 - y) / cell;
        for (int k = 0; k < 4; ++k) {
            const double i = std::floor(c) + (k & 1), j = std::floor(q) + (k >> 1);
            if (i < 0 || j < 0 || i >= w || j >= h) continue;
            double& to = t[static_cast<size_t>(j) * w + static_cast<size_t>(i)];
            to = std::min(to, s + std::hypot(c - i, q - j) * cell / walk);
        }
    };
    for (size_t i = 0; i < marks.size(); ++i) {
        if (std::isnan(marks[i][0])) continue;
        mark(marks[i][0], marks[i][1], marks[i][2]);
        if (i + 1 >= marks.size() || std::isnan(marks[i + 1][0])) continue;
        const auto &p = marks[i], &q = marks[i + 1];
        const int n = static_cast<int>(std::hypot(q[0] - p[0], q[1] - p[1]) / cell * 2);
        for (int k = 1; k <= n; ++k) {
            const double u = static_cast<double>(k) / (n + 1);
            mark(p[0] + (q[0] - p[0]) * u, p[1] + (q[1] - p[1]) * u, p[2] + (q[2] - p[2]) * u);
        }
    }
    // From the roads outward on foot.
    using Open = std::pair<double, uint32_t>;
    std::priority_queue<Open, std::vector<Open>, std::greater<>> open;
    for (uint32_t i = 0; i < t.size(); ++i)
        if (t[i] < most) open.push({t[i], i});
    const double side = cell / walk;
    while (!open.empty()) {
        const auto [s, i] = open.top();
        open.pop();
        if (s > t[i] || s > most) continue;
        const int64_t x = i % w, y = i / w;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int64_t nx = x + dx, ny = y + dy;
                if ((!dx && !dy) || nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                const double next = s + side * (dx && dy ? 1.41421356 : 1);
                const auto k = static_cast<uint32_t>(ny * w + nx);
                if (next < t[k]) t[k] = next, open.push({next, k});
            }
    }
    for (double& s : t) s = -std::min(s, most + side * 2);
    for (const double limit : limits) {
        const double level = -limit;
        Layer area = contours({t, w, h, b}, std::span<const double>(&level, 1), true);
        for (size_t f = 0; f < area.size(); ++f) {
            for (size_t p = area.firstPart(f); p < area.endPart(f); ++p) {
                for (const Pt& q : area.part(p)) out.point({from.at.x + q.x / kx, from.at.y + q.y / ky});
                out.closePart(area.kinds[p]);
            }
        }
        if (out.kinds.size() == out.featAt.back()) continue;
        out.cell("minutes", Cell::number(limit / 60));
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
