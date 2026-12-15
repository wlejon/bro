#pragma once

// TileTree: the CPU half of a tile cache, the engine system world code fills
// on demand (bro.tiles, docs/tiles-api.js). Proland's producer/cache design:
//
//   - A domain is a forest of quadtrees: one root for a plane (or a grid of
//     them), six for a cube-sphere. A tile is (root, level, x, y), x and y
//     below 2^level, and covers a quarter of its parent.
//   - select() picks the tiles a view wants: from the roots, the tile whose
//     cells project largest on screen is split first, until every leaf's
//     cells project under `pixelsPerCell` or the wanted tree fills the cache
//     (Nanite's error-driven choice, rather than distance bands); with
//     `pixelsPerDetail`, also while the error its split would take away
//     (its producer's report, setDetail) projects larger than that.
//   - Every wanted tile has a slot in the GPU pools; the parents of wanted
//     tiles are wanted too, so a child can always be derived from its parent
//     (refinement: a world's producer reads the parent's slot) and a draw can
//     blend toward it.
//   - takeProductions() hands out the missing tiles whose parent is ready,
//     a quad of siblings together, the largest projected error (their
//     parent's) first; a slot comes from the free list,
//     else from the finest tile no view wants now (of equals, the least
//     recently wanted): coarse tiles are few and dearest to produce again.
//   - drawSet() covers each root with ready tiles and never overlaps: a
//     wanted tile whose children are not all ready yet draws itself.
//
// No GPU here: the caller owns the pools and runs the producers.

#include <cstdint>
#include <functional>
#include <limits>
#include <unordered_map>
#include <vector>

namespace bro::tilecache {

struct TileId {
    uint32_t root = 0;
    uint32_t level = 0;
    uint32_t x = 0;
    uint32_t y = 0;

    static constexpr uint32_t kMaxLevel = 24;

    TileId parent() const { return {root, level - 1, x >> 1, y >> 1}; }
    /// Child 0..3: (x, y), (x+1, y), (x, y+1), (x+1, y+1) at level + 1.
    TileId child(uint32_t i) const { return {root, level + 1, 2 * x + (i & 1), 2 * y + (i >> 1)}; }
    uint64_t key() const {
        return (static_cast<uint64_t>(root) << 56) | (static_cast<uint64_t>(level) << 50) |
               (static_cast<uint64_t>(x) << 25) | static_cast<uint64_t>(y);
    }
    bool operator==(const TileId& o) const { return key() == o.key(); }
};

/// Where a tile's search starts in a GPU lookup table (bro.tiles' `lookup`;
/// common/tiles.bk computes the same in 32-bit wrapping arithmetic).
inline uint32_t lookupHash(const TileId& t) {
    return (t.x * 73856093u) ^ (t.y * 19349663u) ^ (t.level * 83492791u) ^ (t.root * 1640531527u);
}

struct Vec3d {
    double x = 0, y = 0, z = 0;
};

/// Where a tile is in the world: its base surface, before any height.
struct Domain {
    enum class Kind { Plane, CubeSphere };
    Kind kind = Kind::Plane;
    // Plane (y up): rootsX x rootsY square roots of edge `size`, root r at
    // column r % rootsX, row r / rootsX, its (u, v) along +x and +z from
    // `origin` (x, z).
    double origin[2] = {0, 0};
    double size = 1;
    uint32_t rootsX = 1, rootsY = 1;
    // CubeSphere: six roots, the cube's faces pushed onto a sphere of
    // `radius` about `center` (point()).
    double radius = 1;
    Vec3d center;

    uint32_t rootCount() const { return kind == Kind::Plane ? rootsX * rootsY : 6; }

    /// A tile as a parallelogram in base coordinates: base(u, v) = corner +
    /// u * du + v * dv for (u, v) in [0, 1]^2. A plane's base coordinates are
    /// the world's; a cube-sphere's are the cube's ([-1, 1]^3), and the world
    /// point is center + normalize(base) * radius.
    struct Frame {
        Vec3d corner, du, dv;
    };
    Frame frame(const TileId& t) const;
    /// The base surface at (u, v) in [0, 1]^2 of the tile.
    Vec3d point(const TileId& t, double u, double v) const;
    /// A tile's edge length on the base surface (a cube-sphere face spans a
    /// quarter of a great circle).
    double tileExtent(const TileId& t) const;
    /// The tile at `level` holding base point `p` (a cube-sphere's point
    /// anywhere off the center: the face it projects onto), or false for a
    /// point off a plane's roots.
    bool locate(const Vec3d& p, uint32_t level, TileId& out) const;
};

struct Bounds {
    Vec3d center;
    double radius = 0;
};

/// How far the surface within a tile leaves its base, along the base normal:
/// at this tile's level and every finer one (a child's detail stays inside
/// its parent's range).
struct HeightRange {
    double lo = 0, hi = 0;
};

struct Config {
    Domain domain;
    uint32_t tileSize = 64;      // cells along a tile's edge (borders not counted)
    uint32_t capacity = 256;     // slots: the most tiles resident at once
    uint32_t maxLevel = 16;
    // The range every tile's surface lies in until one is set for it or an
    // ancestor (setRange): what bounds it for selection.
    double minHeight = 0;
    double maxHeight = 0;
    double pixelsPerCell = 2;    // split while a cell projects larger than this
    // With pixelsPerDetail > 0, a tile also splits while its detail (setDetail:
    // the size of the error its split would take away from what it draws)
    // projects larger than pixelsPerDetail pixels. A tile without a report
    // takes half its parent's (detail shrinks with the cells, as the cell
    // rule assumes everywhere); one with no reported ancestor splits by its
    // cells alone. pixelsPerCell then says how coarse a tile may draw
    // whatever it holds: flat ground keeps coarse tiles, rough ground splits.
    double pixelsPerDetail = 0;
};

struct View {
    Vec3d position;
    /// Pixels per unit of size at unit distance: viewport height / (2 tan(fov / 2)).
    double projScale = 1;
    /// With a frustum, a tile outside it (or, on a cube-sphere, below the
    /// horizon) is not refined and not drawn; it stays wanted at the level
    /// that covers it. `forward`, `right` and `up` are unit and orthogonal;
    /// tanHalfX / tanHalfY are the tangents of the half field of view.
    bool frustum = false;
    Vec3d forward, right, up;
    double tanHalfX = 1, tanHalfY = 1;
    /// Places wanted whatever the view sees: a tile whose bounds come within
    /// `radius` of `position` is seen (not culled, so drawn) and splits while
    /// its cells are larger than `cell`, as well as by the view's own rule,
    /// before any of the view's splits. What a simulation stands on, out of
    /// the camera's sight too.
    struct Focus {
        Vec3d position;
        double radius = 0;
        double cell = 1;
    };
    std::vector<Focus> focus;
};

struct Production {
    TileId id;
    uint32_t slot = 0;
    int32_t parentSlot = -1;     // -1 for a root
};

struct DrawTile {
    TileId id;
    uint32_t slot = 0;
    int32_t parentSlot = -1;     // the parent's slot when it is resident, else -1
    Bounds bounds;
    /// How many levels coarser the drawn tile across each edge is (u = 0,
    /// u = 1, v = 0, v = 1), 0 where it is as fine or finer, or none is
    /// drawn: a draw lays the edge's vertices on that tile's coarser edge
    /// (every 2^k-th of its own) so the two meet without a crack.
    uint8_t coarser[4] = {0, 0, 0, 0};
    /// How far the view has come from the parent's split (0: it has just
    /// split into this tile) to this tile's own (1), so a draw can blend
    /// what the tile resolves in from what its parent showed and nothing
    /// changes at a split: log2 of the parent's error, clamped to [0, 1];
    /// 1 for a root, a tile drawn for children not yet ready, and one
    /// drawn while not wanted.
    float blend = 1.0f;
};

struct Stats {
    uint64_t produced = 0;
    uint64_t evicted = 0;
};

class TileTree {
public:
    explicit TileTree(const Config& config);

    const Config& config() const { return config_; }

    /// Pick the tiles `view` wants (replacing the previous choice). A ready
    /// tile out of date (refresh) that the view does not want gives up its
    /// slot: nothing would produce it again, so a lookup must not find its
    /// old cells (a reader asking finer than the view wants, where an
    /// earlier view refined). Returns how many did, so the caller's lookup
    /// can be written without them.
    uint32_t select(const View& view);

    /// Up to `n` missing wanted tiles to produce now, each with a slot, each
    /// one's parent ready or taken by an earlier call (never in the same
    /// batch): batches are produced in order, so a child's batch runs after
    /// its parent's has, ready or not. Each must then be markReady()'d or
    /// abandon()'d; abandoning a tile abandons the children taken after it.
    /// With `cost` (a tile's cost by its level), the batch also stops before
    /// the tile that would take its costs past `budget`, so it keeps to the
    /// order rather than skipping a dear tile for cheaper ones after it.
    std::vector<Production> takeProductions(uint32_t n, double budget = std::numeric_limits<double>::infinity(),
                                            const std::function<double(uint32_t level)>& cost = {});
    void markReady(const TileId& id);
    /// The production failed: the slot goes back, the tile stays missing.
    void abandon(const TileId& id);

    /// The ready tiles that cover the wanted tree without overlap, less those
    /// the last view culled, nearest the last view's eye first (by the
    /// nearest point of their bounds): drawn in that order, the depth test
    /// rejects what nearer ground hides before it shades.
    std::vector<DrawTile> drawSet() const;

    /// Wanted tiles not ready yet.
    uint32_t pending() const;
    uint32_t wanted() const { return static_cast<uint32_t>(wanted_.size()); }
    /// Tiles the tree keeps nodes for (wanted, resident, ranged, or above
    /// one that is): bounded by a few capacities.
    uint32_t known() const { return static_cast<uint32_t>(index_.size()); }
    uint32_t resident() const { return config_.capacity - static_cast<uint32_t>(freeSlots_.size()); }
    const Stats& stats() const { return stats_; }

    /// A sphere about the tile's base center (its base surface at (0.5, 0.5),
    /// fixed for the tile) holding its surface within range(id).
    Bounds bounds(const TileId& id) const;
    /// The tile's height range: its own once set, else its nearest
    /// ancestor's, else [minHeight, maxHeight].
    HeightRange range(const TileId& id) const;
    /// What the surface of `id` and every tile below it lies within, as its
    /// producer measured it: narrows the bounds selection and culling use for
    /// it and its descendants from the next select. Kept while the tree keeps
    /// the tile (cleared by clear(); a tile pruned once the tree outgrows a
    /// few capacities falls back to its ancestor's).
    void setRange(const TileId& id, HeightRange r);
    /// The size of the error splitting `id` would take away (its producer's
    /// estimate, in domain units: what its children add to its surface, say),
    /// for selection with pixelsPerDetail. Negative or NaN is no report. Kept
    /// as ranges are.
    void setDetail(const TileId& id, double d);
    /// The tile's detail: its own once set, else half its parent's, else -1.
    double detail(const TileId& id) const;
    /// The slot of a ready tile, or -1.
    int32_t slotOf(const TileId& id) const;
    /// Every ready tile and its slot, wanted or not (what a lookup can find:
    /// a tile no view wants still holds its cells until its slot is taken).
    std::vector<Production> readyTiles() const;

    /// Forget every tile (a world's producer changed): all slots free.
    void clear();
    /// Every ready tile's cells are out of date (what its producer reads
    /// changed: a sun, a parameter): each the view wants stays ready, drawn
    /// and found (the next select drops the rest), and
    /// takeProductions hands the wanted ones out again, after the missing
    /// ones, into their own slots, a parent before its children, so the old
    /// cells serve until the new are ready. A tile taken before the refresh
    /// is out of date once it is ready, and is handed out again too.
    void refresh();
    /// refresh() for the tiles whose bounds meet the sphere about `center`
    /// (domain units) of `radius` alone (what changed is local: a shape laid
    /// on the ground); every other tile stays as up to date as it was.
    void refreshRegion(const Vec3d& center, double radius);
    /// Wanted tiles ready but out of date.
    uint32_t stale() const;

private:
    enum class State : uint8_t { Missing, Producing, Ready };

    // A tile the tree knows: wanted, resident, holding a range, or above one
    // that is. Nodes link to their parent and children by index, so selection
    // and the draw set walk the tree without a lookup; `index_` finds a node
    // by id for the calls that name one.
    struct Node {
        TileId id;
        int32_t parent = -1;
        int32_t child[4] = {-1, -1, -1, -1};
        // The base footprint, fixed for the tile.
        Vec3d center;        // base surface at (0.5, 0.5)
        Vec3d normal;        // the base normal there
        double radius = 0;   // the farthest base point from center
        double sag = 0;      // how far the base falls below its tangent plane at center
        double cell = 0;     // a cell's edge on the base surface
        // Its own range once set; `range` is the one it is selected by (its
        // own, else its parent's), resolved top-down as selection reaches it.
        HeightRange own;
        bool hasOwn = false;
        HeightRange range;
        // Its own detail once set; `detail` the one it is selected by (its
        // own, else half its parent's, else -1), resolved as range is.
        double ownDetail = 0;
        bool hasDetail = false;
        double detail = -1;
        // Residency.
        int32_t slot = -1;
        State state = State::Missing;
        uint64_t batch = 0;        // the takeProductions call that took it
        uint64_t lastWanted = 0;   // == frame_: wanted by the last select
        // The refresh its cells are of (< generation_: out of date), the one
        // it was taken at, and whether a ready tile is being produced again.
        uint64_t gen = 0;
        uint64_t takenGen = 0;
        bool again = false;
        // The last select's verdict.
        double error = 0;    // > 1: its cells project larger than pixelsPerCell
        bool leaf = true;
        bool visible = true;
        bool live = false;   // false: on the free list
        // The select frames it was first drawn in (of the run of selects it
        // has been drawn in since) and last: a blend ramps in from the first.
        mutable uint64_t shownFrom = 0;
        mutable uint64_t shownLast = 0;
    };

    void footprintOf(Node& n) const;
    int32_t find(const TileId& id) const;
    /// The node for `id`, made (with its ancestors) if the tree lacks it.
    int32_t ensure(const TileId& id);
    int32_t ensureChild(int32_t parent, uint32_t i);
    int32_t makeNode(const TileId& id, int32_t parent);
    /// range and detail from the node's own, else its parent's resolved ones.
    void resolve(Node& n) const;
    /// Drops the nodes nothing needs (not wanted, not resident, no child
    /// kept) once the tree holds far more than its capacity.
    void prune();
    Bounds bounds(const Node& n, const HeightRange& r) const;
    /// The tight sphere selection and culling use: about the middle of the
    /// tile's range rather than its base.
    Bounds tightBounds(const Node& n) const;
    // What culling needs of a view, worked out once a select.
    struct Cull {
        double cx = 1, cy = 1;      // the side planes' unit-normal scales
        bool horizon = false;       // the eye is above the lowest surface
        double r0 = 0;              // that surface's radius
        double eyeReach = 0;        // the eye's tangent length to it
    };
    Cull cullFor(const View& view) const;
    /// `top`: the tile's highest surface above its base (its range's hi).
    bool visible(const Bounds& b, double top, const View& view, const Cull& cull) const;
    /// 0 for a tile the view culls.
    double error(const Node& n, const View& view, const Cull& cull, bool* seen) const;
    bool wantedNow(const Node& n) const { return n.lastWanted == frame_; }
    void evict(Node& n);
    void coverInto(int32_t node, std::vector<DrawTile>& out, bool& ok) const;

    Config config_;
    uint64_t frame_ = 0;
    mutable uint64_t prevDrawFrame_ = 0;
    mutable uint64_t lastDrawFrame_ = 0;
    uint64_t batch_ = 0;   // takeProductions calls
    uint64_t generation_ = 0;   // refresh() calls
    bool stale(const Node& n) const { return n.state == State::Ready && n.gen < generation_; }
    /// Ready and up to date, or taken (fresh or again) by an earlier batch:
    /// what a child may be produced from.
    bool before(const Node& p) const;
    Vec3d eye_;                       // the last select's view position
    std::vector<Node> nodes_;
    std::vector<int32_t> freeNodes_;
    std::unordered_map<uint64_t, int32_t> index_;
    std::vector<int32_t> wanted_;     // the last select's tiles, in the order it chose them
    std::vector<int32_t> slotNode_;   // the node holding each slot, or -1
    std::vector<uint32_t> freeSlots_;
    struct Open {
        double error;
        uint64_t key;
        int32_t node;
    };
    std::vector<Open> open_;          // select's heap, kept for its storage
    size_t pruneCursor_ = 0;          // where prune()'s next sweep starts
    Stats stats_;
};

} // namespace bro::tilecache
