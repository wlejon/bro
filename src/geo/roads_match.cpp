// A recorded track put on the roads it was driven on: of all the places near each
// point, those whose ways from one to the next are about as long as the straight
// line (Viterbi over a hidden Markov model).

#include "geo/measure.h"
#include "geo/roads_reach.h"
#include "util/parallel.h"

#include <algorithm>

namespace bro::geo {

Layer Network::match(std::span<const Pt> track, double sigma, double reach, std::vector<Snap>& placed) const {
    constexpr size_t kChoices = 8;
    constexpr double kBeta = 12;  // metres a way is commonly longer than the straight line
    sigma = std::max(sigma, 0.5);
    const auto apart = [&](Pt a, Pt b) { return sphere_ ? distance(a, b) : std::hypot(b.x - a.x, b.y - a.y); };
    placed.assign(track.size(), {});
    // Points closer together than the receiver's error say nothing of the way.
    std::vector<size_t> kept;
    for (size_t i = 0; i < track.size(); ++i) {
        if (!std::isfinite(track[i].x) || !std::isfinite(track[i].y)) continue;
        if (kept.empty() || i + 1 == track.size() || apart(track[kept.back()], track[i]) > sigma * 2) kept.push_back(i);
    }
    std::vector<std::vector<Snap>> choice(kept.size());
    util::parallelFor(kept.size(), 8, [&](size_t k) { choice[k] = snap(track[kept[k]], reach, kChoices); });

    // The road from one choice to another; its length, or infinity.
    const auto link = [&](Reach& r, const Snap& a, const Snap& b, uint32_t* node, uint32_t* last) {
        uint32_t direct = kNever;
        double best = along(a, b, &direct).metres;
        if (direct == kNever) best = kInf;
        else if (last) *last = direct;
        for (const Start& s : starts(b, true)) {
            const uint32_t i = r.find(s.node);
            if (i == Reach::kNone) continue;
            const double metres = (static_cast<double>(r.e[i].dm) + s.dm) / 10;
            if (metres >= best) continue;
            best = metres;
            if (node) *node = i;
            if (last) *last = s.directed;
        }
        return best;
    };
    struct State {
        double score = -kInf;
        uint32_t before = kNever;
    };
    std::vector<std::vector<State>> state(kept.size());
    std::vector<uint8_t> begins(kept.size());
    const auto near = [&](size_t k, size_t c) {
        const double z = choice[k][c].away / sigma;
        return -0.5 * z * z;
    };
    size_t last = ~size_t{0};  // the point before that has choices
    std::vector<size_t> prev(kept.size(), ~size_t{0});
    for (size_t k = 0; k < kept.size(); ++k) {
        if (choice[k].empty()) continue;
        state[k].resize(choice[k].size());
        if (last != ~size_t{0} && k - last <= 4) {
            const double straight = apart(track[kept[last]], track[kept[k]]);
            const auto far = static_cast<uint64_t>((straight * 3 + 300) * 10);
            for (size_t a = 0; a < choice[last].size(); ++a) {
                if (state[last][a].score == -kInf) continue;
                thread_local Reach r;
                spread(r, starts(choice[last][a], false), 360000, far);
                for (size_t b = 0; b < choice[k].size(); ++b) {
                    const double metres = link(r, choice[last][a], choice[k][b], nullptr, nullptr);
                    if (metres > straight * 3 + 300) continue;
                    const double score = state[last][a].score - std::fabs(metres - straight) / kBeta + near(k, b);
                    if (score > state[k][b].score) state[k][b] = {score, static_cast<uint32_t>(a)};
                }
            }
            prev[k] = last;
        }
        if (std::all_of(state[k].begin(), state[k].end(), [](const State& s) { return s.score == -kInf; })) {
            begins[k] = 1;
            for (size_t c = 0; c < choice[k].size(); ++c) state[k][c] = {near(k, c), kNever};
        }
        last = k;
    }

    // Back from the end of each piece.
    std::vector<uint32_t> taken(kept.size(), kNever);
    bool fresh = true;
    for (size_t k = kept.size(); k-- > 0;) {
        if (choice[k].empty()) continue;
        if (fresh) {
            const auto best = std::max_element(state[k].begin(), state[k].end(), [](const State& a, const State& b) { return a.score < b.score; });
            taken[k] = static_cast<uint32_t>(best - state[k].begin());
        }
        fresh = begins[k] != 0;
        if (!fresh) taken[prev[k]] = state[k][taken[k]].before;
        placed[kept[k]] = choice[k][taken[k]];
    }

    Layer out;
    out.name = "matched";
    out.epsg = sphere_ ? 4326 : 0;
    std::vector<Pt> line;
    double metres = 0, spent = 0;
    size_t first = 0, end = 0;
    const auto close = [&] {
        out.points(line);
        if (out.closePart(Part::Line)) {
            out.cell("metres", Cell::number(metres));
            out.cell("seconds", Cell::number(spent));
            out.cell("first", Cell::number(static_cast<double>(first)));
            out.cell("last", Cell::number(static_cast<double>(end)));
            out.closeFeature();
        }
        line.clear();
        metres = spent = 0;
    };
    const auto shareOf = [](uint32_t d, double t) { return d & 1 ? 1 - t : t; };
    for (size_t k = 0; k < kept.size(); ++k) {
        if (choice[k].empty()) continue;
        const Snap& b = choice[k][taken[k]];
        if (begins[k]) {
            close();
            first = end = kept[k];
            line.push_back(b.at);
            continue;
        }
        const Snap& a = choice[prev[k]][taken[prev[k]]];
        const double straight = apart(track[kept[prev[k]]], track[kept[k]]);
        const auto from = starts(a, false);
        thread_local Reach r;
        spread(r, from, 360000, static_cast<uint64_t>((straight * 3 + 300) * 10));
        uint32_t node = Reach::kNone, road = kNever;
        const double length = link(r, a, b, &node, &road);
        end = kept[k];
        if (!std::isfinite(length)) continue;
        metres += length;
        if (node == Reach::kNone) {
            addPart(line, road, shareOf(road, a.t), shareOf(road, b.t));
            spent += seconds(road) * std::fabs(b.t - a.t);
            continue;
        }
        std::vector<uint32_t> roads;
        uint32_t i = node;
        for (; r.e[i].parent != Reach::kNone; i = r.e[i].parent) roads.push_back(r.e[i].arc->via & 0x7FFFFFFFu);
        const uint32_t head = from[r.e[i].start].directed;
        addPart(line, head, shareOf(head, a.t), 1);
        for (size_t q = roads.size(); q-- > 0;) addPart(line, roads[q], 0, 1);
        addPart(line, road, 0, shareOf(road, b.t));
        spent += r.e[node].cost / 100.0 + seconds(road) * shareOf(road, b.t);
    }
    close();

    // Points passed over go to the nearer road of their neighbours.
    size_t k = 0;
    for (size_t i = 0; i < track.size(); ++i) {
        while (k + 1 < kept.size() && kept[k + 1] <= i) ++k;
        if (kept.empty() || placed[i].road != kNever || !std::isfinite(track[i].x) || !std::isfinite(track[i].y)) continue;
        Snap best;
        best.away = reach;
        for (const size_t n : {k, k + 1}) {
            if (n >= kept.size() || placed[kept[n]].road == kNever) continue;
            const uint32_t road = placed[kept[n]].road;
            for (const Snap& s : snap(track[i], reach, kChoices))
                if (s.road == road && s.away <= best.away) best = s;
        }
        placed[i] = best;
    }
    return out;
}

}  // namespace bro::geo
