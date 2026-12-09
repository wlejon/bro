#pragma once

#include "dynamics/structure.h"
#include "world_snapshot.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::dynamics {

namespace structure_detail {

struct V3 {
    float x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 from(const float* p) { return {p[0], p[1], p[2]}; }
inline void to(float* out, V3 v) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}
inline float axisOf(V3 v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }

struct Q {
    float x = 0, y = 0, z = 0, w = 1;
};
inline Q fromQ(const float* q) { return {q[0], q[1], q[2], q[3]}; }
inline Q conj(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Q mul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline V3 rot(Q q, V3 v) {
    const V3 u{q.x, q.y, q.z};
    const V3 t = cross(u, v) * 2.0f;
    return v + t * q.w + cross(u, t);
}

inline constexpr float kInf = std::numeric_limits<float>::infinity();
inline constexpr float kTouch = 0.05f;   // m: members this near are joined, and the least a joint is across
// A way to the ground is as long as it goes sideways: up and down are all but free. A cell's
// weight goes down every joint to a cell nearer the ground, the more of it the wider the
// joint and the less the way round (by e^(-extra / chunk)), so what hangs is shared by every
// floor it is tied to.
inline constexpr float kUpright = 0.001f;
inline constexpr float kEven = 0.05f;      // m: a loose body's pushes share ways within this of the shortest
inline constexpr float kMeetSpeed = 1.0f;  // m/s: slower than this is leaning, not a blow
inline constexpr float kReach = 3.0f;      // m: the furthest one landing breaks from where it lands
// Yielding. A joint asked for more than it holds stretches, at kFlow m/s for each time over
// (to kFlowMax), and holds more the further it has gone (kHarden times over at its give), so
// what is a little too heavy sags and stops, and what is far too heavy comes down. A joint
// that bears (one cell on another) shortens as far as kCrushGive of its upper cell's height
// before the lower is crushed: a column a storey on another storeys over it sags a little
// on each and holds, or is crushed (the sags of a stack add up).
inline constexpr float kFlow = 3.0f;
inline constexpr float kFlowMax = 6.0f;
inline constexpr float kHarden = 0.6f;
inline constexpr float kCrushGive = 0.06f;
// Dents: no deeper than kDentDeep of their reach in one blow; a joint bent in one tears at
// kDentTear times its give (bent, it is a hinge, which goes far further than a section
// pulled apart does); a dent widens to kDentWide m before anything in it tears; and a blow
// that would dent less than kDentLeast is met as a wall.
inline constexpr float kDentDeep = 0.8f;
inline constexpr float kDentTear = 4.0f;
inline constexpr float kDentWide = 20.0f;
inline constexpr float kDentLeast = 0.005f;
// A dent spreads at about kDentSpread m/s while the blow lasts (its depth over the speed it
// came at), so it is no wider than that lets it get: from `reach`, R = reach + kDentSpread x
// kDentDeep x R / speed, R = reach / (1 - kDentSpread x kDentDeep / speed). Slower than
// kDentSpread x kDentDeep (48 m/s) it has all the time it needs, to kDentWide; faster, it
// stays near the striker and tears through, as a fast small thing punches a hole a slow
// heavy one would crumple.
inline constexpr float kDentSpread = 60.0f;
inline float dentWidestAt(float reach, float speed) {
    const float k = kDentSpread * kDentDeep / speed;
    return k >= 1.0f ? kDentWide : std::min(kDentWide, std::max(reach, reach / (1.0f - k)));
}
inline constexpr float kFold = 0.05f;
inline constexpr float kSettle = 0.12f;    // s between one sending of the weight and the next
inline constexpr int kPasses = 8;          // times a loose body's push is sent again after something in it gave
inline constexpr std::size_t kBeam = 48;   // cells: a loose body of fewer is too small to bend as a beam
inline constexpr float kLanding = 0.05f;   // of what a loose body loses where it lands, the part that breaks it
inline constexpr int kHold = 30;           // steps a member keeps its body after the last thing near it
inline constexpr float kHeldBend = 0.02f;  // m a cell bends from where its member's body has it before the body is rebuilt
inline constexpr int kRebuildEvery = 6;    // steps at the least between rebuilds of a member's body for its bending
inline constexpr float kGridCell = 8.0f;

struct Cell {
    V3 p;                 // centre as built, world
    V3 u;                 // how far it has been bent from there (dents, sag), world
    V3 uHeld;             // u as its member's body was built (it is rebuilt past kHeldBend from it)
    float h[3] = {0, 0, 0};
    std::uint32_t member = 0;
    float mass = 0;
    float damage = 0;     // J its joints have taken from loose blows that did not free it
    float crush = 0;      // Pa it bears
    float sag = 0;        // m/s it is sinking, as its way to the ground yields
    float pressed = 0;    // N s of what rests on it, since the weight was last sent
    std::int32_t piece = kStanding;  // kStanding, kGone, or its piece
    std::uint8_t faces = 0;  // bare: bit 2 * axis + 1 for the + face, in its member's frame
    std::uint32_t adj0 = 0, adjN = 0;
    std::uint32_t told = 0;  // the stamp it was last reported moved under
    bool anchored = false;
};

struct Joint {
    std::uint32_t a = 0, b = 0;
    float area = 0;       // of the face they share
    V3 n, a1, a2;         // the face: across it (a to b's member axis), and along it
    float e1 = 0, e2 = 0; // m: the face's extent along a1 and a2
    float apart = 0;      // m between the two centres, as built
    float sigma = 0, crush = 0;
    float give = 0;       // m it stretches before it parts
    float strain = 0;     // m it has stretched
    float bend = 0;       // m it has been bent across, in dents (it tears at kDentTear x give)
    float rate = 0;       // m/s it is stretching, overloaded
    float energy = 0;     // J to part it whole: sigma x area x give
    float weight = 0;     // what a path through it costs
    float aside = 0;      // m between the two centres, level
    float p0 = 0;         // N through it as built
    bool upright = false; // one cell over the other
    bool aUnder = false;
    bool bearing = false; // it is yielding as a cell crushed under another
    bool held = true;
};

// A box in a member's own frame (about its centre as built, along its axes).
struct LocalBox {
    V3 c;
    float h[3] = {0, 0, 0};
};

struct Member {
    V3 c;                 // centre, world
    float h[3] = {0, 0, 0};
    std::vector<LocalBox> openings;  // cut through it (Structure::open): no collision there
    Q q;
    V3 min, max;
    float mass = 0;
    std::uint32_t cell0 = 0;
    int cells = 0;
    int standing = 0;
    std::uint32_t body = kWorld;  // its fixed body while something is near
    int until = 0;
    std::uint32_t seen = 0;
    bool stale = false;   // its body shows cells that have left, or an opening not cut: rebuilt now
    bool bentStale = false;  // a cell of it is bent past kHeldBend from where its body has it:
                             // rebuilt once the body is kRebuildEvery steps old
    int heldAt = 0;       // the tick its body was built
    bool bent = false;    // a cell of it is bent from where it was built
};

struct Piece {
    std::uint32_t body = kWorld;
    std::vector<std::uint32_t> cells;  // ascending
    V3 origin;            // where the body's origin is among the cells as built
    float mass = 0;
    bool fresh = false;
    bool alive = false;
};

// A blow's dent: about `point`, along `dir`, `depth` deep at the point and none `reach` off.
struct Dent {
    V3 point, dir;
    float reach = 0, depth = 0;
};

struct Blow {
    std::uint32_t member = 0, other = 0;
    std::uint32_t body = 0;   // the member's body it met
    V3 point;
    V3 velocity;          // of the other at the point, as it met
    float energy = 0;
};

inline std::uint64_t gridKey(int x, int y, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x) & 0x1fffffu) << 42) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y) & 0x1fffffu) << 21) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0x1fffffu);
}

}  // namespace structure_detail

// The structure as built (structure.h): what planStructure makes with no world, and what a
// Structure starts from. Its methods are the ones that need nothing of a world.
struct StructurePlan {
    float chunk = 1.2f, safety = 2.0f, friction = 0.7f, restitution = 0.0f;
    int maxPieces = 0;
    std::uint32_t layers = 1, mask = 0xffffffffu;
    std::string material;
    structure_detail::V3 up{0, 1, 0};
    float g = 9.81f;

    std::vector<structure_detail::Cell> cells;
    std::vector<CellInfo> info;
    std::vector<structure_detail::Joint> joints;
    std::vector<std::uint32_t> adj;  // per cell, the joints on it
    std::vector<structure_detail::Member> members;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
    structure_detail::V3 lo{structure_detail::kInf, structure_detail::kInf, structure_detail::kInf};
    structure_detail::V3 hi{-structure_detail::kInf, -structure_detail::kInf, -structure_detail::kInf};
    int standing = 0, jointsHeld = 0;

    // weigh()'s.
    std::vector<std::uint32_t> yielding;  // joints stretching, overloaded
    std::vector<std::uint32_t> sinking;   // standing cells sinking as they do
    float pressedOver = 0;  // s over which the cells' `pressed` was gathered
    double solveMs = 0;
    std::vector<float> dist, load;
    std::vector<std::uint32_t> order;
    // The ways down from each standing cell and the share of its load each takes, found
    // when the joints held or the cells standing last changed (they only ever fall, so the
    // two counts say whether they have), nearest the ground first: waysOrder[i]'s are
    // ways[waysAt[i] .. waysAt[i + 1]].
    struct Way { std::uint32_t joint, to; float share; };
    std::vector<Way> ways;
    std::vector<std::uint32_t> waysAt, waysOrder;
    int waysHeld = -1, waysStanding = -1;
    void findWays();

    StructurePlan() = default;
    StructurePlan(const StructureDesc& d, const float gravity[3]);

    structure_detail::V3 axis(const structure_detail::Member& m, int k) const {
        return structure_detail::rot(m.q, structure_detail::V3{k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f,
                                                                 k == 2 ? 1.0f : 0.0f});
    }
    void setGravity(const float gravity[3]);
    void join(std::uint32_t i, std::uint32_t j, int k, float ou, float ov, const MemberDesc& da, const MemberDesc& db);
    void build(const StructureDesc& d);
    void tie(std::uint32_t ma, std::uint32_t mb, const MemberDesc& da, const MemberDesc& db);

    template <class F>
    void eachGrid(structure_detail::V3 mn, structure_detail::V3 mx, F&& f, bool make) {
        if (!std::isfinite(mn.x) || !std::isfinite(mn.y) || !std::isfinite(mn.z) ||
            !std::isfinite(mx.x) || !std::isfinite(mx.y) || !std::isfinite(mx.z) ||
            mn.x > mx.x || mn.y > mx.y || mn.z > mx.z) {
            return;
        }
        const auto cell = [](float v) { return static_cast<int>(std::floor(v / structure_detail::kGridCell)); };
        const int x0 = cell(mn.x), x1 = std::min(cell(mx.x), x0 + 128);
        const int y0 = cell(mn.y), y1 = std::min(cell(mx.y), y0 + 128);
        const int z0 = cell(mn.z), z1 = std::min(cell(mx.z), z0 + 128);
        for (int x = x0; x <= x1; x++) {
            for (int y = y0; y <= y1; y++) {
                for (int z = z0; z <= z1; z++) {
                    if (make) {
                        f(grid[structure_detail::gridKey(x, y, z)]);
                    } else {
                        const auto it = grid.find(structure_detail::gridKey(x, y, z));
                        if (it != grid.end()) f(it->second);
                    }
                }
            }
        }
    }

    std::uint32_t across(const structure_detail::Joint& e, std::uint32_t c) const { return e.a == c ? e.b : e.a; }
    float bears(const structure_detail::Joint& e) const { return std::max(e.crush * e.area, safety * e.p0); }
    // How far a joint goes before it parts: its give, or bearing, its upper cell's shortening.
    float giveOf(const structure_detail::Joint& e) const;
    bool weigh(bool record);
};

struct Structure::Impl : StructurePlan {
    World& world;
    std::uint32_t index;

    std::vector<structure_detail::Piece> pieces;
    std::vector<std::uint32_t> freePieces;
    std::vector<std::int32_t> bodyPiece, bodyMember;  // by body
    std::vector<std::uint32_t> held;                  // members with a body
    std::vector<structure_detail::Blow> blows;
    std::vector<structure_detail::Dent> dents;
    std::vector<std::pair<std::uint32_t, structure_detail::LocalBox>> openings;  // member, box: in the order cut
    // Bodies that spent themselves on a dent in the last step, and the way they struck.
    std::vector<std::pair<std::uint32_t, structure_detail::V3>> halting;
    std::vector<std::uint32_t> bentNow;   // standing cells bent in the last step
    std::vector<std::uint32_t> jointSeen; // scratch stamps, by joint
    int bentCells = 0;                    // standing cells bent (counts()), as of bentKey
    std::int64_t bentKey = -1;
    float deepest = 0;                    // m: the furthest any cell is bent
    float dented = 0;                     // m: the deepest dent one blow made
    float sunk = 0;                       // m: the furthest any cell has sunk
    int dentEdits = 0;                    // dents taken or deepened
    std::vector<CellMove> moved;
    std::vector<std::uint32_t> gone;  // the cells the last step crushed
    std::vector<std::uint32_t> bared; // the cells a joint of which the last step parted (as often as it did)
    std::vector<std::uint32_t> cut;   // the cells a joint of which parted since release last looked
    bool flooded = false;             // release has looked over the whole once
    std::vector<CellFaces> faces;     // and what is bare of each now
    std::vector<FractureInfo> fractures;
    // Per-step fracture accumulators fed by let(Joint& e) and flushed in after()/strike().
    float stepFracArea = 0.0f;
    float stepFracEnergy = 0.0f;
    structure_detail::V3 stepFracPos{};
    int stepFracCount = 0;
    std::vector<std::uint32_t> none;
    int tick = 0;
    int pieceCount = 0;
    bool unsettled = false;
    bool toWeigh = false;   // after() found its weight due to be sent (Structure::weighNow)
    std::vector<std::uint32_t> toHold;  // near() found these members near, without bodies
    std::uint32_t stamp = 0;

    // Scratch.
    std::vector<std::uint64_t> block;
    std::vector<structure_detail::V3> push;  // N s on each loose cell, in the space it was built in, since squeeze
    std::vector<std::uint32_t> found, mark;
    std::vector<std::pair<float, std::uint32_t>> near;
    std::vector<std::pair<float, std::uint32_t>> nearAll;  // a dent's cells within its widest, nearest first
    std::vector<Press> pressScratch;
    std::mutex meetMutex;
    mutable std::shared_ptr<const snap_detail::StructureSnap> cachedSnap;
    mutable std::int64_t cachedSnapKey = -1;

    Impl(World& w, std::uint32_t i, const StructurePlan& plan);

    // N a joint resists being bent along `dir` (unit) with: pressed across its face, its
    // section folding (kFold of sigma x area: a floor pushed along its own plane buckles and
    // crumples, it is not crushed whole); pushed across along its face, the plastic hinge's
    // moment the face's depth that way makes, over the lever between the two centres.
    float resists(const structure_detail::Joint& e, structure_detail::V3 dir) const {
        const float l = std::max(e.apart, 0.25f);
        return e.sigma * (structure_detail::kFold * e.e1 * e.e2 * std::fabs(structure_detail::dot(dir, e.n)) +
                          e.e2 * e.e1 * e.e1 / (4.0f * l) * std::fabs(structure_detail::dot(dir, e.a1)) +
                          e.e1 * e.e2 * e.e2 / (4.0f * l) * std::fabs(structure_detail::dot(dir, e.a2)));
    }

    // The members with cells standing whose boxes reach into a box, each once.
    template <class F>
    void eachMember(structure_detail::V3 mn, structure_detail::V3 mx, F&& f) {
        mn = {std::max(mn.x, lo.x), std::max(mn.y, lo.y), std::max(mn.z, lo.z)};
        mx = {std::min(mx.x, hi.x), std::min(mx.y, hi.y), std::min(mx.z, hi.z)};
        if (mn.x > mx.x || mn.y > mx.y || mn.z > mx.z) return;
        stamp++;
        eachGrid(mn, mx, [&](std::vector<std::uint32_t>& slot) {
            for (std::uint32_t mi : slot) {
                structure_detail::Member& m = members[mi];
                if (m.seen == stamp) continue;
                m.seen = stamp;
                if (m.standing < 1) continue;
                if (m.min.x > mx.x || m.max.x < mn.x || m.min.y > mx.y || m.max.y < mn.y || m.min.z > mx.z || m.max.z < mn.z) continue;
                f(mi);
            }
        }, false);
    }

    // Where a cell's centre is now, bent.
    structure_detail::V3 at(std::uint32_t c) const { return cells[c].p + cells[c].u; }
    // What of a cell is solid, in its member's frame as it is now (bent): its box, less its
    // member's openings (one box when none cuts it).
    void solid(std::uint32_t c, std::vector<structure_detail::LocalBox>& out) const;
    // A cell moved from where it was: told of, and its member's body redrawn.
    void bent(std::uint32_t c);
    float cost(std::uint32_t c) const;
    void let(structure_detail::Joint& e);
    void part(std::uint32_t c);
    void leave(std::uint32_t c);

    void note(std::vector<std::int32_t>& map, std::uint32_t body, std::int32_t value) {
        if (body >= map.size()) map.resize(static_cast<std::size_t>(body) + 1, -1);
        map[body] = value;
    }
    std::int32_t pieceOf(std::uint32_t body) const { return body < bodyPiece.size() ? bodyPiece[body] : -1; }
    std::int32_t memberOf(std::uint32_t body) const { return body < bodyMember.size() ? bodyMember[body] : -1; }
    // How far a loose piece's cells' centre has come from where they stood.
    float away(const structure_detail::Piece& p) const {
        return structure_detail::length(structure_detail::from(world.pose(p.body).p) - p.origin);
    }

    BodyDesc bodyDesc() const {
        BodyDesc d;
        d.friction = friction;
        d.restitution = restitution;
        d.layers = layers;
        d.mask = mask;
        d.material = material;
        return d;
    }

    void flushFractures(bool crushed = false) {
        if (stepFracCount > 0 && stepFracArea > 1e-6f) {
            FractureInfo fi;
            fi.body = kWorld;
            const float inv = 1.0f / stepFracArea;
            fi.point[0] = stepFracPos.x * inv;
            fi.point[1] = stepFracPos.y * inv;
            fi.point[2] = stepFracPos.z * inv;
            fi.area = stepFracArea;
            fi.energy = stepFracEnergy;
            fi.size = std::max(0.2f, chunk);
            fi.crushed = crushed;
            fractures.push_back(fi);
        }
        stepFracArea = 0.0f;
        stepFracEnergy = 0.0f;
        stepFracPos = {};
        stepFracCount = 0;
    }

    void unhold(structure_detail::Member& m);
    void hold(std::uint32_t mi);
    // Every member about [mn, mx] given its fixed body, for kHold steps from now.
    void holdAbout(structure_detail::V3 mn, structure_detail::V3 mx) {
        eachMember(mn, mx, [&](std::uint32_t mi) {
            structure_detail::Member& m = members[mi];
            m.until = tick + structure_detail::kHold;
            if (m.body != kWorld) return;
            hold(mi);
            if (m.body != kWorld) held.push_back(mi);
        });
    }
    void loose(std::vector<std::uint32_t>&& list, const Pose* old, structure_detail::V3 oldOrigin,
               std::uint32_t oldBody, structure_detail::V3 push = {});
    void retire(std::uint32_t pi, bool gone);

    // Groups of `list` cells (marked with `tag` in mark) still joined to each other.
    template <class F>
    void groups(const std::vector<std::uint32_t>& list, std::uint32_t tag, F&& f) {
        std::vector<std::uint32_t> stack, group;
        for (std::uint32_t start : list) {
            if (mark[start] != tag) continue;
            group.clear();
            stack.push_back(start);
            mark[start] = 0;
            while (!stack.empty()) {
                const std::uint32_t c = stack.back();
                stack.pop_back();
                group.push_back(c);
                const structure_detail::Cell& cell = cells[c];
                for (std::uint32_t k = 0; k < cell.adjN; k++) {
                    const structure_detail::Joint& e = joints[adj[cell.adj0 + k]];
                    if (!e.held) continue;
                    const std::uint32_t o = across(e, c);
                    if (mark[o] != tag) continue;
                    mark[o] = 0;
                    stack.push_back(o);
                }
            }
            std::sort(group.begin(), group.end());
            f(std::vector<std::uint32_t>(group));
        }
    }

    // The bodies `list` cells (ascending, marked with `tag`) come away as, onto
    // `made`: each group still joined; or, where that is more than the budget on
    // loose bodies has room for, each member's share as one (a panel as a panel,
    // its cracks held), so a budget costs no cell its place in sight.
    void bodiesOf(const std::vector<std::uint32_t>& list, std::uint32_t tag,
                  std::vector<std::vector<std::uint32_t>>& made) {
        const std::size_t before = made.size();
        std::vector<std::uint32_t> kept;
        for (std::uint32_t c : list) if (mark[c] == tag) kept.push_back(c);
        groups(kept, tag, [&](std::vector<std::uint32_t>&& group) { made.push_back(std::move(group)); });
        const auto fits = [&] { return maxPieces <= 0 || pieceCount + static_cast<int>(made.size()) <= maxPieces; };
        if (fits()) return;
        made.resize(before);
        for (std::size_t i = 0; i < kept.size();) {
            std::size_t j = i + 1;
            while (j < kept.size() && cells[kept[j]].member == cells[kept[i]].member) j++;
            made.emplace_back(kept.begin() + static_cast<std::ptrdiff_t>(i), kept.begin() + static_cast<std::ptrdiff_t>(j));
            i = j;
        }
        // Still more: blocks of the space they stood in, twice as wide each time,
        // to 64 m.
        std::unordered_map<std::uint64_t, std::size_t> at;
        for (float across = 4.0f * chunk; !fits() && across <= 64.0f; across *= 2.0f) {
            made.resize(before);
            at.clear();
            for (std::uint32_t c : kept) {
                const structure_detail::V3 r = cells[c].p * (1.0f / across);
                const std::uint64_t key = structure_detail::gridKey(static_cast<int>(std::floor(r.x)),
                                                                    static_cast<int>(std::floor(r.y)),
                                                                    static_cast<int>(std::floor(r.z)));
                const auto [it, added] = at.try_emplace(key, made.size());
                if (added) made.emplace_back();
                made[it->second].push_back(c);
            }
        }
    }

    // What a strike tore goes on with: the bodies that come loose holding any of `cells` share
    // `energy` J along `dir`, no faster than `speed`.
    struct Sent {
        std::vector<std::uint32_t> cells;
        structure_detail::V3 dir{};
        float energy = 0, speed = 0;
    };
    // Cells with no way to the ground left come loose (`sent`: a strike's, going on).
    void release(const Sent* sent = nullptr);
    // The standing cell nearest `at`, its centre within `r` plus a cell; -1 if none.
    std::int32_t cellNear(structure_detail::V3 at, float r);

    void flow(float dt);
    void pressing(float dt);

    float reachOf(std::uint32_t other) const;
    float dent(structure_detail::V3 point, structure_detail::V3 dir, float reach, float budget, float& depth,
               float widest = structure_detail::kDentWide);
    void strikes(float dt);
    void shatter(std::uint32_t pi, structure_detail::V3 point, float budget, float reach);
    void split(std::uint32_t pi, std::vector<std::uint32_t>& out, bool crushed);
    bool strain(std::uint32_t pi, structure_detail::V3 force, std::vector<std::uint32_t>& out);
    bool bend(std::uint32_t pi, structure_detail::V3 force, float window);
    void squeeze(float window);
    void landings();
    void report();
};

}  // namespace bro::dynamics
