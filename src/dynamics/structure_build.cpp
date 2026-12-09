#include "structure_internal.h"

namespace bro::dynamics {

using namespace structure_detail;

StructurePlan::StructurePlan(const StructureDesc& d, const float gravity[3])
    : chunk(d.chunk > 0.05f ? d.chunk : 0.05f), safety(d.safety > 1.0f ? d.safety : 1.0f), friction(d.friction),
      restitution(d.restitution), maxPieces(d.maxPieces > 0 ? d.maxPieces : 0), layers(d.layers), mask(d.mask),
      material(d.material) {
    setGravity(gravity);
    build(d);
}

void StructurePlan::setGravity(const float gravity[3]) {
    g = length(from(gravity));
    up = g > 1e-6f ? from(gravity) * (-1.0f / g) : V3{0, 1, 0};
    waysHeld = -1;
}

std::shared_ptr<const StructurePlan> planStructure(const StructureDesc& d, const float gravity[3]) {
    return std::make_shared<const StructurePlan>(d, gravity);
}

const std::vector<CellInfo>& planCells(const StructurePlan& plan) { return plan.info; }

// Adopted into the world: what it carried as built is weighed again under the world's own
// gravity if the plan was made under another (the cells and joints are the same: only which
// way is down, and so which joints are upright and what they carry, differ).
Structure::Impl::Impl(World& w, std::uint32_t i, const StructurePlan& plan) : StructurePlan(plan), world(w), index(i) {
    float gv[3];
    world.gravity(gv);
    const V3 had = up * g;
    if (std::fabs(had.x + gv[0]) + std::fabs(had.y + gv[1]) + std::fabs(had.z + gv[2]) > 1e-4f) {
        setGravity(gv);
        for (Joint& e : joints) {
            const V3 dd = cells[e.b].p - cells[e.a].p;
            const float rise = dot(dd, up);
            e.aside = length(dd - up * rise);
            e.upright = std::fabs(rise) >= e.aside;
            e.aUnder = rise > 0.0f;
            e.weight = std::max(kUpright * std::fabs(rise) + e.aside, 1.0e-4f);
        }
        weigh(true);
    }
    mark.assign(cells.size(), 0);
    flooded = false;
    release();
}

// A joint between cells i and j across axis k of i's member, whose faces overlap by ou along
// axis k + 1 and ov along k + 2.
void StructurePlan::join(std::uint32_t i, std::uint32_t j, int k, float ou, float ov, const MemberDesc& da,
                           const MemberDesc& db) {
    ou = std::max(ou, kTouch);
    ov = std::max(ov, kTouch);
    Joint e;
    e.a = i;
    e.b = j;
    e.area = ou * ov;
    const Member& mi = members[cells[i].member];
    e.n = axis(mi, k);
    e.a1 = axis(mi, (k + 1) % 3);
    e.a2 = axis(mi, (k + 2) % 3);
    e.e1 = ou;
    e.e2 = ov;
    e.apart = length(cells[j].p - cells[i].p);
    e.sigma = std::min(da.sigma, db.sigma);
    e.crush = std::min(da.crush, db.crush);
    e.give = std::max(std::min(da.give, db.give), 1e-4f);
    e.energy = e.sigma * e.area * e.give;
    const V3 d = cells[j].p - cells[i].p;
    const float rise = dot(d, up);
    e.aside = length(d - up * rise);
    e.upright = std::fabs(rise) >= e.aside;
    e.aUnder = rise > 0.0f;
    e.weight = std::max(kUpright * std::fabs(rise) + e.aside, 1.0e-4f);
    joints.push_back(e);
}

void StructurePlan::build(const StructureDesc& d) {
    members.resize(d.members.size());
    for (std::size_t mi = 0; mi < d.members.size(); mi++) {
        const MemberDesc& md = d.members[mi];
        const Pose frame = md.frame < d.frames.size() ? d.frames[md.frame] : Pose{};
        Member& m = members[mi];
        m.q = fromQ(frame.q);
        m.c = from(frame.p) + rot(m.q, from(md.c));
        m.mass = md.mass;
        int n[3];
        float ch[3];
        for (int k = 0; k < 3; k++) {
            m.h[k] = std::max(md.h[k], 0.005f);
            n[k] = std::clamp(static_cast<int>(std::floor(2.0f * m.h[k] / chunk + 0.5f)), 1, 64);
            ch[k] = m.h[k] / static_cast<float>(n[k]);
        }
        m.cell0 = static_cast<std::uint32_t>(cells.size());
        m.cells = n[0] * n[1] * n[2];
        m.standing = m.cells;
        const auto at = [&](int x, int y, int z) {
            return m.cell0 + static_cast<std::uint32_t>((x * n[1] + y) * n[2] + z);
        };
        for (int x = 0; x < n[0]; x++) {
            for (int y = 0; y < n[1]; y++) {
                for (int z = 0; z < n[2]; z++) {
                    Cell c;
                    const V3 local{-m.h[0] + ch[0] * static_cast<float>(2 * x + 1), -m.h[1] + ch[1] * static_cast<float>(2 * y + 1),
                                   -m.h[2] + ch[2] * static_cast<float>(2 * z + 1)};
                    c.p = m.c + rot(m.q, local);
                    for (int k = 0; k < 3; k++) c.h[k] = ch[k];
                    c.member = static_cast<std::uint32_t>(mi);
                    c.mass = md.mass / static_cast<float>(m.cells);
                    c.anchored = md.anchored;
                    c.crush = md.crush;
                    cells.push_back(c);
                }
            }
        }
        for (int x = 0; x < n[0]; x++) {
            for (int y = 0; y < n[1]; y++) {
                for (int z = 0; z < n[2]; z++) {
                    if (x + 1 < n[0]) join(at(x, y, z), at(x + 1, y, z), 0, 2 * ch[1], 2 * ch[2], md, md);
                    if (y + 1 < n[1]) join(at(x, y, z), at(x, y + 1, z), 1, 2 * ch[2], 2 * ch[0], md, md);
                    if (z + 1 < n[2]) join(at(x, y, z), at(x, y, z + 1), 2, 2 * ch[0], 2 * ch[1], md, md);
                }
            }
        }
        // The box about it in the world.
        V3 e{0, 0, 0};
        for (int k = 0; k < 3; k++) {
            const V3 a = axis(m, k);
            e = e + V3{std::fabs(a.x), std::fabs(a.y), std::fabs(a.z)} * m.h[k];
        }
        m.min = m.c - e;
        m.max = m.c + e;
        lo = {std::min(lo.x, m.min.x), std::min(lo.y, m.min.y), std::min(lo.z, m.min.z)};
        hi = {std::max(hi.x, m.max.x), std::max(hi.y, m.max.y), std::max(hi.z, m.max.z)};
        eachGrid(m.min, m.max, [&](std::vector<std::uint32_t>& slot) { slot.push_back(static_cast<std::uint32_t>(mi)); }, true);
    }

    for (const TieDesc& t : d.ties) {
        if (t.a >= members.size() || t.b >= members.size() || t.a == t.b) continue;
        tie(t.a, t.b, d.members[t.a], d.members[t.b]);
    }

    // The joints on each cell.
    for (const Joint& e : joints) {
        cells[e.a].adjN++;
        cells[e.b].adjN++;
    }
    std::uint32_t at = 0;
    for (Cell& c : cells) {
        c.adj0 = at;
        at += c.adjN;
        c.adjN = 0;
    }
    adj.resize(at);
    for (std::size_t j = 0; j < joints.size(); j++) {
        for (std::uint32_t c : {joints[j].a, joints[j].b}) adj[cells[c].adj0 + cells[c].adjN++] = static_cast<std::uint32_t>(j);
    }

    standing = static_cast<int>(cells.size());
    jointsHeld = static_cast<int>(joints.size());
    info.resize(cells.size());
    for (std::size_t i = 0; i < cells.size(); i++) {
        const Cell& c = cells[i];
        const Member& m = members[c.member];
        CellInfo& o = info[i];
        o.member = c.member;
        to(o.pose.p, c.p);
        o.pose.q[0] = m.q.x;
        o.pose.q[1] = m.q.y;
        o.pose.q[2] = m.q.z;
        o.pose.q[3] = m.q.w;
        for (int k = 0; k < 3; k++) o.h[k] = c.h[k];
        o.mass = c.mass;
    }
    weigh(true);
}

// The cells of two members that touch, joined.
void StructurePlan::tie(std::uint32_t ma, std::uint32_t mb, const MemberDesc& da, const MemberDesc& db) {
    const Member& A = members[ma];
    const Member& B = members[mb];
    // B's axes as A sees them.
    float r[3][3];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) r[i][j] = std::fabs(dot(axis(A, i), axis(B, j)));
    }
    const Q toA = conj(A.q);
    bool any = false;
    float best = kInf;
    std::uint32_t bi = 0, bj = 0;
    float bo[3] = {0, 0, 0};
    for (int i = 0; i < A.cells; i++) {
        const Cell& ca = cells[A.cell0 + static_cast<std::uint32_t>(i)];
        for (int j = 0; j < B.cells; j++) {
            const Cell& cb = cells[B.cell0 + static_cast<std::uint32_t>(j)];
            const V3 d = rot(toA, cb.p - ca.p);
            float o[3];
            bool touch = true;
            for (int k = 0; k < 3; k++) {
                const float hb = r[k][0] * cb.h[0] + r[k][1] * cb.h[1] + r[k][2] * cb.h[2];
                o[k] = ca.h[k] + hb - std::fabs(axisOf(d, k));
                touch = touch && o[k] >= -kTouch;
            }
            const float gap = length(d);
            if (gap < best) {
                best = gap;
                bi = A.cell0 + static_cast<std::uint32_t>(i);
                bj = B.cell0 + static_cast<std::uint32_t>(j);
                for (int k = 0; k < 3; k++) bo[k] = o[k];
            }
            if (!touch) continue;
            int k = 0;
            if (o[1] < o[k]) k = 1;
            if (o[2] < o[k]) k = 2;
            join(A.cell0 + static_cast<std::uint32_t>(i), B.cell0 + static_cast<std::uint32_t>(j), k, o[(k + 1) % 3],
                 o[(k + 2) % 3], da, db);
            any = true;
        }
    }
    // Tied but apart (a column stopped under a floor and on again above it): the nearest
    // two cells hold them together, across the gap, by as much of their faces as face each
    // other (as the column does, going on through the floor).
    if (!any && A.cells > 0 && B.cells > 0) {
        int k = 0;
        if (bo[1] < bo[k]) k = 1;
        if (bo[2] < bo[k]) k = 2;
        join(bi, bj, k, bo[(k + 1) % 3], bo[(k + 2) % 3], da, db);
    }
}

void Structure::Impl::unhold(Member& m) {
    if (m.body == kWorld) return;
    note(bodyMember, m.body, -1);
    world.removeBody(m.body);
    m.body = kWorld;
}

// A member's fixed body: its box while it is whole and straight, else the cells of it that
// stand, where they are bent to.
void Structure::Impl::solid(std::uint32_t ci, std::vector<LocalBox>& out) const {
    const Cell& cell = cells[ci];
    const Member& m = members[cell.member];
    const Q in = conj(m.q);
    out.clear();
    LocalBox whole;
    whole.c = rot(in, cell.p - m.c);  // as built: the openings are cut in the member as built
    for (int k = 0; k < 3; k++) whole.h[k] = cell.h[k];
    out.push_back(whole);
    // Each opening it meets takes it apart into the slabs about the opening, on each axis in
    // turn, and what is left inside the opening goes.
    std::vector<LocalBox> next;
    for (const LocalBox& cut : m.openings) {
        next.clear();
        for (const LocalBox& b : out) {
            float lo[3], hi[3], clo[3], chi[3];
            bool meets = true;
            for (int k = 0; k < 3; k++) {
                lo[k] = axisOf(b.c, k) - b.h[k];
                hi[k] = axisOf(b.c, k) + b.h[k];
                clo[k] = axisOf(cut.c, k) - cut.h[k];
                chi[k] = axisOf(cut.c, k) + cut.h[k];
                meets = meets && clo[k] < hi[k] - 1e-4f && chi[k] > lo[k] + 1e-4f;
            }
            if (!meets) {
                next.push_back(b);
                continue;
            }
            const auto slab = [&](int k, float a, float z) {
                if (!(z - a > 1e-3f)) return;
                LocalBox s;
                float c[3];
                for (int j = 0; j < 3; j++) {
                    c[j] = 0.5f * (lo[j] + hi[j]);
                    s.h[j] = 0.5f * (hi[j] - lo[j]);
                }
                c[k] = 0.5f * (a + z);
                s.h[k] = 0.5f * (z - a);
                s.c = V3{c[0], c[1], c[2]};
                next.push_back(s);
            };
            for (int k = 0; k < 3; k++) {
                slab(k, lo[k], std::max(lo[k], clo[k]));
                slab(k, std::min(hi[k], chi[k]), hi[k]);
                lo[k] = std::max(lo[k], clo[k]);
                hi[k] = std::min(hi[k], chi[k]);
            }
        }
        out.swap(next);
    }
    const V3 bend = rot(in, cell.u);
    for (LocalBox& b : out) b.c = b.c + bend;
}

void Structure::Impl::hold(std::uint32_t mi) {
    Member& m = members[mi];
    for (int i = 0; i < m.cells; i++) cells[m.cell0 + static_cast<std::uint32_t>(i)].uHeld = cells[m.cell0 + static_cast<std::uint32_t>(i)].u;
    std::vector<Part> parts;
    if (m.standing == m.cells && !m.bent && m.openings.empty()) {
        Part p;
        for (int k = 0; k < 3; k++) p.h[k] = m.h[k];
        parts.push_back(p);
    } else {
        std::vector<LocalBox> boxes;
        for (int i = 0; i < m.cells; i++) {
            const std::uint32_t ci = m.cell0 + static_cast<std::uint32_t>(i);
            if (cells[ci].piece != kStanding) continue;
            solid(ci, boxes);
            for (const LocalBox& b : boxes) {
                Part p;
                to(p.c, b.c);
                for (int k = 0; k < 3; k++) p.h[k] = b.h[k];
                parts.push_back(p);
            }
        }
    }
    m.stale = false;
    m.bentStale = false;
    m.heldAt = tick;
    if (parts.empty()) return;
    BodyDesc d = bodyDesc();
    to(d.pose.p, m.c);
    d.pose.q[0] = m.q.x;
    d.pose.q[1] = m.q.y;
    d.pose.q[2] = m.q.z;
    d.pose.q[3] = m.q.w;
    d.structure = index;
    m.body = world.addBoxes(d, parts.data(), static_cast<int>(parts.size()));
    note(bodyMember, m.body, static_cast<std::int32_t>(mi));
}

// Cells (ascending) as one loose body. With `old`, they were part of that body, which
// is where they are and how they move; else they are where they were built, at rest.
void Structure::Impl::loose(std::vector<std::uint32_t>&& list, const Pose* old, V3 oldOrigin, std::uint32_t oldBody, V3 push) {
    if (list.empty()) return;
    std::uint32_t pi;
    if (!freePieces.empty()) {
        pi = freePieces.back();
        freePieces.pop_back();
    } else {
        pi = static_cast<std::uint32_t>(pieces.size());
        pieces.emplace_back();
    }
    V3 sum{0, 0, 0};
    float mass = 0;
    for (std::uint32_t c : list) {
        sum = sum + at(c) * cells[c].mass;
        mass += cells[c].mass;
    }
    const V3 origin = mass > 0 ? sum * (1.0f / mass) : at(list[0]);
    std::vector<Part> parts;
    parts.reserve(list.size());
    for (std::size_t i = 0; i < list.size();) {
        const Cell& c = cells[list[i]];
        const Member& m = members[c.member];
        Part p;
        p.q[0] = m.q.x;
        p.q[1] = m.q.y;
        p.q[2] = m.q.z;
        p.q[3] = m.q.w;
        // A whole member, straight, is one box.
        const std::size_t n = static_cast<std::size_t>(m.cells);
        if (!m.bent && m.openings.empty() && n > 1 && list[i] == m.cell0 && i + n <= list.size() &&
            list[i + n - 1] == m.cell0 + n - 1) {
            to(p.c, m.c - origin);
            for (int k = 0; k < 3; k++) p.h[k] = m.h[k];
            p.mass = m.mass;
            i += n;
        } else if (!m.openings.empty()) {
            // Cut: the solid about its openings, its mass shared by volume.
            std::vector<LocalBox> boxes;
            solid(list[i], boxes);
            float vol = 0;
            for (const LocalBox& b : boxes) vol += b.h[0] * b.h[1] * b.h[2];
            for (const LocalBox& b : boxes) {
                Part q = p;
                to(q.c, m.c + rot(m.q, b.c) - origin);
                for (int k = 0; k < 3; k++) q.h[k] = b.h[k];
                q.mass = vol > 0 ? c.mass * (b.h[0] * b.h[1] * b.h[2]) / vol : 0.0f;
                parts.push_back(q);
            }
            i++;
            continue;
        } else {
            to(p.c, at(list[i]) - origin);
            for (int k = 0; k < 3; k++) p.h[k] = c.h[k];
            p.mass = c.mass;
            i++;
        }
        parts.push_back(p);
    }
    if (maxPieces > 0 && parts.size() > 48) {
        parts.clear();
        for (std::size_t i = 0; i < list.size();) {
            const std::uint32_t mi = cells[list[i]].member;
            const Member& m = members[mi];
            std::size_t j = i + 1;
            while (j < list.size() && cells[list[j]].member == mi) j++;
            Part p;
            p.q[0] = m.q.x; p.q[1] = m.q.y; p.q[2] = m.q.z; p.q[3] = m.q.w;
            if (j - i == 1) {
                const Cell& c = cells[list[i]];
                to(p.c, at(list[i]) - origin);
                for (int k = 0; k < 3; k++) p.h[k] = c.h[k];
                p.mass = c.mass;
            } else if (static_cast<int>(j - i) == m.cells && !m.bent) {
                to(p.c, m.c - origin);
                for (int k = 0; k < 3; k++) p.h[k] = m.h[k];
                p.mass = m.mass;
            } else {
                const Q toM = conj(m.q);
                V3 mn{kInf, kInf, kInf}, mx{-kInf, -kInf, -kInf};
                float subMass = 0;
                for (std::size_t k = i; k < j; k++) {
                    const Cell& c = cells[list[k]];
                    const V3 lp = rot(toM, at(list[k]) - m.c);
                    mn = {std::min(mn.x, lp.x - c.h[0]), std::min(mn.y, lp.y - c.h[1]), std::min(mn.z, lp.z - c.h[2])};
                    mx = {std::max(mx.x, lp.x + c.h[0]), std::max(mx.y, lp.y + c.h[1]), std::max(mx.z, lp.z + c.h[2])};
                    subMass += c.mass;
                }
                to(p.c, m.c + rot(m.q, (mn + mx) * 0.5f) - origin);
                const V3 lh = (mx - mn) * 0.5f;
                p.h[0] = lh.x; p.h[1] = lh.y; p.h[2] = lh.z;
                p.mass = subMass;
            }
            parts.push_back(p);
            i = j;
        }
    }
    // Still more than 48 boxes (a block of a building come away whole, past the
    // budget): it collides as boxes over its space, in its first member's frame,
    // twice as wide each time until there are no more than 48. What is drawn is
    // its cells, as ever.
    if (maxPieces > 0 && parts.size() > 48) {
        const Member& m0 = members[cells[list[0]].member];
        const Q toF = conj(m0.q);
        struct Box { V3 mn{kInf, kInf, kInf}, mx{-kInf, -kInf, -kInf}; float mass = 0; };
        std::unordered_map<std::uint64_t, Box> boxes;
        for (float across = 8.0f; parts.size() > 48 && across <= 1024.0f; across *= 2.0f) {
            boxes.clear();
            for (std::uint32_t ci : list) {
                const Cell& c = cells[ci];
                const Member& m = members[c.member];
                // The cell's half extents along the frame's axes.
                V3 e{0, 0, 0};
                for (int k = 0; k < 3; k++) {
                    const V3 a = rot(toF, axis(m, k)) * c.h[k];
                    e = e + V3{std::fabs(a.x), std::fabs(a.y), std::fabs(a.z)};
                }
                const V3 lp = rot(toF, at(ci) - origin);
                const V3 r = lp * (1.0f / across);
                Box& b = boxes[gridKey(static_cast<int>(std::floor(r.x)), static_cast<int>(std::floor(r.y)), static_cast<int>(std::floor(r.z)))];
                b.mn = {std::min(b.mn.x, lp.x - e.x), std::min(b.mn.y, lp.y - e.y), std::min(b.mn.z, lp.z - e.z)};
                b.mx = {std::max(b.mx.x, lp.x + e.x), std::max(b.mx.y, lp.y + e.y), std::max(b.mx.z, lp.z + e.z)};
                b.mass += c.mass;
            }
            parts.clear();
            for (const auto& [key, b] : boxes) {
                Part p;
                p.q[0] = m0.q.x; p.q[1] = m0.q.y; p.q[2] = m0.q.z; p.q[3] = m0.q.w;
                to(p.c, rot(m0.q, (b.mn + b.mx) * 0.5f));
                const V3 h = (b.mx - b.mn) * 0.5f;
                p.h[0] = h.x; p.h[1] = h.y; p.h[2] = h.z;
                p.mass = b.mass;
                parts.push_back(p);
            }
        }
        // (In the order of their keys, so a body is made alike every run.)
        std::sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) {
            if (a.c[0] != b.c[0]) return a.c[0] < b.c[0];
            if (a.c[1] != b.c[1]) return a.c[1] < b.c[1];
            return a.c[2] < b.c[2];
        });
    }
    BodyDesc d = bodyDesc();
    if (maxPieces > 0) {
        if (list.size() == 1) {
            d.events = false;
            d.linearDamping = 0.25f;
            d.angularDamping = 0.45f;
            d.sleepThreshold = 0.35f;
        } else {
            d.linearDamping = 0.08f;
            d.angularDamping = 0.15f;
            d.sleepThreshold = 0.18f;
        }
    }
    if (old) {
        const Q q = fromQ(old->q);
        const V3 at = from(old->p) + rot(q, origin - oldOrigin);
        to(d.pose.p, at);
        for (int k = 0; k < 4; k++) d.pose.q[k] = old->q[k];
        float lin[3], ang[3], atp[3];
        to(atp, at);
        world.velocity(oldBody, lin, ang);
        world.velocityAt(oldBody, atp, d.velocity);
        for (int k = 0; k < 3; k++) d.angular[k] = ang[k];
    } else {
        to(d.pose.p, origin);
        to(d.velocity, push);
    }
    Piece& p = pieces[pi];
    p.body = world.addBoxes(d, parts.data(), static_cast<int>(parts.size()));
    p.origin = origin;
    p.mass = mass;
    p.fresh = true;
    p.alive = true;
    for (std::uint32_t c : list) cells[c].piece = static_cast<std::int32_t>(pi);
    p.cells = std::move(list);
    note(bodyPiece, p.body, static_cast<std::int32_t>(pi));
    pieceCount++;
}

void Structure::Impl::retire(std::uint32_t pi, bool gone) {
    Piece& p = pieces[pi];
    if (!p.alive) return;
    if (gone) {
        for (std::uint32_t c : p.cells) {
            part(c);
            cells[c].piece = kGone;
        }
    }
    note(bodyPiece, p.body, -1);
    world.removeBody(p.body);
    p.body = kWorld;
    p.cells.clear();
    p.alive = false;
    freePieces.push_back(pi);
    pieceCount--;
}

// The standing cells with no joints left to the ground come loose, each group as one
// body.
void Structure::Impl::release(const Sent* sent) {
    std::vector<std::uint32_t> list;
    const std::uint32_t adrift = ++stamp;
    if (!flooded) {
        // The first look is over the whole: from the ground up, what it does not reach.
        flooded = true;
        cut.clear();
        const std::uint32_t tag = ++stamp;
        found.clear();
        for (std::uint32_t i = 0; i < cells.size(); i++) {
            if (cells[i].piece == kStanding && cells[i].anchored) {
                mark[i] = tag;
                found.push_back(i);
            }
        }
        for (std::size_t at = 0; at < found.size(); at++) {
            const Cell& cell = cells[found[at]];
            for (std::uint32_t k = 0; k < cell.adjN; k++) {
                const Joint& e = joints[adj[cell.adj0 + k]];
                if (!e.held) continue;
                const std::uint32_t o = across(e, found[at]);
                if (mark[o] == tag || cells[o].piece != kStanding) continue;
                mark[o] = tag;
                found.push_back(o);
            }
        }
        if (static_cast<int>(found.size()) == standing) return;
        for (std::uint32_t i = 0; i < cells.size(); i++) {
            if (cells[i].piece != kStanding || mark[i] == tag) continue;
            mark[i] = adrift;
            list.push_back(i);
        }
    } else {
        // Only a parted joint cuts a cell off the ground, so each cell one parted at since
        // the last look is followed, lowest first, till it meets the ground (it and all it
        // met stand) or runs out (all it met is adrift, and nothing else of that is).
        if (cut.empty()) return;
        const std::uint32_t grounded = ++stamp;
        std::vector<std::pair<float, std::uint32_t>> open;
        const auto lower = [](const std::pair<float, std::uint32_t>& a, const std::pair<float, std::uint32_t>& b) {
            return a.first > b.first;
        };
        for (const std::uint32_t seed : cut) {
            if (cells[seed].piece != kStanding || mark[seed] == grounded || mark[seed] == adrift) continue;
            const std::uint32_t tag = ++stamp;
            found.clear();
            open.clear();
            mark[seed] = tag;
            found.push_back(seed);
            open.push_back({dot(cells[seed].p, up), seed});
            bool ground = false;
            while (!open.empty() && !ground) {
                std::pop_heap(open.begin(), open.end(), lower);
                const std::uint32_t c = open.back().second;
                open.pop_back();
                if (cells[c].anchored) { ground = true; break; }
                const Cell& cell = cells[c];
                for (std::uint32_t k = 0; k < cell.adjN; k++) {
                    const Joint& e = joints[adj[cell.adj0 + k]];
                    if (!e.held) continue;
                    const std::uint32_t o = across(e, c);
                    if (mark[o] == tag || cells[o].piece != kStanding) continue;
                    if (mark[o] == grounded) { ground = true; break; }
                    mark[o] = tag;
                    found.push_back(o);
                    open.push_back({dot(cells[o].p, up), o});
                    std::push_heap(open.begin(), open.end(), lower);
                }
            }
            const std::uint32_t to = ground ? grounded : adrift;
            for (const std::uint32_t c : found) mark[c] = to;
            if (!ground) list.insert(list.end(), found.begin(), found.end());
        }
        cut.clear();
        if (list.empty()) return;
        std::sort(list.begin(), list.end());
    }
    for (std::uint32_t c : list) leave(c);
    std::vector<std::vector<std::uint32_t>> made;
    bodiesOf(list, adrift, made);
    // The groups holding a cell the strike moved share what it has left, by their mass.
    std::vector<char> goes(made.size(), 0);
    V3 push{};
    if (sent && sent->energy > 0) {
        float mass = 0;
        for (std::size_t g = 0; g < made.size(); g++) {
            goes[g] = std::any_of(made[g].begin(), made[g].end(), [&](std::uint32_t c) {
                return std::find(sent->cells.begin(), sent->cells.end(), c) != sent->cells.end();
            });
            if (!goes[g]) continue;
            for (const std::uint32_t c : made[g]) mass += cells[c].mass;
        }
        if (mass > 0) push = sent->dir * std::min(sent->speed, std::sqrt(2.0f * sent->energy / mass));
    }
    for (std::size_t g = 0; g < made.size(); g++) loose(std::move(made[g]), nullptr, V3{}, kWorld, goes[g] ? push : V3{});
}

}  // namespace bro::dynamics
