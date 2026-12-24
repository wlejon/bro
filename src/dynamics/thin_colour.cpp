// A sheet's points in groups of which no two feel each other: no edge, bend or contact has two
// points of one group, so those of a group can be worked out at once, or in any order, and come out
// the same. Found again each substep, since what touches changes.

#include "thin_solve.h"

#include <algorithm>
#include <bit>

namespace bro::dynamics {

namespace {
constexpr std::size_t kPart = 60;    // points, about, to a part that one thread works through
constexpr std::size_t kParts = 24;   // to a sheet, at most
}  // namespace

// What of a sheet's edges and bends is the same all through a step.
void ThinSolve::rows() {
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k || !k->sheet() || lists[q].led) continue;
        Lists& l = lists[q];
        const std::int32_t o = base[q];
        for (std::int32_t at : l.edge) {
            const Thin::Edge& e = k->edges[static_cast<std::size_t>(at / 4)];
            l.tie.push_back({o + (at % 4 ? e.a : e.b), tieOf(*k, o, e)});
        }
        const auto& corners = k->desc.triangles;
        l.faceAt.assign(k->count() + 1, 0);
        for (std::int32_t p : corners) l.faceAt[static_cast<std::size_t>(p) + 1]++;
        for (std::size_t i = 1; i < l.faceAt.size(); i++) l.faceAt[i] += l.faceAt[i - 1];
        l.face.resize(corners.size());
        std::vector<std::int32_t> next(l.faceAt.begin(), l.faceAt.end() - 1);
        for (std::size_t i = 0; i < corners.size(); i++) l.face[static_cast<std::size_t>(next[static_cast<std::size_t>(corners[i])]++)] = static_cast<std::int32_t>(i);
        std::vector<double> by(k->count(), 0.0);
        std::vector<std::int32_t> to;
        l.pullAt.push_back(0);
        l.shapedAt.push_back(0);
        for (std::size_t i = 0; i < k->count(); i++) {
            double stiff = 0;
            to.clear();
            for (std::int32_t e = l.bendAt[i]; e < l.bendAt[i + 1]; e++) {
                const std::int32_t at = l.bend[static_cast<std::size_t>(e)];
                const Thin::Bend& b = k->bends[static_cast<std::size_t>(at / 4)];
                if (b.rest > 0) { l.shaped.push_back(at); continue; }
                const double mine = b.c[at % 4] / b.compliance;
                stiff += b.c[at % 4] * mine;
                for (int m = 0; m < 4; m++) {
                    if (b.p[m] < 0 || m == at % 4) continue;
                    double& all = by[static_cast<std::size_t>(b.p[m])];
                    if (std::find(to.begin(), to.end(), b.p[m]) == to.end()) to.push_back(b.p[m]);
                    all -= b.c[m] * mine;   // (its four shares come to nothing together: only how they lie to each other counts)
                }
            }
            for (std::int32_t p : to) {
                l.pull.push_back({o + p, by[static_cast<std::size_t>(p)]});
                by[static_cast<std::size_t>(p)] = 0;
            }
            l.pullAt.push_back(static_cast<std::int32_t>(l.pull.size()));
            l.shapedAt.push_back(static_cast<std::int32_t>(l.shaped.size()));
            l.stiff.push_back(stiff);
        }
    }
}

void ThinSolve::colours() {
    groups.resize(t.things.size());
    colour.assign(pt.size(), 0);
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        Groups& g = groups[q];
        g.points.clear();
        g.at.assign(1, 0);
        g.alone.clear();
        g.hung.clear();
        g.meets.clear();
        if (!k || !k->sheet() || lists[q].led) continue;
        const std::size_t parts = std::clamp<std::size_t>(k->count() / kPart, 1, kParts);
        g.meets.assign(parts, 0);
        const auto partOf = [&](std::int32_t i) { return static_cast<std::size_t>(i) * parts / k->count(); };
        const Lists& l = lists[q];
        const std::int32_t o = base[q];
        const auto n = static_cast<std::int32_t>(k->count());
        std::vector<std::int32_t> many;
        for (std::int32_t i = 0; i < n; i++) {
            const auto at = static_cast<std::size_t>(o + i);
            // (What is held on a body moves it, and so all that touches it.)
            if (pt[at].held) {
                if (pt[at].body >= 0 && bodies[static_cast<std::size_t>(pt[at].body)].mass > 0) g.hung.push_back(i);
                continue;
            }
            std::uint64_t taken = 0;   // by those before it; colour 0 is none yet
            const std::size_t part = partOf(i);
            const auto see = [&](std::int32_t p) {
                if (const int c = colour[static_cast<std::size_t>(p)]) {
                    taken |= std::uint64_t{1} << (c - 1);
                    if (const std::size_t its = partOf(p - o); its != part) g.meets[part] |= std::uint64_t{1} << its, g.meets[its] |= std::uint64_t{1} << part;
                }
            };
            for (std::int32_t e = l.tiedAt[static_cast<std::size_t>(i)]; e < l.tiedAt[static_cast<std::size_t>(i) + 1]; e++) see(o + l.tied[static_cast<std::size_t>(e)]);
            for (std::int32_t e = first[at]; e < first[at + 1]; e++) {
                const Contact& c = contacts[static_cast<std::size_t>(ofPoint[static_cast<std::size_t>(e)])];
                for (int m = 0; m < c.points; m++) if (c.p[m] >= o && c.p[m] < o + n) see(c.p[m]);
            }
            const int c = std::countr_one(taken);
            if (c == 64) { g.alone.push_back(i); continue; }
            colour[at] = static_cast<std::uint8_t>(c + 1);
            const std::size_t in = static_cast<std::size_t>(c) * parts + part;
            if (many.size() <= in) many.resize((static_cast<std::size_t>(c) + 1) * parts, 0);
            many[in]++;
        }
        std::stable_sort(g.hung.begin(), g.hung.end(), [&](std::int32_t a, std::int32_t b) { return pt[static_cast<std::size_t>(o + a)].body < pt[static_cast<std::size_t>(o + b)].body; });
        for (std::int32_t m : many) g.at.push_back(g.at.back() + m);
        g.points.resize(static_cast<std::size_t>(g.at.back()));
        std::vector<std::int32_t> to(g.at.begin(), g.at.end() - 1);
        for (std::int32_t i = 0; i < n; i++)
            if (const int c = colour[static_cast<std::size_t>(o + i)]) g.points[static_cast<std::size_t>(to[static_cast<std::size_t>(c - 1) * parts + partOf(i)]++)] = i;
    }
}

}  // namespace bro::dynamics
