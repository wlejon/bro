#include "structure_internal.h"

namespace bro::dynamics {

using namespace structure_detail;

Structure::Structure(World& world, std::uint32_t index, const StructurePlan& plan)
    : impl_(std::make_unique<Impl>(world, index, plan)) {}
Structure::~Structure() = default;

const std::vector<CellInfo>& Structure::cells() const { return impl_->info; }

void Structure::state(std::vector<std::int32_t>& out) const {
    out.resize(impl_->cells.size());
    for (std::size_t i = 0; i < out.size(); i++) {
        const std::int32_t p = impl_->cells[i].piece;
        out[i] = p < 0 ? p : static_cast<std::int32_t>(impl_->pieces[static_cast<std::size_t>(p)].body);
    }
}

const std::vector<CellMove>& Structure::moved() const { return impl_->moved; }
const std::vector<std::uint32_t>& Structure::crushed() const { return impl_->gone; }
const std::vector<CellFaces>& Structure::bared() const { return impl_->faces; }
const std::vector<FractureInfo>& Structure::fractures() const { return impl_->fractures; }
void Structure::setMaterial(std::string material) {
    impl_->material = std::move(material);
    for (const Member& m : impl_->members) {
        if (m.body != kWorld) impl_->world.setBodyMaterial(m.body, impl_->material);
    }
    for (const Piece& p : impl_->pieces) {
        if (p.alive && p.body != kWorld) impl_->world.setBodyMaterial(p.body, impl_->material);
    }
}
const std::string& Structure::material() const { return impl_->material; }

void Structure::pieces(std::vector<PieceInfo>& out) const {
    out.clear();
    for (const Piece& p : impl_->pieces) {
        if (!p.alive) continue;
        PieceInfo i;
        i.body = p.body;
        i.cells = static_cast<int>(p.cells.size());
        i.mass = p.mass;
        i.away = impl_->away(p);
        out.push_back(i);
    }
}

void Structure::dents(std::vector<DentInfo>& out) const {
    out.clear();
    for (const Dent& d : impl_->dents) {
        DentInfo i;
        to(i.point, d.point);
        to(i.dir, d.dir);
        i.reach = d.reach;
        i.depth = d.depth;
        out.push_back(i);
    }
}

const std::vector<std::uint32_t>& Structure::pieceCells(std::uint32_t body) const {
    const std::int32_t pi = impl_->pieceOf(body);
    return pi < 0 ? impl_->none : impl_->pieces[static_cast<std::size_t>(pi)].cells;
}

void Structure::drop(std::uint32_t body) {
    const std::int32_t pi = impl_->pieceOf(body);
    if (pi >= 0) impl_->retire(static_cast<std::uint32_t>(pi), true);
}

std::int32_t Structure::Impl::cellNear(V3 p, float r) {
    std::uint32_t nearest = kWorld;
    float best = kInf;
    const V3 e{r, r, r};
    eachGrid(p - e, p + e, [&](std::vector<std::uint32_t>& slot) {
        for (std::uint32_t mi : slot) {
            const Member& m = members[mi];
            for (int i = 0; i < m.cells; i++) {
                const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
                if (cells[c].piece != kStanding) continue;
                const V3 d = at(c) - p;
                const float d2 = dot(d, d);
                if (d2 < best) {
                    best = d2;
                    nearest = c;
                }
            }
        }
    }, false);
    const float reach = r + chunk;
    return nearest != kWorld && best <= reach * reach ? static_cast<std::int32_t>(nearest) : -1;
}

std::int32_t Structure::press(const float point[3], const float force[3], float dt) {
    Impl& s = *impl_;
    const float down = -dot(from(force), s.up);
    if (!(down > 0) || !(dt > 0)) return -1;
    const std::int32_t c = s.cellNear(from(point), s.chunk);
    if (c < 0) return -1;
    s.cells[static_cast<std::size_t>(c)].pressed += down * dt;
    s.unsettled = true;
    return c;
}

float Structure::strike(const float point[3], const float velocity[3], float mass, float size, float widest) {
    Impl& s = *impl_;
    const V3 p = from(point), v = from(velocity);
    const float speed = length(v);
    if (!(speed >= kMeetSpeed) || !(mass > 0)) return 0.0f;
    const std::int32_t ci = s.cellNear(p, s.chunk);
    if (ci < 0) return 0.0f;
    const Cell& cell = s.cells[static_cast<std::size_t>(ci)];
    if (cell.anchored) return 0.0f;  // the ground's own
    // Too little to dent it: met as a wall, as a body's blow is (meet).
    float holds = 0;
    for (std::uint32_t k = 0; k < cell.adjN; k++) {
        const Joint& e = s.joints[s.adj[cell.adj0 + k]];
        if (e.held) holds += e.sigma * e.area;
    }
    const float energy = 0.5f * mass * speed * speed;
    if (energy < holds * kDentLeast) return 0.0f;
    // (A blow held to a breadth may be as narrow as a cell: what tears is the cell it meets.)
    const float reach = std::clamp(0.75f * std::max(0.0f, size) + s.chunk, widest > 0 ? s.chunk : 2.0f * s.chunk, kDentWide);
    const int before = s.jointsHeld;
    float depth = 0;
    // (widest is a breadth across, the dent's reach a radius.)
    const float wide = std::min(widest > 0 ? std::clamp(0.5f * widest, reach, kDentWide) : kDentWide,
                                dentWidestAt(reach, speed));
    const V3 dir = v * (1.0f / speed);
    const float used = s.dent(p, dir, reach, energy, depth, wide);
    if (s.jointsHeld != before || used > 0) {
        // What tore goes on with what the dent did not spend, as a body's blow would carry
        // it: what came loose of the dent's cells (s.near, its last gathering) at the speed
        // that is left, no faster than the blow.
        Impl::Sent sent;
        for (const auto& [d, c] : s.near) sent.cells.push_back(c);
        sent.dir = dir;
        sent.energy = std::max(0.0f, energy - used);
        sent.speed = speed;
        s.release(&sent);
        s.unsettled = true;
        s.flushFractures(false);
    }
    return depth;
}

RayHit Structure::raycast(const float origin[3], const float dir[3], float maxDistance) const {
    const Impl& s = *impl_;
    RayHit out;
    const float len = length(from(dir));
    if (!(len > 1e-9f) || !(maxDistance > 0.0f)) return out;
    const V3 o = from(origin), d = from(dir) * (1.0f / len);
    float best = maxDistance;
    // A ray against a box in a member's frame: the distance in, and the face it enters by.
    const auto box = [](V3 lo, V3 ld, V3 c, const float* h, float& t, int& face) {
        float t0 = 0.0f, t1 = kInf;
        face = -1;
        for (int k = 0; k < 3; k++) {
            const float p = axisOf(lo, k) - axisOf(c, k), v = axisOf(ld, k);
            if (std::fabs(v) < 1e-9f) {
                if (std::fabs(p) > h[k]) return false;
                continue;
            }
            float a = (-h[k] - p) / v, b = (h[k] - p) / v;
            if (a > b) std::swap(a, b);
            if (a > t0) {
                t0 = a;
                face = k;
            }
            t1 = std::min(t1, b);
            if (t0 > t1) return false;
        }
        t = t0;
        return true;
    };
    std::vector<LocalBox> boxes;
    const auto member = [&](const Member& m) {
        if (m.standing < 1) return;
        // (Its box in the world first: most a ray passes near it misses.)
        float a0 = 0.0f, a1 = best;
        for (int k = 0; k < 3; k++) {
            const float p = axisOf(o, k), v = axisOf(d, k), mn = axisOf(m.min, k), mx = axisOf(m.max, k);
            if (std::fabs(v) < 1e-9f) {
                if (p < mn || p > mx) return;
                continue;
            }
            float ta = (mn - p) / v, tb = (mx - p) / v;
            if (ta > tb) std::swap(ta, tb);
            a0 = std::max(a0, ta);
            a1 = std::min(a1, tb);
            if (a0 > a1) return;
        }
        const Q in = conj(m.q);
        const V3 lo = rot(in, o - m.c), ld = rot(in, d);
        float t;
        int face;
        if (!box(lo, ld, V3{}, m.h, t, face) || t >= best) return;
        const auto take = [&](std::uint32_t cell, float at, int f) {
            best = at;
            out.hit = true;
            out.body = cell;
            out.distance = at;
            to(out.point, o + d * at);
            V3 n{0, 0, 0};
            if (f >= 0) {
                n = s.axis(m, f);
                if (dot(n, d) > 0) n = n * -1.0f;
            } else {
                n = d * -1.0f;
            }
            to(out.normal, n);
        };
        for (int i = 0; i < m.cells; i++) {
            const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
            if (s.cells[c].piece != kStanding) continue;
            float tc;
            int fc;
            if (m.openings.empty()) {
                if (box(lo, ld, rot(in, s.at(c) - m.c), s.cells[c].h, tc, fc) && tc < best) take(c, tc, fc);
                continue;
            }
            s.solid(c, boxes);
            for (const LocalBox& b : boxes) {
                if (box(lo, ld, b.c, b.h, tc, fc) && tc < best) take(c, tc, fc);
            }
        }
    };

    // The members along it, through the grid they are listed in: the ray's span in the
    // structure's box walked cell by cell, nearest first, until a cell begins past the nearest
    // hit (a hit's point lies in a cell the walk has passed, and its member is listed there).
    // A member in several cells is tested in each: the same hit, found again.
    float tin = 0.0f, tout = best;
    for (int k = 0; k < 3; k++) {
        const float p = axisOf(o, k), v = axisOf(d, k), mn = axisOf(s.lo, k), mx = axisOf(s.hi, k);
        if (std::fabs(v) < 1e-9f) {
            if (p < mn || p > mx) return out;
            continue;
        }
        float ta = (mn - p) / v, tb = (mx - p) / v;
        if (ta > tb) std::swap(ta, tb);
        tin = std::max(tin, ta);
        tout = std::min(tout, tb);
        if (tin > tout) return out;
    }
    const float G = kGridCell;
    const V3 start = o + d * tin;
    int at[3], step[3];
    float next[3], delta[3];
    for (int k = 0; k < 3; k++) {
        const float p = axisOf(start, k), v = axisOf(d, k);
        at[k] = static_cast<int>(std::floor(p / G));
        if (v > 1e-9f) { step[k] = 1; next[k] = tin + ((at[k] + 1) * G - p) / v; delta[k] = G / v; }
        else if (v < -1e-9f) { step[k] = -1; next[k] = tin + (at[k] * G - p) / v; delta[k] = -G / v; }
        else { step[k] = 0; next[k] = kInf; delta[k] = kInf; }
    }
    float enter = tin;
    for (int n = 0; n < 4096 && enter <= std::min(best, tout); n++) {
        const auto it = s.grid.find(gridKey(at[0], at[1], at[2]));
        if (it != s.grid.end()) {
            for (std::uint32_t mi : it->second) member(s.members[mi]);
        }
        const int k = next[0] < next[1] ? (next[0] < next[2] ? 0 : 2) : (next[1] < next[2] ? 1 : 2);
        enter = next[k];
        next[k] += delta[k];
        at[k] += step[k];
    }
    return out;
}

bool Structure::open(std::uint32_t member, const float center[3], const float half[3]) {
    Impl& s = *impl_;
    if (member >= s.members.size()) return false;
    Member& m = s.members[member];
    LocalBox b;
    b.c = from(center);
    for (int k = 0; k < 3; k++) {
        b.h[k] = std::max(0.0f, half[k]);
        // (Only what it cuts of the member: past its faces it cuts nothing more.)
        const float lo = std::max(axisOf(b.c, k) - b.h[k], -m.h[k]), hi = std::min(axisOf(b.c, k) + b.h[k], m.h[k]);
        if (!(hi - lo > 1e-3f)) return false;
    }
    m.openings.push_back(b);
    s.openings.push_back({member, b});
    if (m.body != kWorld) m.stale = true;
    return true;
}

void Structure::openings(std::vector<OpeningInfo>& out) const {
    out.clear();
    for (const auto& [mi, b] : impl_->openings) {
        OpeningInfo o;
        o.member = mi;
        to(o.center, b.c);
        for (int k = 0; k < 3; k++) o.half[k] = b.h[k];
        out.push_back(o);
    }
}

bool Structure::cell(std::uint32_t c, float built[3], float bent[3]) const {
    const Impl& s = *impl_;
    if (c >= s.cells.size()) return false;
    to(built, s.cells[c].p);
    to(bent, s.cells[c].u);
    return true;
}

StructureCounts Structure::counts() const {
    StructureCounts c;
    c.cells = static_cast<int>(impl_->cells.size());
    c.standing = impl_->standing;
    c.pieces = impl_->pieceCount;
    c.held = static_cast<int>(impl_->held.size());
    c.joints = impl_->jointsHeld;
    // (Counted again only when what bends them may have: a cell gone from standing, a dent
    // taken, or cells sinking; asked every step, the count is otherwise the last one.)
    Impl& s = *impl_;
    const std::int64_t key = (static_cast<std::int64_t>(s.standing) << 32) ^ (static_cast<std::int64_t>(s.dentEdits) << 1) ^
                             (s.sinking.empty() ? 0 : (static_cast<std::int64_t>(s.tick) << 40));
    if (key != s.bentKey) {
        s.bentCells = 0;
        for (const Cell& cell : s.cells) {
            if (cell.piece == kStanding && dot(cell.u, cell.u) > 1e-6f) s.bentCells++;
        }
        s.bentKey = key;
    }
    c.bent = s.bentCells;
    c.deepest = impl_->deepest;
    c.dented = impl_->dented;
    c.sunk = impl_->sunk;
    for (const std::uint32_t ji : impl_->yielding) {
        if (impl_->joints[ji].held && impl_->joints[ji].rate > 0) c.yielding++;
    }
    c.dents = static_cast<int>(impl_->dents.size());
    c.dentEdits = impl_->dentEdits;
    c.solveMs = impl_->solveMs;
    return c;
}

void Structure::near(float dt, const std::vector<Awake>& awake) {
    Impl& s = *impl_;
    s.tick++;
    s.toHold.clear();
    float sMin[3], sMax[3];
    if (standingBounds(sMin, sMax)) {
        const float twoDt = 2.0f * dt;
        for (const Awake& a : awake) {
            const float tx = a.velocity[0] * twoDt;
            const float ty = a.velocity[1] * twoDt;
            const float tz = a.velocity[2] * twoDt;
            const float mnX = a.min[0] + std::min(tx, 0.0f) - 0.5f;
            const float mxX = a.max[0] + std::max(tx, 0.0f) + 0.5f;
            if (mxX < sMin[0] || mnX > sMax[0]) continue;
            const float mnZ = a.min[2] + std::min(tz, 0.0f) - 0.5f;
            const float mxZ = a.max[2] + std::max(tz, 0.0f) + 0.5f;
            if (mxZ < sMin[2] || mnZ > sMax[2]) continue;
            const float mnY = a.min[1] + std::min(ty, 0.0f) - 0.5f;
            const float mxY = a.max[1] + std::max(ty, 0.0f) + 0.5f;
            if (mxY < sMin[1] || mnY > sMax[1]) continue;
            if (s.memberOf(a.body) >= 0) continue;
            // (Its members near are only marked here: their bodies are made in before().)
            s.eachMember(V3{mnX, mnY, mnZ}, V3{mxX, mxY, mxZ}, [&](std::uint32_t mi) {
                Member& m = s.members[mi];
                if (m.body == kWorld && m.until <= s.tick) s.toHold.push_back(mi);
                m.until = s.tick + kHold;
            });
        }
    }
}

void Structure::before() {
    Impl& s = *impl_;
    for (const std::uint32_t mi : s.toHold) {
        if (s.members[mi].body != kWorld) continue;
        s.hold(mi);
        if (s.members[mi].body != kWorld) s.held.push_back(mi);
    }
    s.toHold.clear();
    for (std::size_t i = 0; i < s.held.size();) {
        Member& m = s.members[s.held[i]];
        if (m.stale || (m.bentStale && s.tick - m.heldAt >= kRebuildEvery)) {
            s.unhold(m);
            if (m.standing > 0) s.hold(s.held[i]);
        } else if (m.until < s.tick && s.world.touching(m.body) == 0) {
            s.unhold(m);
        }
        if (m.body == kWorld) {
            s.held[i] = s.held.back();
            s.held.pop_back();
        } else {
            i++;
        }
    }
}

void Structure::holdBox(const float min[3], const float max[3]) { impl_->holdAbout(from(min), from(max)); }

std::uint32_t Structure::layers() const { return impl_->layers; }

bool Structure::standingBounds(float min[3], float max[3]) const noexcept {
    const Impl& s = *impl_;
    if (s.standing <= 0 || s.lo.x > s.hi.x) return false;
    const float pad = s.deepest + 0.1f;
    min[0] = s.lo.x - pad; min[1] = s.lo.y - pad; min[2] = s.lo.z - pad;
    max[0] = s.hi.x + pad; max[1] = s.hi.y + pad; max[2] = s.hi.z + pad;
    return true;
}

std::shared_ptr<const snap_detail::StructureSnap> Structure::snapshot() const {
    const Impl& s = *impl_;
    const std::int64_t key =
        (static_cast<std::int64_t>(s.standing) << 36) ^
        (static_cast<std::int64_t>(s.dentEdits) << 18) ^
        (static_cast<std::int64_t>(s.openings.size()) << 2) ^
        ((!s.sinking.empty() || !s.bentNow.empty()) ? (static_cast<std::int64_t>(s.tick) << 48) : 0);
    if (s.cachedSnap && s.cachedSnapKey == key) return s.cachedSnap;

    auto snap = std::make_shared<snap_detail::StructureSnap>();
    snap->structureIndex = s.index;
    snap->layers = s.layers;
    if (!standingBounds(snap->lo, snap->hi)) {
        s.cachedSnap = snap;
        s.cachedSnapKey = key;
        return snap;
    }
    snap->members.reserve(s.members.size());
    snap->boxes.reserve(static_cast<std::size_t>(std::max(0, s.standing)));
    std::vector<LocalBox> carved;
    for (const Member& m : s.members) {
        if (m.standing < 1) continue;
        snap_detail::StructureSnap::Member ms;
        to(ms.c, m.c);
        ms.q[0] = m.q.x; ms.q[1] = m.q.y; ms.q[2] = m.q.z; ms.q[3] = m.q.w;
        ms.h[0] = m.h[0]; ms.h[1] = m.h[1]; ms.h[2] = m.h[2];
        const float pad = m.bent ? s.deepest + 0.1f : 0.05f;
        ms.min[0] = m.min.x - pad; ms.min[1] = m.min.y - pad; ms.min[2] = m.min.z - pad;
        ms.max[0] = m.max.x + pad; ms.max[1] = m.max.y + pad; ms.max[2] = m.max.z + pad;
        ms.box0 = static_cast<std::uint32_t>(snap->boxes.size());
        const Q in = conj(m.q);
        for (int i = 0; i < m.cells; ++i) {
            const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
            if (s.cells[c].piece != kStanding) continue;
            if (m.openings.empty()) {
                snap_detail::StructureSnap::CellBox cb;
                cb.cell = c;
                const V3 lc = rot(in, s.at(c) - m.c);
                to(cb.c, lc);
                cb.h[0] = s.cells[c].h[0]; cb.h[1] = s.cells[c].h[1]; cb.h[2] = s.cells[c].h[2];
                snap->boxes.push_back(cb);
            } else {
                s.solid(c, carved);
                for (const LocalBox& b : carved) {
                    snap_detail::StructureSnap::CellBox cb;
                    cb.cell = c;
                    to(cb.c, b.c);
                    cb.h[0] = b.h[0]; cb.h[1] = b.h[1]; cb.h[2] = b.h[2];
                    snap->boxes.push_back(cb);
                }
            }
        }
        ms.boxN = static_cast<std::uint32_t>(snap->boxes.size()) - ms.box0;
        if (ms.boxN > 0) snap->members.push_back(ms);
    }
    s.cachedSnap = snap;
    s.cachedSnapKey = key;
    return snap;
}

bool Structure::meet(std::uint32_t mine, std::uint32_t other, const float point[3], const float normal[3]) {
    Impl& s = *impl_;
    const std::int32_t mi = s.memberOf(mine);
    if (mi < 0 || s.memberOf(other) >= 0) return true;
    // Following its dent in to its bottom: met as a wall, and stopped there.
    for (const auto& h : s.halting) {
        if (h.first == other) return true;
    }
    float v[3];
    s.world.velocityAt(other, point, v);
    const float closing = std::fabs(dot(from(v), from(normal)));
    if (closing < kMeetSpeed) return true;
    const float mass = s.world.mass(other);
    const float energy = mass > 0 ? 0.5f * mass * closing * closing : kInf;
    const Member& m = s.members[static_cast<std::size_t>(mi)];
    const V3 at = from(point);
    std::uint32_t nearest = kWorld;
    float best = kInf;
    for (int i = 0; i < m.cells; i++) {
        const std::uint32_t c = m.cell0 + static_cast<std::uint32_t>(i);
        if (s.cells[c].piece != kStanding) continue;
        const V3 diff = s.at(c) - at;
        const float d2 = dot(diff, diff);
        if (d2 < best) {
            best = d2;
            nearest = c;
        }
    }
    if (nearest == kWorld) return false;
    if (s.cells[nearest].anchored) return true;  // the ground's own
    // Too little to dent it (less than kDentLeast against the joints of the cell it meets):
    // it is met as a wall.
    float holds = 0;
    const Cell& cell = s.cells[nearest];
    for (std::uint32_t k = 0; k < cell.adjN; k++) {
        const Joint& e = s.joints[s.adj[cell.adj0 + k]];
        if (e.held) holds += e.sigma * e.area;
    }
    if (energy < holds * kDentLeast) return true;
    std::lock_guard<std::mutex> lock(s.meetMutex);
    Blow b;
    b.member = static_cast<std::uint32_t>(mi);
    b.body = mine;
    b.other = other;
    b.point = at;
    // Into the wall: along the normal, the way it closes (the normal may face either way).
    V3 n = from(normal);
    if (dot(n, from(v)) < 0) n = n * -1.0f;
    b.velocity = n * closing;
    b.energy = energy;
    s.blows.push_back(b);
    return true;
}

void Structure::after(float dt) {
    Impl& s = *impl_;
    s.gone.clear();
    s.fractures.clear();
    s.stepFracArea = 0.0f;
    s.stepFracEnergy = 0.0f;
    s.stepFracPos = {};
    s.stepFracCount = 0;
    s.strikes(dt);
    s.flushFractures(false);
    s.landings();
    s.flushFractures(false);
    s.flow(dt);
    s.flushFractures(false);
    s.pressedOver += dt;
    if (s.pressedOver >= kSettle) {
        s.squeeze(s.pressedOver);
        s.flushFractures(!s.gone.empty());
        if (s.unsettled) {
            s.toWeigh = true;
        } else {
            for (Cell& c : s.cells) c.pressed = 0;
        }
        if (s.maxPieces > 0 && s.pieceCount > s.maxPieces) {
            struct Cand { int cells; float speed2; std::uint32_t pi; };
            std::vector<Cand> cands;
            for (std::uint32_t pi = 0; pi < s.pieces.size(); pi++) {
                const Piece& p = s.pieces[pi];
                if (!p.alive || p.cells.size() > 8) continue;
                // Only what has come away from where it stood: a piece cracked
                // loose and still in its place is the structure's face, and
                // taking it would open a hole there.
                if (s.away(p) < 1.0f) continue;
                float s2 = -1.0f;
                if (s.world.isAwake(p.body)) {
                    float lin[3], ang[3];
                    s.world.velocity(p.body, lin, ang);
                    s2 = dot(from(lin), from(lin));
                    if (!std::isfinite(s2)) s2 = 0.0f;
                }
                cands.push_back({static_cast<int>(p.cells.size()), s2, pi});
            }
            std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
                return a.cells != b.cells ? a.cells < b.cells : a.speed2 < b.speed2;
            });
            int dropN = s.pieceCount - s.maxPieces;
            for (const Cand& cnd : cands) {
                if (dropN-- <= 0) break;
                for (std::uint32_t c : s.pieces[cnd.pi].cells) s.gone.push_back(c);
                s.retire(cnd.pi, true);
            }
        }
        s.pressedOver = 0;
    }
    s.report();
}

void Structure::pressNow(float dt) { impl_->pressing(dt); }

bool Structure::weighDue() const { return impl_->toWeigh; }

void Structure::weighNow() {
    Impl& s = *impl_;
    if (!s.toWeigh) return;
    s.toWeigh = false;
    s.unsettled = s.weigh(false);
}

void Structure::clear() {
    Impl& s = *impl_;
    for (std::uint32_t pi = 0; pi < s.pieces.size(); pi++) s.retire(pi, true);
    for (std::uint32_t mi : s.held) s.unhold(s.members[mi]);
    s.held.clear();
}

}  // namespace bro::dynamics
