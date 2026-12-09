// Solid's contacts (solid.h): found once a step for the awake bodies, against each other and
// against the bodies at rest, by the grid cells their bounds cover; each pair of boxes by
// their separating axes (the face of least overlap clipped against the other's face, or two
// edges' nearest points), the ground by each corner. A contact is kept as a point on each body
// in its own frame and the normal between them, and is met again in each substep where the
// bodies are by then. Contacts are found a little before they touch (as far as the two can
// close in the step), so a fast body is met in the substep it arrives.

#include "dynamics/solid_internal.h"

#include <algorithm>
#include <cmath>

namespace bro::dynamics {

using namespace solid;

namespace {

constexpr float kMargin = 0.02f;   // m: contacts found this far before they touch
constexpr float kWakeSpeed = 0.5f; // m/s: a body coming at a sleeper this fast wakes it
// m: two boxes both still held in a structure (each with a joint not broken) meet this far
// inside their faces. Built side by side, a box's neighbours across an edge touch it along
// that edge; sagged or turned a little they overlap a hair on two sides, and the side of
// least overlap (the normal) swings to whichever way they last moved, which shoves a box
// struck into a building straight back out. Kept a skin apart, they meet only once they truly
// come into each other. Loose boxes, and the ground, meet at their faces.
constexpr float kSkin = 0.05f;

std::uint64_t cellKey(int x, int y, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x + (1 << 20)) & 0x1FFFFF) << 42) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y + (1 << 20)) & 0x1FFFFF) << 21) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z + (1 << 20)) & 0x1FFFFF));
}

struct Obb {
    Vec3 c;
    Vec3 u[3];
    float h[3];
};

Obb obbOf(const Body& b, float skin = 0.0f) {
    Obb o;
    o.c = b.p.f();
    o.u[0] = qrotate(b.q, Vec3{1, 0, 0});
    o.u[1] = qrotate(b.q, Vec3{0, 1, 0});
    o.u[2] = qrotate(b.q, Vec3{0, 0, 1});
    o.h[0] = std::max(0.5f * b.half.x, b.half.x - skin);
    o.h[1] = std::max(0.5f * b.half.y, b.half.y - skin);
    o.h[2] = std::max(0.5f * b.half.z, b.half.z - skin);
    return o;
}

Vec3 extentOf(const Obb& o) {
    Vec3 e{0, 0, 0};
    for (int k = 0; k < 3; k++) {
        e.x += std::fabs(o.u[k].x) * o.h[k];
        e.y += std::fabs(o.u[k].y) * o.h[k];
        e.z += std::fabs(o.u[k].z) * o.h[k];
    }
    return e;
}

struct Point {
    Vec3 pa, pb;  // on a, on b (world)
};

// The polygon clipped to the side of the plane dot(p, n) <= d.
void clipTo(std::vector<Vec3>& poly, Vec3 n, float d, std::vector<Vec3>& out) {
    out.clear();
    const std::size_t m = poly.size();
    for (std::size_t i = 0; i < m; i++) {
        const Vec3 a = poly[i], b = poly[(i + 1) % m];
        const float da = vdot(a, n) - d, db = vdot(b, n) - d;
        if (da <= 0) out.push_back(a);
        if ((da < 0) != (db < 0) && da != db) out.push_back(a + (b - a) * (da / (da - db)));
    }
    poly.swap(out);
}

// Reference box R's face along n (n = ±R.u[i], pointing out of R toward I), the incident box
// I's face most against n clipped to it: the points of I's face within `margin` of R's face
// (or inside it), each with the point of R's face it is over.
void faceContacts(const Obb& R, int i, Vec3 n, const Obb& I, float margin, bool rIsA, std::vector<Point>& pts) {
    int j = 0;
    float best = -1;
    for (int k = 0; k < 3; k++) {
        const float d = std::fabs(vdot(I.u[k], n));
        if (d > best) {
            best = d;
            j = k;
        }
    }
    const float s = vdot(I.u[j], n) > 0 ? -1.0f : 1.0f;
    const Vec3 fc = I.c + I.u[j] * (s * I.h[j]);
    const int j1 = (j + 1) % 3, j2 = (j + 2) % 3;
    const Vec3 t1 = I.u[j1] * I.h[j1], t2 = I.u[j2] * I.h[j2];
    static thread_local std::vector<Vec3> poly, tmp;
    poly.assign({fc + t1 + t2, fc - t1 + t2, fc - t1 - t2, fc + t1 - t2});
    const int k1 = (i + 1) % 3, k2 = (i + 2) % 3;
    for (const int k : {k1, k2}) {
        const float c = vdot(R.c, R.u[k]);
        clipTo(poly, R.u[k], c + R.h[k], tmp);
        clipTo(poly, R.u[k] * -1.0f, -c + R.h[k], tmp);
        if (poly.empty()) return;
    }
    const Vec3 face = R.c + n * R.h[i];
    for (const Vec3& p : poly) {
        const float sep = vdot(p - face, n);
        if (sep > margin) continue;
        const Vec3 onR = p - n * sep;
        pts.push_back(rIsA ? Point{onR, p} : Point{p, onR});
    }
}

// The contacts of boxes a and b, if they are within margin: the normal (a to b) and points.
bool boxBox(const Obb& A, const Obb& B, float margin, Vec3& nOut, std::vector<Point>& pts) {
    const Vec3 d = B.c - A.c;
    float best = 1e30f;
    int type = -1, bi = 0, bj = 0;
    Vec3 bn{};
    const auto test = [&](Vec3 L, int t, int i, int j) {
        const float l2 = vlen2(L);
        // (Two edges within ~3 degrees of parallel: their cross is no direction to trust, and
        // the faces either side meet them.)
        if (l2 < (t < 2 ? 1e-6f : 0.0025f)) return true;
        L = L * (1.0f / std::sqrt(l2));
        float ra = 0, rb = 0;
        for (int k = 0; k < 3; k++) {
            ra += A.h[k] * std::fabs(vdot(A.u[k], L));
            rb += B.h[k] * std::fabs(vdot(B.u[k], L));
        }
        const float dist = vdot(d, L);
        const float overlap = ra + rb - std::fabs(dist);
        if (overlap < -margin) return false;
        // (Faces are taken over edges of nearly the same overlap: they hold more steadily.)
        const bool better = t < 2 ? overlap < best : overlap < best * 0.95f - 0.01f;
        if (better) {
            best = overlap;
            type = t;
            bi = i;
            bj = j;
            bn = dist < 0 ? L * -1.0f : L;
        }
        return true;
    };
    for (int i = 0; i < 3; i++)
        if (!test(A.u[i], 0, i, 0)) return false;
    for (int j = 0; j < 3; j++)
        if (!test(B.u[j], 1, 0, j)) return false;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            if (!test(vcross(A.u[i], B.u[j]), 2, i, j)) return false;
    if (type < 0) return false;
    nOut = bn;
    if (type == 0) {
        faceContacts(A, bi, bn, B, margin, true, pts);
    } else if (type == 1) {
        faceContacts(B, bj, bn * -1.0f, A, margin, false, pts);
    } else {
        // Two edges: the edge of a furthest along n, the edge of b furthest against it.
        Vec3 pa = A.c, pb = B.c;
        for (int k = 0; k < 3; k++) {
            if (k != bi) pa += A.u[k] * (vdot(A.u[k], bn) > 0 ? A.h[k] : -A.h[k]);
            if (k != bj) pb += B.u[k] * (vdot(B.u[k], bn) > 0 ? -B.h[k] : B.h[k]);
        }
        const Vec3 da = A.u[bi], db = B.u[bj], r = pa - pb;
        const float e = vdot(da, db), f = vdot(da, r), g = vdot(db, r), den = 1.0f - e * e;
        float s = den > 1e-6f ? (e * g - f) / den : 0.0f;
        s = std::clamp(s, -A.h[bi], A.h[bi]);
        float t = std::clamp(g + e * s, -B.h[bj], B.h[bj]);
        s = std::clamp(t * e - f, -A.h[bi], A.h[bi]);
        pts.push_back(Point{pa + da * s, pb + db * t});
    }
    return !pts.empty();
}

}  // namespace

void Solid::Impl::cellRange(const Body& b, float grow, int lo[3], int hi[3]) const {
    const Vec3 e = extentOf(obbOf(b));
    const float inv = 1.0f / kCell;
    lo[0] = static_cast<int>(std::floor((b.p.x - e.x - grow) * inv));
    lo[1] = static_cast<int>(std::floor((b.p.y - e.y - grow) * inv));
    lo[2] = static_cast<int>(std::floor((b.p.z - e.z - grow) * inv));
    hi[0] = static_cast<int>(std::floor((b.p.x + e.x + grow) * inv));
    hi[1] = static_cast<int>(std::floor((b.p.y + e.y + grow) * inv));
    hi[2] = static_cast<int>(std::floor((b.p.z + e.z + grow) * inv));
}

void Solid::Impl::addResting(std::uint32_t i) {
    Body& b = bodies[i];
    b.reach = extentOf(obbOf(b));
    if (i == kGround || !(b.asleep || b.invMass == 0)) return;
    int lo[3], hi[3];
    cellRange(b, 0.0f, lo, hi);
    for (int x = lo[0]; x <= hi[0]; x++)
        for (int y = lo[1]; y <= hi[1]; y++)
            for (int z = lo[2]; z <= hi[2]; z++) resting[cellKey(x, y, z)].push_back(i);
}

void Solid::Impl::removeResting(std::uint32_t i) {
    int lo[3], hi[3];
    cellRange(bodies[i], 0.0f, lo, hi);
    for (int x = lo[0]; x <= hi[0]; x++)
        for (int y = lo[1]; y <= hi[1]; y++)
            for (int z = lo[2]; z <= hi[2]; z++) {
                auto it = resting.find(cellKey(x, y, z));
                if (it == resting.end()) continue;
                auto& v = it->second;
                const auto at = std::find(v.begin(), v.end(), i);
                if (at != v.end()) {
                    *at = v.back();
                    v.pop_back();
                }
                if (v.empty()) resting.erase(it);
            }
}

void Solid::Impl::collide(float dt) {
    contacts.clear();
    awakeList.clear();
    awakeCells.clear();
    for (std::uint32_t i = 1; i < bodies.size(); i++) {
        const Body& b = bodies[i];
        if (b.asleep || b.invMass == 0) continue;
        awakeList.push_back(i);
    }
    const auto growOf = [&](const Body& b) {
        const float r = std::max(b.half.x, std::max(b.half.y, b.half.z));
        return (vlen(b.v) + vlen(b.w) * r) * dt + kMargin;
    };
    // Each awake body once, by the cell of its centre, kAwakeCell a side: two bodies each
    // reaching (with how far it may move) less than half a cell from its centre meet only if
    // their cells are next to each other. A body reaching further is big, and is looked for
    // against every awake body itself.
    if (bigMark.size() < bodies.size()) bigMark.resize(bodies.size(), 0);
    bigAwake.clear();
    const float inv = 1.0f / kAwakeCell;
    // (Each body's bounds and cell on the workers; a big one's cell is marked ~0.)
    awakeCells.resize(awakeList.size());
    const std::function<void(int)> place = [&](int r) {
        const std::size_t to = std::min(awakeList.size(), static_cast<std::size_t>(r + 1) * 256);
        for (std::size_t k = static_cast<std::size_t>(r) * 256; k < to; k++) {
            const std::uint32_t i = awakeList[k];
            Body& b = bodies[i];
            b.reach = extentOf(obbOf(b));
            const Vec3 e = b.reach;
            const bool big = std::max(e.x, std::max(e.y, e.z)) + growOf(b) >= 0.5f * kAwakeCell;
            awakeCells[k] = {big ? ~std::uint64_t{0}
                                 : cellKey(static_cast<int>(std::floor(b.p.x * inv)), static_cast<int>(std::floor(b.p.y * inv)),
                                           static_cast<int>(std::floor(b.p.z * inv))),
                             i};
        }
    };
    pool->run(static_cast<int>((awakeList.size() + 255) / 256), place);
    std::sort(awakeCells.begin(), awakeCells.end());
    while (!awakeCells.empty() && awakeCells.back().first == ~std::uint64_t{0}) {
        bigMark[awakeCells.back().second] = stepTag;
        bigAwake.push_back(awakeCells.back().second);
        awakeCells.pop_back();
    }

    // The awake bodies in runs, each run's contacts found on a worker into its own list, the
    // lists then joined in order (the same contacts, in the same order, however many workers).
    const int runs = std::min(static_cast<int>((awakeList.size() + kCollideRun - 1) / kCollideRun), 256);
    if (runFound.size() < static_cast<std::size_t>(runs)) runFound.resize(runs);
    if (runWake.size() < static_cast<std::size_t>(runs)) runWake.resize(runs);
    const std::size_t per = runs ? (awakeList.size() + runs - 1) / runs : 0;
    const std::function<void(int)> job = [&](int r) {
        collideRun(r * per, std::min(awakeList.size(), (r + 1) * per), dt, runFound[r], runWake[r]);
    };
    pool->run(runs, job);
    std::size_t total = 0;
    for (int r = 0; r < runs; r++) total += runFound[r].size();
    contacts.reserve(total);
    for (int r = 0; r < runs; r++) contacts.insert(contacts.end(), runFound[r].begin(), runFound[r].end());
    // Woken, a body joins this step's solve with the contacts found for it.
    for (int r = 0; r < runs; r++)
        for (const std::uint32_t j : runWake[r]) {
            if (!bodies[j].asleep) continue;
            wakeBody(j);
            awakeList.push_back(j);
        }
}

void Solid::Impl::collideRun(std::size_t from, std::size_t to, float dt, std::vector<Contact>& found,
                             std::vector<std::uint32_t>& toWake) const {
    found.clear();
    toWake.clear();
    static thread_local std::vector<Point> pts;
    static thread_local std::vector<std::uint32_t> seen;
    static thread_local std::uint32_t stamp = 0;
    if (seen.size() < bodies.size()) seen.resize(bodies.size(), 0);
    const auto growOf = [&](const Body& b) {
        const float r = std::max(b.half.x, std::max(b.half.y, b.half.z));
        return (vlen(b.v) + vlen(b.w) * r) * dt + kMargin;
    };

    const auto pair = [&](std::uint32_t i, std::uint32_t j, float grow) {
        const Body& A = bodies[i];
        const Body& B = bodies[j];
        const float g = grow + (B.asleep || B.invMass == 0 ? 0.0f : growOf(B));
        // (Their bounds first: most pairs looked at are apart.)
        if (std::fabs(A.p.x - B.p.x) > A.reach.x + B.reach.x + g || std::fabs(A.p.y - B.p.y) > A.reach.y + B.reach.y + g ||
            std::fabs(A.p.z - B.p.z) > A.reach.z + B.reach.z + g)
            return;
        // Joined by a joint that holds: they do not collide. (The shorter list of joints looked
        // through.)
        {
            const bool fromA = jointsOf[i].size() <= jointsOf[j].size();
            const std::uint32_t self = fromA ? i : j, other = fromA ? j : i;
            for (const std::uint32_t ji : jointsOf[self]) {
                const Joint& jt = joints[ji];
                if (!jt.broken && (jt.a == other || jt.b == other)) return;
            }
        }
        const float skin = A.held > 0 && B.held > 0 ? kSkin : 0.0f;
        const Obb oa = obbOf(A, skin), ob = obbOf(B, skin);
        pts.clear();
        Vec3 n{};
        if (!boxBox(oa, ob, g, n, pts)) return;
        for (const Point& p : pts) {
            Contact c;
            c.a = i;
            c.b = j;
            c.n = n;
            c.ra = qrotate(qconjugate(A.q), p.pa - A.p);
            c.rb = qrotate(qconjugate(B.q), p.pb - B.p);
            c.depth0 = std::max(0.0f, vdot(p.pa - p.pb, n));
            found.push_back(c);
        }
        if (B.asleep) {
            const float r = std::max(A.half.x, std::max(A.half.y, A.half.z));
            if (vlen(A.v) + vlen(A.w) * r > kWakeSpeed) toWake.push_back(j);
        }
    };

    const float groundY = desc.groundY;
    for (std::size_t at = from; at < to; at++) {
        const std::uint32_t i = awakeList[at];
        const Body& A = bodies[i];
        const float grow = growOf(A);
        // Awake against awake: each pair once, by its lower body (a big body by itself).
        if (bigMark[i] == stepTag) {
            for (const std::uint32_t j : awakeList)
                if (j != i && !(bigMark[j] == stepTag && j < i)) pair(i, j, grow);
        } else {
            const float inv = 1.0f / kAwakeCell;
            const int cx = static_cast<int>(std::floor(A.p.x * inv)), cy = static_cast<int>(std::floor(A.p.y * inv)),
                      cz = static_cast<int>(std::floor(A.p.z * inv));
            // (A column's three cells along z are keys one after another: one search for them.)
            for (int x = cx - 1; x <= cx + 1; x++)
                for (int y = cy - 1; y <= cy + 1; y++) {
                    const std::uint64_t lo = cellKey(x, y, cz - 1), hi = cellKey(x, y, cz + 1);
                    auto it = std::lower_bound(awakeCells.begin(), awakeCells.end(), std::pair<std::uint64_t, std::uint32_t>{lo, 0});
                    for (; it != awakeCells.end() && it->first <= hi; ++it)
                        if (it->second > i) pair(i, it->second, grow);
                }
        }
        // Awake against what rests, by the cells its bounds (and how far it may move) cover.
        const std::uint32_t tag = ++stamp;
        int lo[3], hi[3];
        cellRange(A, grow, lo, hi);
        for (int x = lo[0]; x <= hi[0]; x++)
            for (int y = lo[1]; y <= hi[1]; y++)
                for (int z = lo[2]; z <= hi[2]; z++) {
                    const auto rest = resting.find(cellKey(x, y, z));
                    if (rest == resting.end()) continue;
                    for (const std::uint32_t j : rest->second) {
                        if (seen[j] == tag) continue;
                        seen[j] = tag;
                        pair(i, j, grow);
                    }
                }
        // The ground (the plane, or the heights laid over it): each corner within the margin of
        // it, met along the ground's normal under it.
        if (!desc.hasGround) continue;
        const Obb o = obbOf(A);
        if (o.c.y - A.reach.y > std::max(groundY, groundTop) + grow) continue;
        for (int k = 0; k < 8; k++) {
            const Vec3 p = o.c + o.u[0] * ((k & 1) ? o.h[0] : -o.h[0]) + o.u[1] * ((k & 2) ? o.h[1] : -o.h[1]) +
                           o.u[2] * ((k & 4) ? o.h[2] : -o.h[2]);
            Vec3 gn;
            const float gh = groundAt(p.x, p.z, gn);
            const float into = (gh - p.y) * gn.y;  // how far the corner is under the ground, along its normal
            if (into < -grow) continue;
            Contact c;
            c.a = i;
            c.b = kGround;
            c.n = gn * -1.0f;
            c.ra = qrotate(qconjugate(A.q), p - A.p);
            c.rb = p + gn * into;
            c.depth0 = std::max(0.0f, into);
            found.push_back(c);
        }
    }
}

}  // namespace bro::dynamics
