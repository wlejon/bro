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

// Frees the standing cell nearest a point and then the others in a box (the room the
// thing that struck takes up), nearest first, while the blow has it to spend. Returns
// what was spent.
float Structure::Impl::strike(V3 point, float budget, V3 mn, V3 mx, std::vector<std::uint32_t>& freed) {
    near.clear();
    const V3 r{chunk, chunk, chunk};
    eachMember(mn - r, mx + r, [&](std::uint32_t mi) {
        const Member& m = members[mi];
        for (int i = 0; i < m.cells; i++) {
            const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
            if (cells[c].piece == kStanding && !cells[c].anchored) near.push_back({length(cells[c].p - point), c});
        }
    });
    std::sort(near.begin(), near.end());
    float spent = 0;
    bool first = true;
    for (const auto& [d, c] : near) {
        // Any of the cell in the box, by more than a skin.
        const V3 p = cells[c].p;
        const Member& m = members[cells[c].member];
        V3 e{-0.02f, -0.02f, -0.02f};
        for (int k = 0; k < 3; k++) {
            const V3 a = axis(m, k);
            e = e + V3{std::fabs(a.x), std::fabs(a.y), std::fabs(a.z)} * cells[c].h[k];
        }
        const bool inside = p.x + e.x >= mn.x && p.x - e.x <= mx.x && p.y + e.y >= mn.y && p.y - e.y <= mx.y &&
                            p.z + e.z >= mn.z && p.z - e.z <= mx.z;
        if (!inside && !first) continue;
        first = false;
        // What it cannot free is left standing in its way, to stop it; and at
        // the budget on loose bodies it can free nothing more.
        const float need = cost(c);
        if (budget < need) break;
        if (maxPieces > 0 && pieceCount + static_cast<int>(freed.size()) >= maxPieces) break;
        budget -= need;
        spent += need;
        part(c);
        leave(c);
        cells[c].piece = kGone;  // until it is given its body
        freed.push_back(c);
    }
    return spent;
}

void Structure::Impl::strikes(float dt) {
    if (blows.empty()) return;
    std::sort(blows.begin(), blows.end(), [](const Blow& a, const Blow& b) {
        if (a.member != b.member) return a.member < b.member;
        if (a.other != b.other) return a.other < b.other;
        if (a.point.x != b.point.x) return a.point.x < b.point.x;
        if (a.point.y != b.point.y) return a.point.y < b.point.y;
        if (a.point.z != b.point.z) return a.point.z < b.point.z;
        return a.energy < b.energy;
    });
    std::vector<std::uint32_t> freed;
    bool any = false;
    for (const Blow& b : blows) {
        if (!world.hasBody(b.other)) continue;
        float lin[3], ang[3], mn[3], mx[3];
        world.velocity(b.other, lin, ang);
        world.bounds(b.other, mn, mx);
        V3 v = from(lin);
        const float mass = world.mass(b.other);
        const float had = mass > 0 ? 0.5f * mass * dot(v, v) : kInf;
        const float budget = std::min(b.energy, had);
        if (!(budget > 0)) continue;
        // The room it takes up now and over the step to come.
        const V3 travel = v * dt;
        const V3 lo{mn[0] + std::min(travel.x, 0.0f), mn[1] + std::min(travel.y, 0.0f), mn[2] + std::min(travel.z, 0.0f)};
        const V3 hi{mx[0] + std::max(travel.x, 0.0f), mx[1] + std::max(travel.y, 0.0f), mx[2] + std::max(travel.z, 0.0f)};
        freed.clear();
        const float used = strike(b.point, budget, lo, hi, freed);
        // What it broke cost the thing that broke it, and what came loose it takes
        // along: they go on together.
        float carried = 0;
        for (std::uint32_t c : freed) carried += cells[c].mass;
        if (mass > 0) {
            const float ratio = (used < had) ? std::max(0.0f, 1.0f - used / had) : 0.0f;
            const float keep = std::sqrt(ratio);
            v = v * (keep * mass / (mass + carried));
            to(lin, v);
            world.setVelocity(b.other, lin, ang);
        }
        std::sort(freed.begin(), freed.end());
        // Each a body (strike() frees no more than the budget has room for).
        for (std::uint32_t c : freed) loose(std::vector<std::uint32_t>{c}, nullptr, V3{}, kWorld, v);
        any = any || !freed.empty();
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
    const V3 at = p.origin + rot(conj(fromQ(pose.q)), point - from(pose.p));
    near.clear();
    for (std::uint32_t c : p.cells) near.push_back({length(cells[c].p - at), c});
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
            const V3 r = (cells[c].p - at) * (1.0f / across);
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
            to(mv.pose.p, from(pose.p) + rot(q, cells[c].p - p.origin));
            const Q turn = mul(q, members[cells[c].member].q);
            mv.pose.q[0] = turn.x;
            mv.pose.q[1] = turn.y;
            mv.pose.q[2] = turn.z;
            mv.pose.q[3] = turn.w;
            moved.push_back(mv);
        }
    };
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
