// A sheet's points in groups of which no two feel each other: no edge, bend or contact has two
// points of one group, so those of a group can be worked out at once, or in any order, and come out
// the same. Found again each substep, since what touches changes.

#include "thin_solve.h"

#include <bit>

namespace bro::dynamics {

void ThinSolve::colours() {
    groups.resize(t.things.size());
    colour.assign(pt.size(), 0);
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        Groups& g = groups[q];
        g.points.clear();
        g.at.assign(1, 0);
        g.alone.clear();
        if (!k || !k->sheet()) continue;
        const Lists& l = lists[q];
        const std::int32_t o = base[q];
        const auto n = static_cast<std::int32_t>(k->count());
        std::vector<std::int32_t> many;
        for (std::int32_t i = 0; i < n; i++) {
            const auto at = static_cast<std::size_t>(o + i);
            // (What is held on a body moves it, and so all that touches it.)
            if (pt[at].held) { g.alone.push_back(i); continue; }
            std::uint64_t taken = 0;   // by those before it; colour 0 is none yet
            const auto see = [&](std::int32_t p) { if (const int c = colour[static_cast<std::size_t>(p)]) taken |= std::uint64_t{1} << (c - 1); };
            for (std::int32_t e = l.tiedAt[static_cast<std::size_t>(i)]; e < l.tiedAt[static_cast<std::size_t>(i) + 1]; e++) see(o + l.tied[static_cast<std::size_t>(e)]);
            for (std::int32_t e = first[at]; e < first[at + 1]; e++) {
                const Contact& c = contacts[static_cast<std::size_t>(ofPoint[static_cast<std::size_t>(e)])];
                for (int m = 0; m < c.points; m++) if (c.p[m] >= o && c.p[m] < o + n) see(c.p[m]);
            }
            const int c = std::countr_one(taken);
            if (c == 64) { g.alone.push_back(i); continue; }
            colour[at] = static_cast<std::uint8_t>(c + 1);
            if (many.size() <= static_cast<std::size_t>(c)) many.resize(static_cast<std::size_t>(c) + 1, 0);
            many[static_cast<std::size_t>(c)]++;
        }
        for (std::int32_t m : many) g.at.push_back(g.at.back() + m);
        g.points.resize(static_cast<std::size_t>(g.at.back()));
        std::vector<std::int32_t> to(g.at.begin(), g.at.end() - 1);
        for (std::int32_t i = 0; i < n; i++)
            if (const int c = colour[static_cast<std::size_t>(o + i)]) g.points[static_cast<std::size_t>(to[static_cast<std::size_t>(c - 1)]++)] = i;
    }
}

}  // namespace bro::dynamics
