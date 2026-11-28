#include "structure_internal.h"

#include <chrono>
#include <queue>

namespace bro::dynamics {

using namespace structure_detail;

// What it takes to part a cell from everything it is joined to.
float Structure::Impl::cost(std::uint32_t c) const {
    const Cell& cell = cells[c];
    float sum = 0;
    for (std::uint32_t k = 0; k < cell.adjN; k++) {
        const Joint& e = joints[adj[cell.adj0 + k]];
        if (e.held) sum += e.energy;
    }
    return std::max(sum - cell.damage, 0.0f);
}

// A joint lets go: the faces of its two cells it was across are bare from now on.
void Structure::Impl::let(Joint& e) {
    if (!e.held) return;
    e.held = false;
    jointsHeld--;
    for (int side = 0; side < 2; side++) {
        const std::uint32_t c = side ? e.b : e.a, o = side ? e.a : e.b;
        Cell& cell = cells[c];
        const V3 d = rot(conj(members[cell.member].q), cells[o].p - cell.p);
        int axis = 0;
        float most = -1.0f;
        for (int k = 0; k < 3; k++) {
            const float r = std::fabs(axisOf(d, k)) / std::max(cell.h[k], 1e-6f);
            if (r > most) {
                most = r;
                axis = k;
            }
        }
        cell.faces = static_cast<std::uint8_t>(cell.faces | (1u << (2 * axis + (axisOf(d, axis) > 0 ? 1 : 0))));
        bared.push_back(c);
    }
}

void Structure::Impl::part(std::uint32_t c) {
    const Cell& cell = cells[c];
    for (std::uint32_t k = 0; k < cell.adjN; k++) let(joints[adj[cell.adj0 + k]]);
}

void Structure::Impl::leave(std::uint32_t c) {
    Member& m = members[cells[c].member];
    m.standing--;
    m.stale = true;
    standing--;
}

// Sends the weight of what stands, and of what rests on it, to the ground: each cell's
// goes down the joints on its shortest ways there, shared between them. Cells further
// from the ground sideways than their member spans let go of the cells that are not; a
// joint asked to hang or shear more than it holds lets go; a cell asked to bear more
// than it holds is crushed out. `record` keeps what each joint carries and how far each
// cell is as what they were as built, and breaks nothing. Returns whether anything gave.
bool Structure::Impl::weigh(bool record) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::size_t n = cells.size();
    dist.assign(n, kInf);
    load.assign(n, 0.0f);
    using Entry = std::pair<float, std::uint32_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
    const float over = pressedOver > 0 ? 1.0f / pressedOver : 0.0f;
    for (std::uint32_t i = 0; i < n; i++) {
        Cell& cell = cells[i];
        if (cell.piece == kStanding) {
            load[i] = cell.mass * g + cell.pressed * over;
            if (cell.anchored) {
                dist[i] = 0.0f;
                heap.push({0.0f, i});
            }
        }
        cell.pressed = 0;
    }
    pressedOver = 0;
    order.clear();
    while (!heap.empty()) {
        const Entry top = heap.top();
        heap.pop();
        const std::uint32_t c = top.second;
        if (top.first > dist[c]) continue;
        order.push_back(c);
        const Cell& cell = cells[c];
        for (std::uint32_t k = 0; k < cell.adjN; k++) {
            const Joint& e = joints[adj[cell.adj0 + k]];
            if (!e.held) continue;
            const std::uint32_t o = across(e, c);
            if (cells[o].piece != kStanding) continue;
            const float d = top.first + e.weight;
            if (d < dist[o]) {
                dist[o] = d;
                heap.push({d, o});
            }
        }
    }
    if (record) {
        for (std::uint32_t c : order) cells[c].far0 = dist[c];
    }
    std::vector<std::uint32_t> cut, crushed;
    // Too far out: what is, lets go of what is not, and falls in one piece.
    const std::uint32_t out = ++stamp;
    if (!record) {
        for (std::uint32_t c : order) {
            if (dist[c] > limit(cells[c])) mark[c] = out;
        }
        for (std::uint32_t c : order) {
            if (mark[c] != out) continue;
            const Cell& cell = cells[c];
            for (std::uint32_t k = 0; k < cell.adjN; k++) {
                const std::uint32_t ji = adj[cell.adj0 + k];
                if (joints[ji].held && mark[across(joints[ji], c)] != out) cut.push_back(ji);
            }
        }
    }
    // Furthest from the ground first, so a cell has all it is sent before it sends.
    for (std::size_t at = order.size(); at-- > 0;) {
        const std::uint32_t c = order[at];
        const Cell& cell = cells[c];
        if (cell.anchored) continue;
        int ways = 0;
        const float reach = dist[c] + kEven;
        for (std::uint32_t k = 0; k < cell.adjN; k++) {
            const Joint& e = joints[adj[cell.adj0 + k]];
            if (!e.held) continue;
            const std::uint32_t o = across(e, c);
            if (dist[o] < dist[c] && dist[o] + e.weight <= reach) ways++;
        }
        if (ways < 1) continue;
        const float p = load[c] / static_cast<float>(ways);
        for (std::uint32_t k = 0; k < cell.adjN; k++) {
            const std::uint32_t ji = adj[cell.adj0 + k];
            Joint& e = joints[ji];
            if (!e.held) continue;
            const std::uint32_t o = across(e, c);
            if (!(dist[o] < dist[c] && dist[o] + e.weight <= reach)) continue;
            load[o] += p;
            const std::int8_t to = o == e.a ? 0 : 1;
            if (record) {
                e.p0 = p;
                e.to0 = to;
                continue;
            }
            const bool under = e.upright && (to == 0) == e.aUnder;  // what bears it is beneath
            float cap = e.sigma * e.area;
            if (to == e.to0) cap = std::max(cap, safety * e.p0);
            if (under) cap = bears(e);
            if (p <= cap) continue;
            if (under && !cells[o].anchored) {
                crushed.push_back(o);
            } else {
                cut.push_back(ji);
            }
        }
    }
    bool gave = false;
    for (std::uint32_t ji : cut) {
        if (!joints[ji].held) continue;
        let(joints[ji]);
        gave = true;
    }
    std::sort(crushed.begin(), crushed.end());
    crushed.erase(std::unique(crushed.begin(), crushed.end()), crushed.end());
    for (std::uint32_t c : crushed) {
        part(c);
        leave(c);
        cells[c].piece = kGone;
        gone.push_back(c);
        gave = true;
    }
    solveMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return gave;
}

// What rests on the members that have bodies, kept for the next sending of the weight.
void Structure::Impl::pressing(float /*dt*/) {
    bool any = false;
    for (std::uint32_t mi : held) {
        const Member& m = members[mi];
        if (m.body == kWorld || world.touching(m.body) == 0) continue;
        world.pressing(m.body, pressScratch);
        for (const Press& p : pressScratch) {
            const float down = -dot(from(p.impulse), up);
            if (!(down > 0)) continue;
            const V3 at = from(p.point);
            std::uint32_t nearest = kWorld;
            float best = kInf;
            for (int i = 0; i < m.cells; i++) {
                const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
                if (cells[c].piece != kStanding) continue;
                const V3 diff = cells[c].p - at;
                const float d2 = dot(diff, diff);
                if (d2 < best) {
                    best = d2;
                    nearest = c;
                }
            }
            if (nearest == kWorld) continue;
            cells[nearest].pressed += down;
            any = true;
        }
    }
    if (any) unsettled = true;
    // And on the loose bodies, whichever way it pushes.
    if (push.size() != cells.size()) push.assign(cells.size(), V3{});
    for (const Piece& p : pieces) {
        if (!p.alive || !world.isAwake(p.body) || world.touching(p.body) == 0) continue;
        world.pressing(p.body, pressScratch);
        if (pressScratch.empty()) continue;
        if (p.cells.size() == 1) {
            const std::uint32_t c = p.cells[0];
            for (const Press& pr : pressScratch) cells[c].pressed += length(from(pr.impulse));
            continue;
        }
        const Pose pose = world.pose(p.body);
        const Q back = conj(fromQ(pose.q));
        for (const Press& pr : pressScratch) {
            const V3 at = p.origin + rot(back, from(pr.point) - from(pose.p));
            std::uint32_t nearest = p.cells[0];
            float best = kInf;
            for (std::uint32_t c : p.cells) {
                const V3 diff = cells[c].p - at;
                const float d2 = dot(diff, diff);
                if (d2 < best) {
                    best = d2;
                    nearest = c;
                }
            }
            cells[nearest].pressed += length(from(pr.impulse));
            push[nearest] = push[nearest] + rot(back, from(pr.impulse));
        }
    }
}

}  // namespace bro::dynamics
