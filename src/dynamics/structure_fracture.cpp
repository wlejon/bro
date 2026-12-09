#include "structure_internal.h"

#include <queue>

namespace bro::dynamics {

using namespace structure_detail;

float Structure::Impl::reachOf(std::uint32_t other) const {
    float mn[3], mx[3];
    world.bounds(other, mn, mx);
    const float half = 0.5f * std::min(mx[0] - mn[0], std::min(mx[1] - mn[1], mx[2] - mn[2]));
    return std::min(std::max(half, 0.5f * chunk), kReach) + 0.5f * chunk;
}

// A blow at `point` going along `dir` (unit) dents the standing cells within a reach of it,
// as built: each is pushed along dir by the dent's depth times w = (1 - (r / reach)²)². A
// joint across which w differs is bent by the depth times the difference, at what it
// resists that way with (resists(): a wall pushed through its face bends, one pushed along
// it, a floor met edge on, is pushed along its own plane and holds hard), and tears at
// kDentTear times its give. The dent is as wide as it has to be to take `budget` J: from
// `reach`, it widens until no joint in it tears and it is no deeper than kDentDeep of its
// reach (a wider dent bends each joint less for its depth, and bends more of them), so a
// blow crumples a building's face over a breadth that grows with what it had, and tears
// nothing. Only at `widest` (kDentWide, or less for a blow held to a breadth, a ram, or one
// too fast for the dent to spread far before it is through: dentWidestAt), where
// more than that is left, does it tear: a joint that has
// gone its give lets go and the dent goes deeper on what is left, and at the deepest the
// ring about the middle tears and the middle goes on as one plug. The dent is kept
// (dents): a picture of the structure bends its faces by the same profile, smoothly, where
// the cells only move. Returns the energy spent.
float Structure::Impl::dent(V3 point, V3 dir, float reach, float budget, float& deepAt, float widest) {
    widest = std::max(widest, reach);
    deepAt = 0;
    near.clear();
    {
        const V3 r{reach, reach, reach};
        // The point as built: where it was before the dents it is already in.
        float best = kInf;
        V3 u{};
        eachMember(point - r, point + r, [&](std::uint32_t mi) {
            const Member& m = members[mi];
            for (int i = 0; i < m.cells; i++) {
                const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
                if (cells[c].piece != kStanding) continue;
                const V3 diff = at(c) - point;
                const float d2 = dot(diff, diff);
                if (d2 < best) {
                    best = d2;
                    u = cells[c].u;
                }
            }
        });
        point = point - dir * std::max(0.0f, dot(u, dir));
    }
    // The cells a dent of any reach up to `widest` takes, nearest first, found once: a
    // reach's are the ones nearer than it. (The dent widens a tenth at a time until it
    // takes the blow, and finding them again for each width was most of what a dent cost.)
    nearAll.clear();
    {
        const V3 r{widest, widest, widest};
        eachMember(point - r, point + r, [&](std::uint32_t mi) {
            const Member& m = members[mi];
            for (int i = 0; i < m.cells; i++) {
                const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
                if (cells[c].piece != kStanding || cells[c].anchored) continue;
                const V3 diff = cells[c].p - point;
                const float d2 = dot(diff, diff);
                if (d2 < widest * widest) nearAll.push_back({std::sqrt(d2), c});
            }
        });
        std::sort(nearAll.begin(), nearAll.end());
    }
    // w of each cell within `reach` (mark: tag; load: w), and the joints about them (js).
    std::uint32_t tag = 0;
    std::vector<std::uint32_t> js;
    if (load.size() < cells.size()) load.resize(cells.size());
    if (jointSeen.size() < joints.size()) jointSeen.resize(joints.size(), 0);
    // (Widened, it only adds the cells newly in reach and their joints to what it has.)
    float gatheredAt = -1;
    const auto gather = [&] {
        if (gatheredAt < 0 || reach < gatheredAt) {
            near.clear();
            js.clear();
            tag = ++stamp;
        }
        gatheredAt = reach;
        const std::size_t from = near.size();
        for (std::size_t i = from; i < nearAll.size() && nearAll[i].first < reach; i++) near.push_back(nearAll[i]);
        const float r2 = 1.0f / (reach * reach);
        for (const auto& [d, c] : near) {
            mark[c] = tag;
            const float s = d * d * r2;
            load[c] = (1.0f - s) * (1.0f - s);
        }
        for (std::size_t i = from; i < near.size(); i++) {
            const Cell& cell = cells[near[i].second];
            for (std::uint32_t k = 0; k < cell.adjN; k++) {
                const std::uint32_t ji = adj[cell.adj0 + k];
                if (jointSeen[ji] == tag || !joints[ji].held) continue;
                jointSeen[ji] = tag;
                js.push_back(ji);
            }
        }
    };
    const auto w = [&](std::uint32_t c) { return mark[c] == tag ? load[c] : 0.0f; };
    // What the dent resists with for each metre of its depth, and the deepest it goes
    // before a joint in it tears or it is deeper than kDentDeep of its reach.
    const auto measure = [&](float done, float& k, float& limit) {
        k = 0;
        limit = kDentDeep * reach - done;
        for (const std::uint32_t ji : js) {
            const Joint& e = joints[ji];
            if (!e.held) continue;
            const float dw = std::fabs(w(e.a) - w(e.b));
            if (!(dw > 1e-4f)) continue;
            k += resists(e, dir) * dw;
            limit = std::min(limit, std::max(0.0f, kDentTear * e.give - e.bend) / dw);
        }
    };
    // Presses the dent in at the reach gathered, as deep as the budget pays for: bending
    // only, to just short of the first tear; or tearing, a joint that has gone its give
    // letting go and the dent going deeper on what is left, and at the deepest the ring
    // holding the middle tearing, so the middle goes on with what is left of the blow as
    // one plug. The dent is kept and its cells moved. Returns the energy spent.
    const auto press = [&](bool tear) {
        float spent = 0, depth = 0, k = 0, limit = 0;
        const float deep = kDentDeep * reach;
        // (Each pass tearing lets one joint go at least, so it is done in as many as there are.)
        const std::size_t passes = tear ? js.size() + 1 : 24;
        for (std::size_t pass = 0; pass < passes && budget > 0 && depth < deep; pass++) {
            measure(depth, k, limit);
            if (!(k > 0)) break;
            if (!tear) limit *= 0.98f;
            const float d = std::min(budget / k, limit);
            for (const std::uint32_t ji : js) {
                Joint& e = joints[ji];
                if (!e.held) continue;
                const float dw = std::fabs(w(e.a) - w(e.b));
                if (!(dw > 1e-4f)) continue;
                e.bend += d * dw;
                if (tear && e.bend >= kDentTear * e.give * 0.999f) let(e);
            }
            depth += d;
            spent += k * d;
            budget -= k * d;
            if (!tear || budget / k <= limit) break;  // all of it spent before anything tore
        }
        if (tear && budget > 0 && depth >= deep * 0.999f) {
            for (const std::uint32_t ji : js) {
                Joint& e = joints[ji];
                if (e.held && (w(e.a) > 0.5f) != (w(e.b) > 0.5f)) let(e);
            }
        }
        deepAt += depth;
        dented = std::max(dented, depth);
        if (!(depth > 0)) return spent;
        // The same dent again (a thing pushing on through the same place, a step at a
        // time): it is that one deeper, so a picture has one dent to bend by, not one a step.
        Dent* same = nullptr;
        for (std::size_t i = dents.size(); i-- > 0 && i + 8 >= dents.size();) {
            Dent& o = dents[i];
            if (o.reach == reach && dot(o.dir, dir) > 0.999f && length(o.point - point) < 0.02f * reach) {
                same = &o;
                break;
            }
        }
        if (same) {
            same->depth += depth;
        } else {
            dents.push_back({point, dir, reach, depth});
        }
        dentEdits++;
        for (const auto& [d, c] : near) {
            const float wc = w(c);
            if (!(wc > 0)) continue;
            cells[c].u = cells[c].u + dir * (depth * wc);
            bent(c);
        }
        return spent;
    };
    const float reach0 = reach;
    float k = 0, limit = 0;
    for (;;) {
        gather();
        measure(0.0f, k, limit);
        if ((k > 0 && budget <= k * limit) || reach >= widest) break;
        reach = std::min(reach * 1.1f, widest);
    }
    if (near.empty() || !(k > 0)) return 0;
    // More than even its widest takes: it is bent as far as that goes, and what is left
    // punches through it as wide as the thing that struck.
    const bool over = !(budget <= k * limit);
    float spent = 0;
    if (over && reach > reach0) {
        spent = press(false);
        reach = reach0;
        gather();
    }
    return spent + press(over);
}

// The blows of the step: each body's hardest (it was met as a wall, and stopped there), as
// a dent. What the dent did not spend goes on: the thing comes on through what it tore at
// the speed that is left; else it has spent itself on the dent. It follows the dent in to
// its bottom over the next step, and there it stops (halts): it is met as a wall that
// step, and what it still has going in or out along the blow is taken from it after, so a
// thing that strikes a building rests in its dent, neither through it nor thrown back.
void Structure::Impl::strikes(float dt) {
    for (const auto& [body, dir] : halting) {
        if (!world.hasBody(body)) continue;
        float lin[3], ang[3];
        world.velocity(body, lin, ang);
        V3 v = from(lin);
        to(lin, v - dir * dot(v, dir));
        world.setVelocity(body, lin, ang);
    }
    halting.clear();
    if (blows.empty()) return;
    std::sort(blows.begin(), blows.end(), [](const Blow& a, const Blow& b) {
        if (a.other != b.other) return a.other < b.other;
        if (a.energy != b.energy) return a.energy > b.energy;
        if (a.member != b.member) return a.member < b.member;
        if (a.point.x != b.point.x) return a.point.x < b.point.x;
        if (a.point.y != b.point.y) return a.point.y < b.point.y;
        return a.point.z < b.point.z;
    });
    bool any = false;
    std::uint32_t last = kWorld;
    for (const Blow& b : blows) {
        if (!world.hasBody(b.other) || b.other == last) continue;  // one blow a body a step
        last = b.other;
        float lin[3], ang[3], mn[3], mx[3];
        world.velocity(b.other, lin, ang);
        world.bounds(b.other, mn, mx);
        const float speed = length(b.velocity);
        const float mass = world.mass(b.other);
        if (!(b.energy > 0) || !(speed > 0) || !(mass > 0)) continue;
        const V3 dir = b.velocity * (1.0f / speed);
        // As far about the point as the thing is across, and a cell more; no less than two
        // cells, so a dent is never one cell pushed out of its neighbours.
        const float half = 0.5f * std::min(mx[0] - mn[0], std::min(mx[1] - mn[1], mx[2] - mn[2]));
        const float reach = std::clamp(1.5f * half + chunk, 2.0f * chunk, kDentWide);
        const int before = jointsHeld;
        float depth = 0;
        const float used = dent(b.point, dir, reach, b.energy, depth, dentWidestAt(reach, speed));
        // A hit like any other, though the dent took it and the contact may never have
        // pushed.
        Hit hit;
        hit.a = b.body;
        hit.b = b.other;
        to(hit.point, b.point);
        to(hit.normal, dir * -1.0f);
        hit.speed = speed;
        world.reportHit(hit);
        V3 v = from(lin);
        v = v - dir * dot(v, dir);  // what it kept along the wall
        const float left = b.energy - used;
        if (left > 0.01f * b.energy && jointsHeld != before) {
            v = v + dir * std::sqrt(2.0f * left / mass);
        } else {
            v = v + dir * std::min(speed, depth / dt);
            halting.push_back({b.other, dir});
        }
        to(lin, v);
        world.setVelocity(b.other, lin, ang);
        any = any || jointsHeld != before || used > 0;
    }
    blows.clear();
    if (!any) return;
    release();
    unsettled = true;
}

// A loose body of several cells, struck: cells about the point come away one by one
// while the blow has it to spend, and with more to spend the body cracks further out,
// into blocks twice as far across for each doubling of how far they are from the point.
// What is left goes on as the bodies it is now.
void Structure::Impl::shatter(std::uint32_t pi, V3 point, float budget, float reach) {
    // At the budget a loose body takes the blow whole: nothing comes away to be
    // a body of its own, and nothing is lost from sight.
    if (maxPieces > 0 && pieceCount >= maxPieces) return;
    Piece& p = pieces[pi];
    const Pose pose = world.pose(p.body);
    const V3 where = p.origin + rot(conj(fromQ(pose.q)), point - from(pose.p));
    near.clear();
    for (std::uint32_t c : p.cells) near.push_back({length(at(c) - where), c});
    std::sort(near.begin(), near.end());
    std::vector<std::uint32_t> freed;
    const std::uint32_t tag = ++stamp;
    std::size_t rest = 0;
    for (; rest < near.size(); rest++) {
        if (maxPieces > 0 && freed.size() >= 8) break;
        const std::uint32_t c = near[rest].second;
        if (near[rest].first > reach && !freed.empty()) break;
        const float need = cost(c);
        if (budget < need) {
            cells[c].damage += budget;
            budget = 0;
            break;
        }
        budget -= need;
        part(c);
        freed.push_back(c);
        mark[c] = tag;
        if (freed.size() + 1 >= p.cells.size()) {
            rest++;
            break;
        }
    }
    if (budget > 0 && reach > 0) {
        if (block.size() < cells.size()) block.resize(cells.size());
        for (std::size_t i = rest; i < near.size(); i++) {
            const std::uint32_t c = near[i].second;
            const int band = std::clamp(static_cast<int>(std::log2(std::max(near[i].first, reach) / reach)), 0, 8);
            const float across = 2.0f * chunk * static_cast<float>(1 << band);
            const V3 r = (at(c) - where) * (1.0f / across);
            block[c] = gridKey(static_cast<int>(std::floor(r.x)), static_cast<int>(std::floor(r.y)), static_cast<int>(std::floor(r.z))) ^
                       (static_cast<std::uint64_t>(band) * 0x9E3779B97F4A7C15ull);
        }
        const std::int32_t own = cells[p.cells[0]].piece;
        for (std::size_t i = rest; i < near.size() && budget > 0; i++) {
            const std::uint32_t c = near[i].second;
            const Cell& cell = cells[c];
            for (std::uint32_t k = 0; k < cell.adjN; k++) {
                Joint& e = joints[adj[cell.adj0 + k]];
                if (!e.held) continue;
                const std::uint32_t o = this->across(e, c);
                if (cells[o].piece != own || mark[o] == tag || block[o] == block[c]) continue;
                if (budget < e.energy) {
                    budget = 0;
                    break;
                }
                budget -= e.energy;
                let(e);
            }
        }
    }
    split(pi, freed, false);
}

// Takes cells (already parted from their neighbours) out of a loose body, each as a body
// of its own or, crushed, as nothing; what is left of it goes on as the bodies it is now.
void Structure::Impl::split(std::uint32_t pi, std::vector<std::uint32_t>& out, bool crushed) {
    Piece& p = pieces[pi];
    const Pose pose = world.pose(p.body);
    const std::uint32_t tag = ++stamp;
    for (std::uint32_t c : p.cells) mark[c] = tag;
    for (std::uint32_t c : out) mark[c] = 0;
    const std::vector<std::uint32_t> rest = std::move(p.cells);
    const V3 origin = p.origin;
    const std::uint32_t body = p.body;
    // The new bodies are made from the old one's motion before it goes.
    std::vector<std::vector<std::uint32_t>> made;
    std::sort(out.begin(), out.end());
    for (std::uint32_t c : out) {
        if (crushed) {
            cells[c].piece = kGone;
            gone.push_back(c);
        } else {
            made.push_back({c});
        }
    }
    bodiesOf(rest, tag, made);
    if (out.empty() && made.size() == 1) {  // still one body
        p.cells = rest;
        return;
    }
    p.cells.clear();
    note(bodyPiece, body, -1);
    p.alive = false;
    pieceCount--;
    for (auto& list : made) loose(std::move(list), &pose, origin, body);
    world.removeBody(body);
    pieces[pi].body = kWorld;
    freePieces.push_back(pi);
}

// A loose body is pushed where it touches, and every cell of it has to be moved by that
// push: it goes from the cells touched out through the joints, as the weight of what
// stands goes to the ground. A cell asked to push more than it bears is crushed, and a
// joint asked to pull or shear more than it holds lets go. `force` is the push on the
// whole body, in the space it was built in. Returns whether a joint let go.
bool Structure::Impl::strain(std::uint32_t pi, V3 force, std::vector<std::uint32_t>& out) {
    const Piece& p = pieces[pi];
    if (p.cells.size() < 4 || !(p.mass > 0.0f)) return false;
    const float f = length(force);
    if (!(f > 0.5f * p.mass * g)) return false;
    const V3 dir = force * (1.0f / f);
    const float a = f / p.mass;
    if (dist.size() < cells.size()) dist.resize(cells.size());
    if (load.size() < cells.size()) load.resize(cells.size());
    using Entry = std::pair<float, std::uint32_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
    for (std::uint32_t c : p.cells) {
        load[c] = cells[c].mass * a;
        dist[c] = kInf;
        if (dot(push[c], push[c]) > 0) {
            dist[c] = 0.0f;
            heap.push({0.0f, c});
        }
    }
    const std::int32_t own = cells[p.cells[0]].piece;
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
            if (cells[o].piece != own) continue;
            const float d = top.first + length(cells[o].p - cell.p);
            if (d < dist[o]) {
                dist[o] = d;
                heap.push({d, o});
            }
        }
    }
    std::vector<std::uint32_t> cut;
    const auto way = [&](const Joint& e, std::uint32_t c, std::uint32_t o) {
        return e.held && cells[o].piece == own && dist[o] < dist[c] &&
               dist[o] + length(cells[o].p - cells[c].p) <= dist[c] + kEven;
    };
    for (std::size_t at = order.size(); at-- > 0;) {
        const std::uint32_t c = order[at];
        const Cell& cell = cells[c];
        if (!(dist[c] > 0)) continue;
        int ways = 0;
        for (std::uint32_t k = 0; k < cell.adjN; k++) {
            const Joint& e = joints[adj[cell.adj0 + k]];
            if (way(e, c, across(e, c))) ways++;
        }
        if (ways < 1) continue;
        const float share = load[c] / static_cast<float>(ways);
        for (std::uint32_t k = 0; k < cell.adjN; k++) {
            const std::uint32_t ji = adj[cell.adj0 + k];
            const Joint& e = joints[ji];
            const std::uint32_t o = across(e, c);
            if (!way(e, c, o)) continue;
            load[o] += share;
            const V3 d = cell.p - cells[o].p;
            const bool pushes = dot(d, dir) > 0.7f * length(d);  // o is behind c, the way the push goes
            if (share <= (pushes ? bears(e) : e.sigma * e.area)) continue;
            if (pushes) {
                out.push_back(o);
            } else {
                cut.push_back(ji);
            }
        }
    }
    for (std::uint32_t ji : cut) let(joints[ji]);
    return !cut.empty();
}

// A loose body pushed where it touches is bent by it: across each plane of its grid the
// part to one side is held to the rest by the joints through that plane, which share
// the pull, the shear and the turning between them as a beam's section does. A joint
// asked for more than its material holds lets go, and the others take what it carried.
// `force` is the push on the whole body, in the space it was built in.
bool Structure::Impl::bend(std::uint32_t pi, V3 force, float window) {
    const Piece& p = pieces[pi];
    if (p.cells.size() < kBeam || !(p.mass > 0.0f) || !(window > 0.0f)) return false;
    if (!(length(force) > 0.5f * p.mass * g)) return false;
    const V3 acc = force * (1.0f / p.mass);
    const std::int32_t own = cells[p.cells[0]].piece;
    const float over = 1.0f / window;
    struct Side {
        float m = 0;
        V3 mp, f, t;
    };
    std::vector<Side> sides;
    std::vector<std::vector<std::uint32_t>> crossing;
    bool any = false;
    for (int k = 0; k < 3; k++) {
        const int u = (k + 1) % 3, v = (k + 2) % 3;
        float lo = kInf, hi = -kInf;
        for (std::uint32_t c : p.cells) {
            lo = std::min(lo, axisOf(cells[c].p, k));
            hi = std::max(hi, axisOf(cells[c].p, k));
        }
        const int layers = static_cast<int>(std::floor((hi - lo) / chunk + 0.5f)) + 1;
        if (layers < 2) continue;
        const auto layerOf = [&](std::uint32_t c) {
            return std::clamp(static_cast<int>(std::floor((axisOf(cells[c].p, k) - lo) / chunk + 0.5f)), 0, layers - 1);
        };
        sides.assign(static_cast<std::size_t>(layers), Side{});
        crossing.assign(static_cast<std::size_t>(layers), {});
        for (std::uint32_t c : p.cells) {
            const Cell& cell = cells[c];
            const int l = layerOf(c);
            Side& s = sides[static_cast<std::size_t>(l)];
            const V3 f = push[c] * over;
            s.m += cell.mass;
            s.mp = s.mp + cell.p * cell.mass;
            s.f = s.f + f;
            s.t = s.t + cross(cell.p, f);
            for (std::uint32_t j = 0; j < cell.adjN; j++) {
                const std::uint32_t ji = adj[cell.adj0 + j];
                const Joint& e = joints[ji];
                const std::uint32_t o = across(e, c);
                if (!e.held || o < c || cells[o].piece != own) continue;
                const int lo2 = layerOf(o);
                if (lo2 != l) crossing[static_cast<std::size_t>(std::min(l, lo2))].push_back(ji);
            }
        }
        Side sum;
        for (int l = 0; l + 1 < layers; l++) {
            const Side& s = sides[static_cast<std::size_t>(l)];
            sum.m += s.m;
            sum.mp = sum.mp + s.mp;
            sum.f = sum.f + s.f;
            sum.t = sum.t + s.t;
            const std::vector<std::uint32_t>& through = crossing[static_cast<std::size_t>(l)];
            if (through.empty() || !(sum.m > 0)) continue;
            for (int pass = 0; pass < 3; pass++) {
                float area = 0;
                V3 r0{};
                for (std::uint32_t ji : through) {
                    const Joint& e = joints[ji];
                    if (!e.held) continue;
                    area += e.area;
                    r0 = r0 + (cells[e.a].p + cells[e.b].p) * (0.5f * e.area);
                }
                if (!(area > 0)) break;
                r0 = r0 * (1.0f / area);
                // What has to come through the plane for the near side to move as the body does.
                const V3 need = acc * sum.m - sum.f;
                const V3 turn = cross(sum.mp * (1.0f / sum.m) - r0, acc * sum.m) - (sum.t - cross(r0, sum.f));
                float iu = 0, iv = 0;
                for (std::uint32_t ji : through) {
                    const Joint& e = joints[ji];
                    if (!e.held) continue;
                    const V3 d = (cells[e.a].p + cells[e.b].p) * 0.5f - r0;
                    iu += e.area * (axisOf(d, u) * axisOf(d, u) + e.area / 12.0f);
                    iv += e.area * (axisOf(d, v) * axisOf(d, v) + e.area / 12.0f);
                }
                const float pull = axisOf(need, k) / area;
                const float shear = std::sqrt(axisOf(need, u) * axisOf(need, u) + axisOf(need, v) * axisOf(need, v)) / area;
                const float bv = axisOf(turn, u) / iv, bu = -axisOf(turn, v) / iu;
                bool let = false;
                for (std::uint32_t ji : through) {
                    Joint& e = joints[ji];
                    if (!e.held) continue;
                    const V3 d = (cells[e.a].p + cells[e.b].p) * 0.5f - r0;
                    const float edge = 0.5f * std::sqrt(e.area) * (std::fabs(bv) + std::fabs(bu));
                    const float stress = std::max(pull + bv * axisOf(d, v) + bu * axisOf(d, u) + edge, 0.0f) + shear;
                    if (stress <= e.sigma) continue;
                    this->let(e);
                    let = true;
                }
                if (!let) break;
                any = true;
            }
        }
    }
    return any;
}

// The cells of loose bodies pressed harder than their material bears are crushed, and
// the bodies come apart where the push through them is more than they hold.
void Structure::Impl::squeeze(float window) {
    if (!(window > 0)) return;
    if (push.size() != cells.size()) push.assign(cells.size(), V3{});
    std::vector<std::uint32_t> out;
    for (std::uint32_t pi = 0; pi < pieces.size(); pi++) {
        if (!pieces[pi].alive || !world.isAwake(pieces[pi].body)) continue;
        out.clear();
        V3 sum{};
        for (std::uint32_t c : pieces[pi].cells) sum = sum + push[c];
        // What gives sends what it carried another way, and that may give in turn.
        bool cut = bend(pi, sum * (1.0f / window), window);
        for (int pass = 0; pass < kPasses; pass++) {
            const std::size_t had = out.size();
            const bool let = strain(pi, sum * (1.0f / window), out);
            cut = cut || let;
            for (std::size_t i = had; i < out.size(); i++) part(out[i]);
            if (!let && out.size() == had) break;
        }
        for (std::uint32_t c : pieces[pi].cells) {
            push[c] = V3{};
            Cell& cell = cells[c];
            if (cell.pressed > 0) {
                // What goes in one side comes out the other: half of what touched it.
                const float force = 0.5f * cell.pressed / window;
                float h0 = cell.h[0], h1 = cell.h[1], h2 = cell.h[2];
                if (h0 < h1) std::swap(h0, h1);
                if (h1 < h2) std::swap(h1, h2);
                if (h0 < h1) std::swap(h0, h1);
                if (force > cell.crush * 4.0f * h0 * h1) out.push_back(c);
            }
            cell.pressed = 0;
        }
        if (out.empty() && !cut) continue;
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        for (std::uint32_t c : out) part(c);
        split(pi, out, true);
    }
}

void Structure::Impl::landings() {
    struct Landing {
        std::uint32_t piece;
        V3 point;
        float energy, reach;
    };
    std::vector<Landing> list;
    for (const Hit& h : world.hits()) {
        for (int side = 0; side < 2; side++) {
            const std::uint32_t mine = side ? h.b : h.a, other = side ? h.a : h.b;
            const std::int32_t pi = pieceOf(mine);
            if (pi < 0 || pieces[static_cast<std::size_t>(pi)].cells.size() < 2) continue;
            const float m1 = pieces[static_cast<std::size_t>(pi)].mass;
            const float m2 = world.hasBody(other) ? world.mass(other) : 0.0f;
            const float mu = m2 > 0 ? m1 * m2 / (m1 + m2) : m1;
            // Half of what the meeting loses goes into each of the two, and most of that
            // into heat and dust, not into parting joints.
            const float energy = kLanding * 0.25f * mu * h.speed * h.speed;
            auto it = std::find_if(list.begin(), list.end(), [&](const Landing& l) { return l.piece == static_cast<std::uint32_t>(pi); });
            if (it == list.end()) {
                list.push_back({static_cast<std::uint32_t>(pi), from(h.point), energy, reachOf(other)});
            } else if (energy > it->energy) {
                it->point = from(h.point);
                it->energy = energy;
                it->reach = reachOf(other);
            }
        }
    }
    for (const Landing& l : list) shatter(l.piece, l.point, l.energy, l.reach);
}

void Structure::Impl::report() {
    faces.clear();
    const std::uint32_t tag = ++stamp;
    for (std::uint32_t c : bared) {
        if (mark[c] == tag) continue;
        mark[c] = tag;
        faces.push_back({c, cells[c].faces});
    }
    bared.clear();
    moved.clear();
    const auto add = [&](const Piece& p, const Pose& pose) {
        const Q q = fromQ(pose.q);
        for (std::uint32_t c : p.cells) {
            CellMove mv;
            mv.cell = c;
            to(mv.pose.p, from(pose.p) + rot(q, at(c) - p.origin));
            const Q turn = mul(q, members[cells[c].member].q);
            mv.pose.q[0] = turn.x;
            mv.pose.q[1] = turn.y;
            mv.pose.q[2] = turn.z;
            mv.pose.q[3] = turn.w;
            moved.push_back(mv);
        }
    };
    // The standing cells bent this step, where they are bent to.
    for (const std::uint32_t c : bentNow) {
        if (cells[c].piece != kStanding) continue;
        CellMove mv;
        mv.cell = c;
        to(mv.pose.p, at(c));
        const Q turn = members[cells[c].member].q;
        mv.pose.q[0] = turn.x;
        mv.pose.q[1] = turn.y;
        mv.pose.q[2] = turn.z;
        mv.pose.q[3] = turn.w;
        moved.push_back(mv);
    }
    bentNow.clear();
    for (const Moved& m : world.moved()) {
        const std::int32_t pi = pieceOf(m.body);
        if (pi < 0 || pieces[static_cast<std::size_t>(pi)].fresh) continue;
        add(pieces[static_cast<std::size_t>(pi)], m.pose);
    }
    for (Piece& p : pieces) {
        if (!p.alive || !p.fresh) continue;
        p.fresh = false;
        add(p, world.pose(p.body));
    }
}

}  // namespace bro::dynamics
