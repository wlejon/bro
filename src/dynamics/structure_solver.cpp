#include "structure_internal.h"

#include <chrono>
#include <queue>

namespace bro::dynamics {

using namespace structure_detail;

// What it takes to part a cell from everything it is joined to: what each joint has left
// to give, at what it holds.
float Structure::Impl::cost(std::uint32_t c) const {
    const Cell& cell = cells[c];
    float sum = 0;
    for (std::uint32_t k = 0; k < cell.adjN; k++) {
        const Joint& e = joints[adj[cell.adj0 + k]];
        if (e.held) sum += e.energy * std::max(0.0f, 1.0f - e.strain / e.give);
    }
    return std::max(sum - cell.damage, 0.0f);
}

float StructurePlan::giveOf(const Joint& e) const {
    if (!e.bearing) return e.give;
    // The upper cell's height, along up.
    const Cell& top = cells[e.aUnder ? e.b : e.a];
    const Member& m = members[top.member];
    float tall = 0;
    for (int k = 0; k < 3; k++) tall += std::fabs(dot(axis(m, k), up)) * top.h[k];
    return std::max(e.give, kCrushGive * 2.0f * tall);
}

// A joint lets go: the faces of its two cells it was across are bare from now on.
void Structure::Impl::let(Joint& e) {
    if (!e.held) return;
    e.held = false;
    e.rate = 0;
    jointsHeld--;
    stepFracArea += e.area;
    stepFracEnergy += e.energy;
    stepFracPos = stepFracPos + (at(e.a) + at(e.b)) * (0.5f * e.area);
    stepFracCount++;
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
        cut.push_back(c);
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
    cells[c].sag = 0;
}

void Structure::Impl::bent(std::uint32_t c) {
    Cell& cell = cells[c];
    Member& m = members[cell.member];
    if (!m.bent) m.bent = true;
    // (A held member's body is rebuilt once a cell has moved enough from where it has it,
    // and not more often than kRebuildEvery steps: a sag of millimetres a step would
    // rebuild every loaded member every step.)
    if (m.body != kWorld) {
        const V3 d = cell.u - cell.uHeld;
        if (dot(d, d) > kHeldBend * kHeldBend) m.bentStale = true;
    }
    if (cell.told != static_cast<std::uint32_t>(tick)) {
        cell.told = static_cast<std::uint32_t>(tick);
        bentNow.push_back(c);
    }
    deepest = std::max(deepest, length(cell.u));
}

// Sends the weight of what stands, and of what rests on it, to the ground: each cell's goes
// down every joint to a cell nearer the ground, shared by the joints' areas and how little
// further round each way is. A joint asked for more than it holds yields: it is given a rate
// to stretch at (flow() stretches it, and sinks what it holds), and what it holds is more the
// further it has stretched. `record` keeps what each joint carries as what it carried as
// built, and yields nothing. Returns whether anything yields.
bool StructurePlan::weigh(bool record) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::size_t n = cells.size();
    if (waysHeld != jointsHeld || waysStanding != standing) findWays();
    load.assign(n, 0.0f);
    const float over = pressedOver > 0 ? 1.0f / pressedOver : 0.0f;
    for (std::uint32_t i = 0; i < n; i++) {
        Cell& cell = cells[i];
        if (cell.piece == kStanding) load[i] = cell.mass * g + cell.pressed * over;
        cell.pressed = 0;
        cell.sag = 0;
    }
    pressedOver = 0;
    for (const std::uint32_t ji : yielding) joints[ji].rate = 0;
    yielding.clear();
    // Furthest from the ground first, so a cell has all it is sent before it sends.
    for (std::size_t at = waysOrder.size(); at-- > 0;) {
        const std::uint32_t c = waysOrder[at];
        for (std::uint32_t w = waysAt[at]; w < waysAt[at + 1]; w++) {
            const Way& way = ways[w];
            Joint& e = joints[way.joint];
            const std::uint32_t o = way.to;
            const float p = load[c] * way.share;
            load[o] += p;
            if (record) {
                e.p0 = p;
                continue;
            }
            const bool under = e.upright && (o == e.a) == e.aUnder;  // what bears it is beneath
            // (What it carried as built, it holds either way: a joint is not weaker for the
            // load having come round the other way.)
            float cap = under ? bears(e) : std::max(e.sigma * e.area, safety * e.p0);
            e.bearing = under && !cells[o].anchored;
            cap *= 1.0f + kHarden * std::min(1.0f, e.strain / giveOf(e));
            if (p <= cap) continue;
            e.rate = std::min(kFlowMax, kFlow * (p / cap - 1.0f));
            yielding.push_back(way.joint);
        }
    }
    // What a joint holds up sinks as it stretches: each cell as fast as its ways down do,
    // nearest the ground first.
    sinking.clear();
    if (!record && !yielding.empty()) {
        for (std::size_t at = 0; at < waysOrder.size(); at++) {
            if (waysAt[at] == waysAt[at + 1]) continue;
            Cell& cell = cells[waysOrder[at]];
            float rate = 0;
            for (std::uint32_t w = waysAt[at]; w < waysAt[at + 1]; w++) {
                rate += ways[w].share * (cells[ways[w].to].sag + joints[ways[w].joint].rate);
            }
            // (No faster than one joint yields at its fastest: storeys crushing one on
            // another come down a storey at a time, not all of them at once.)
            cell.sag = std::min(rate, kFlowMax);
            if (cell.sag > 1e-4f) sinking.push_back(waysOrder[at]);
        }
    }
    solveMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return !yielding.empty();
}

// The ways down, from the ground up: each standing cell's way round to the ground (through
// held joints, as long as it goes sideways), and the joints from it to a cell nearer, each
// with its share of what the cell sends.
void StructurePlan::findWays() {
    waysHeld = jointsHeld;
    waysStanding = standing;
    const std::size_t n = cells.size();
    dist.assign(n, kInf);
    using Entry = std::pair<float, std::uint32_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
    for (std::uint32_t i = 0; i < n; i++) {
        if (cells[i].piece == kStanding && cells[i].anchored) {
            dist[i] = 0.0f;
            heap.push({0.0f, i});
        }
    }
    std::vector<std::uint32_t>& order = waysOrder;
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
    // A way down from c through e: its share of c's load, unnormalised: what its section
    // holds that way (pressed onto the cell under it: crush; else sigma), less the further
    // round it goes. So a floor's weight goes to the columns and walls that hold it, not
    // into a thin panel beside them.
    const float round = 1.0f / chunk;
    const auto way = [&](const Joint& e, std::uint32_t c, std::uint32_t o) {
        if (!e.held || cells[o].piece != kStanding || !(dist[o] < dist[c])) return 0.0f;
        const bool under = e.upright && (o == e.a) == e.aUnder;
        return (under ? e.crush : e.sigma) * e.area * std::exp(-std::max(0.0f, dist[o] + e.weight - dist[c]) * round);
    };
    ways.clear();
    waysAt.assign(order.size() + 1, 0);
    for (std::size_t at = 0; at < order.size(); at++) {
        const std::uint32_t c = order[at];
        const Cell& cell = cells[c];
        const std::size_t first = ways.size();
        waysAt[at] = static_cast<std::uint32_t>(first);
        if (cell.anchored) continue;
        float sum = 0;
        for (std::uint32_t k = 0; k < cell.adjN; k++) {
            const std::uint32_t ji = adj[cell.adj0 + k];
            const std::uint32_t o = across(joints[ji], c);
            const float w = way(joints[ji], c, o);
            if (!(w > 0)) continue;
            sum += w;
            ways.push_back({ji, o, w});
        }
        if (!(sum > 0)) {
            ways.resize(first);
            continue;
        }
        for (std::size_t w = first; w < ways.size(); w++) ways[w].share /= sum;
    }
    waysAt[order.size()] = static_cast<std::uint32_t>(ways.size());
}

// One step of what yields: the joints stretch, the cells they hold up sink, and a joint that
// has gone its give parts (or, bearing, crushes the cell under it).
void Structure::Impl::flow(float dt) {
    if (yielding.empty() && sinking.empty()) return;
    bool gave = false;
    std::vector<std::uint32_t> crushed;
    for (const std::uint32_t ji : yielding) {
        Joint& e = joints[ji];
        if (!e.held || !(e.rate > 0)) continue;
        e.strain += e.rate * dt;
        if (e.strain < giveOf(e)) continue;
        if (e.bearing) {
            const std::uint32_t under = e.aUnder ? e.a : e.b;
            if (cells[under].piece == kStanding && !cells[under].anchored) crushed.push_back(under);
        }
        let(e);
        gave = true;
    }
    const V3 down = up * -1.0f;
    for (const std::uint32_t c : sinking) {
        Cell& cell = cells[c];
        if (cell.piece != kStanding || !(cell.sag > 0)) continue;
        cell.u = cell.u + down * (cell.sag * dt);
        sunk = std::max(sunk, -dot(cell.u, up));
        bent(c);
    }
    std::sort(crushed.begin(), crushed.end());
    crushed.erase(std::unique(crushed.begin(), crushed.end()), crushed.end());
    for (std::uint32_t c : crushed) {
        if (cells[c].piece != kStanding) continue;
        part(c);
        leave(c);
        cells[c].piece = kGone;
        gone.push_back(c);
    }
    if (gave) {
        release();
        unsettled = true;
    }
}

// What rests on the members that have bodies, kept for the next sending of the weight: no
// more, on any one step, than four times the weight of what presses (a body landing is a
// blow, met as one, not weight).
void Structure::Impl::pressing(float dt) {
    bool any = false;
    for (std::uint32_t mi : held) {
        const Member& m = members[mi];
        if (m.body == kWorld || world.touching(m.body) == 0) continue;
        world.pressing(m.body, pressScratch);
        for (const Press& p : pressScratch) {
            float down = -dot(from(p.impulse), up);
            if (!(down > 0)) continue;
            const float heavy = world.hasBody(p.other) ? world.mass(p.other) : 0.0f;
            down = std::min(down, 4.0f * heavy * g * dt);
            if (!(down > 0)) continue;
            const V3 at = from(p.point);
            std::uint32_t nearest = kWorld;
            float best = kInf;
            for (int i = 0; i < m.cells; i++) {
                const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
                if (cells[c].piece != kStanding) continue;
                const V3 diff = this->at(c) - at;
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
            const V3 where = p.origin + rot(back, from(pr.point) - from(pose.p));
            std::uint32_t nearest = p.cells[0];
            float best = kInf;
            for (std::uint32_t c : p.cells) {
                const V3 diff = at(c) - where;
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
