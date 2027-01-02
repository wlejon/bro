#include "tilecache/tile_tree.h"

#include <algorithm>
#include <cmath>

namespace bro::tilecache {

namespace {

constexpr double kHalfPi = 1.57079632679489661923;
// Selects a tile that comes in past its split takes to blend in from its parent.
constexpr float kBlendRampFrames = 24.0f;

double length(const Vec3d& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
Vec3d sub(const Vec3d& a, const Vec3d& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot(const Vec3d& a, const Vec3d& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3d unit(const Vec3d& v) {
    const double l = length(v);
    return l > 0 ? Vec3d{v.x / l, v.y / l, v.z / l} : v;
}

// Which child of its parent a tile is: child(i) of TileId.
uint32_t quadrant(const TileId& t) { return (t.x & 1u) + 2 * (t.y & 1u); }

} // namespace

// ---------------------------------------------------------------------------
// Domain

Domain::Frame Domain::frame(const TileId& t) const {
    const double n = std::ldexp(1.0, static_cast<int>(t.level));
    const double fu = t.x / n, fv = t.y / n;   // the tile's corner across its root, [0, 1]
    if (kind == Kind::Plane) {
        const uint32_t rx = t.root % rootsX, ry = t.root / rootsX;
        const double e = size / n;
        return {{origin[0] + (rx + fu) * size, 0.0, origin[1] + (ry + fv) * size}, {e, 0, 0}, {0, 0, e}};
    }
    // A face point at (s, q) in [-1, 1]^2 is origin + s * S + q * Q.
    Vec3d o, S, Q;
    switch (t.root) {
    case 0: o = {1, 0, 0}; S = {0, 0, -1}; Q = {0, 1, 0}; break;    // +X: (1, q, -s)
    case 1: o = {-1, 0, 0}; S = {0, 0, 1}; Q = {0, 1, 0}; break;    // -X: (-1, q, s)
    case 2: o = {0, 1, 0}; S = {1, 0, 0}; Q = {0, 0, -1}; break;    // +Y: (s, 1, -q)
    case 3: o = {0, -1, 0}; S = {1, 0, 0}; Q = {0, 0, 1}; break;    // -Y: (s, -1, q)
    case 4: o = {0, 0, 1}; S = {1, 0, 0}; Q = {0, 1, 0}; break;     // +Z: (s, q, 1)
    default: o = {0, 0, -1}; S = {-1, 0, 0}; Q = {0, 1, 0}; break;  // -Z: (-s, q, -1)
    }
    const double s0 = fu * 2 - 1, q0 = fv * 2 - 1, e = 2 / n;
    return {{o.x + s0 * S.x + q0 * Q.x, o.y + s0 * S.y + q0 * Q.y, o.z + s0 * S.z + q0 * Q.z},
            {S.x * e, S.y * e, S.z * e},
            {Q.x * e, Q.y * e, Q.z * e}};
}

Vec3d Domain::point(const TileId& t, double u, double v) const {
    const Frame f = frame(t);
    const Vec3d c = {f.corner.x + u * f.du.x + v * f.dv.x, f.corner.y + u * f.du.y + v * f.dv.y,
                     f.corner.z + u * f.du.z + v * f.dv.z};
    if (kind == Kind::Plane) return c;
    const double k = radius / length(c);
    return {center.x + c.x * k, center.y + c.y * k, center.z + c.z * k};
}

double Domain::tileExtent(const TileId& t) const {
    const double root = kind == Kind::Plane ? size : radius * kHalfPi;
    return std::ldexp(root, -static_cast<int>(t.level));
}

bool Domain::locate(const Vec3d& p, uint32_t level, TileId& out) const {
    double fu = 0, fv = 0;   // across the root, [0, 1]
    uint32_t root = 0;
    if (kind == Kind::Plane) {
        const double u = (p.x - origin[0]) / size, v = (p.z - origin[1]) / size;
        if (u < 0 || v < 0 || u >= rootsX || v >= rootsY) return false;
        const uint32_t rx = static_cast<uint32_t>(u), ry = static_cast<uint32_t>(v);
        root = ry * rootsX + rx;
        fu = u - rx;
        fv = v - ry;
    } else {
        const double ax = std::fabs(p.x), ay = std::fabs(p.y), az = std::fabs(p.z);
        const double m = std::max(ax, std::max(ay, az));
        if (!(m > 0)) return false;
        root = m == ax ? (p.x > 0 ? 0 : 1) : m == ay ? (p.y > 0 ? 2 : 3) : (p.z > 0 ? 4 : 5);
        // The face point, and (s, q) on the face from its frame (frame()).
        const Vec3d f = {p.x / m, p.y / m, p.z / m};
        const Frame r = frame({root, 0, 0, 0});
        const Vec3d d = sub(f, r.corner);
        fu = dot(d, r.du) / dot(r.du, r.du);
        fv = dot(d, r.dv) / dot(r.dv, r.dv);
    }
    const double n = std::ldexp(1.0, static_cast<int>(level));
    const double top = n - 1;
    out = {root, level, static_cast<uint32_t>(std::clamp(std::floor(fu * n), 0.0, top)),
           static_cast<uint32_t>(std::clamp(std::floor(fv * n), 0.0, top))};
    return true;
}

// ---------------------------------------------------------------------------
// TileTree

TileTree::TileTree(const Config& config) : config_(config) {
    if (config_.domain.kind == Domain::Kind::Plane) {
        // TileId::key() allocates 8 bits for root (max 256 roots).
        config_.domain.rootsX = std::clamp(config_.domain.rootsX, 1u, 256u);
        config_.domain.rootsY = std::clamp(config_.domain.rootsY, 1u, 256u / config_.domain.rootsX);
    }
    config_.maxLevel = std::min(config_.maxLevel, TileId::kMaxLevel);
    config_.capacity = std::max(config_.capacity, config_.domain.rootCount());
    clear();
}

void TileTree::clear() {
    nodes_.clear();
    freeNodes_.clear();
    index_.clear();
    wanted_.clear();
    pruneCursor_ = 0;
    prevDrawFrame_ = 0;
    lastDrawFrame_ = 0;
    slotNode_.assign(config_.capacity, -1);
    freeSlots_.clear();
    for (uint32_t s = config_.capacity; s-- > 0;) freeSlots_.push_back(s);   // slot 0 handed out first
    // The roots: nodes 0 to rootCount - 1, never pruned.
    for (uint32_t r = 0; r < config_.domain.rootCount(); ++r) makeNode({r, 0, 0, 0}, -1);
}

void TileTree::footprintOf(Node& n) const {
    n.center = config_.domain.point(n.id, 0.5, 0.5);
    n.normal = config_.domain.kind == Domain::Kind::Plane ? Vec3d{0, 1, 0}
                                                          : unit(sub(n.center, config_.domain.center));
    static constexpr double kSamples[8][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0.5, 0}, {0.5, 1}, {0, 0.5}, {1, 0.5}};
    n.radius = 0;
    n.sag = 0;
    for (const auto& s : kSamples) {
        const Vec3d d = sub(config_.domain.point(n.id, s[0], s[1]), n.center);
        n.radius = std::max(n.radius, length(d));
        n.sag = std::max(n.sag, -dot(d, n.normal));
    }
    n.cell = config_.domain.tileExtent(n.id) / std::max<uint32_t>(config_.tileSize, 1);
}

int32_t TileTree::find(const TileId& id) const {
    const auto it = index_.find(id.key());
    return it == index_.end() ? -1 : it->second;
}

int32_t TileTree::makeNode(const TileId& id, int32_t parent) {
    int32_t i;
    if (!freeNodes_.empty()) {
        i = freeNodes_.back();
        freeNodes_.pop_back();
        nodes_[i] = Node{};
    } else {
        i = static_cast<int32_t>(nodes_.size());
        nodes_.emplace_back();
    }
    Node& n = nodes_[i];
    n.id = id;
    n.parent = parent;
    n.live = true;
    footprintOf(n);
    resolve(n);
    index_.emplace(id.key(), i);
    return i;
}

int32_t TileTree::ensureChild(int32_t parent, uint32_t i) {
    if (const int32_t c = nodes_[parent].child[i]; c >= 0) return c;
    const int32_t c = makeNode(nodes_[parent].id.child(i), parent);   // may move nodes_
    nodes_[parent].child[i] = c;
    return c;
}

int32_t TileTree::ensure(const TileId& id) {
    if (id.root >= config_.domain.rootCount() || id.level > config_.maxLevel) return -1;
    const uint32_t dim = 1u << id.level;
    if (id.x >= dim || id.y >= dim) return -1;
    if (const int32_t i = find(id); i >= 0) return i;
    if (id.level == 0) return -1;
    const int32_t p = ensure(id.parent());
    if (p < 0) return -1;
    return ensureChild(p, quadrant(id));   // roots are always there
}

void TileTree::resolve(Node& n) const {
    n.range = n.hasOwn ? n.own
            : n.parent >= 0 ? nodes_[n.parent].range
                            : HeightRange{config_.minHeight, config_.maxHeight};
    n.detail = n.hasDetail ? n.ownDetail
             : n.parent >= 0 && nodes_[n.parent].detail >= 0 ? 0.5 * nodes_[n.parent].detail
                                                             : -1.0;
}

void TileTree::setDetail(const TileId& id, double d) {
    if (!(d >= 0)) return;   // NaN or negative: no report
    const int32_t i = ensure(id);
    if (i < 0) return;
    Node& n = nodes_[i];
    n.ownDetail = d;
    n.hasDetail = true;
    n.detail = d;
}

double TileTree::detail(const TileId& id) const {
    TileId t = id;
    int32_t i = find(t);
    double scale = 1;
    while (i < 0 && t.level > 0) {
        t = t.parent();
        i = find(t);
        scale *= 0.5;
    }
    for (; i >= 0; i = nodes_[i].parent, scale *= 0.5)
        if (nodes_[i].hasDetail) return nodes_[i].ownDetail * scale;
    return -1;
}

HeightRange TileTree::range(const TileId& id) const {
    TileId t = id;
    int32_t i = find(t);
    while (i < 0 && t.level > 0) {
        t = t.parent();
        i = find(t);
    }
    for (; i >= 0; i = nodes_[i].parent)
        if (nodes_[i].hasOwn) return nodes_[i].own;
    return {config_.minHeight, config_.maxHeight};
}

void TileTree::setRange(const TileId& id, HeightRange r) {
    if (!(r.lo <= r.hi)) return;   // NaN or inverted: not a range
    const int32_t i = ensure(id);
    if (i < 0) return;
    Node& n = nodes_[i];
    n.own = r;
    n.hasOwn = true;
    n.range = r;   // its descendants take it up as the next select reaches them
}

void TileTree::prune() {
    // A moving view leaves behind tiles nothing needs any more: a slice of
    // the nodes is swept each select once the tree holds a few capacities,
    // so no one select pays for all of them. A childless node that is not
    // wanted and holds no slot goes (and its range with it); its parent may
    // go on a later sweep.
    if (index_.size() <= 4 * static_cast<size_t>(config_.capacity)) return;
    const size_t total = nodes_.size();
    for (size_t k = 0; k < std::min<size_t>(total, 2048); ++k) {
        if (pruneCursor_ >= total) pruneCursor_ = 0;
        const int32_t i = static_cast<int32_t>(pruneCursor_++);
        Node& n = nodes_[i];
        if (!n.live || n.parent < 0 || wantedNow(n) || n.slot >= 0) continue;
        if (n.child[0] >= 0 || n.child[1] >= 0 || n.child[2] >= 0 || n.child[3] >= 0) continue;
        nodes_[n.parent].child[quadrant(n.id)] = -1;
        index_.erase(n.id.key());
        n.live = false;
        freeNodes_.push_back(i);
    }
}

Bounds TileTree::bounds(const Node& n, const HeightRange& r) const {
    const double h = std::max(std::abs(r.lo), std::abs(r.hi));
    // A plane's surface leaves its base square to it; a sphere's along each
    // point's own normal, which a sphere about the base center bounds at
    // radius + |h|.
    if (config_.domain.kind == Domain::Kind::Plane) return {n.center, std::sqrt(n.radius * n.radius + h * h)};
    return {n.center, n.radius + h};
}

Bounds TileTree::bounds(const TileId& id) const {
    if (const int32_t i = find(id); i >= 0) return bounds(nodes_[i], range(id));
    Node n;
    n.id = id;
    footprintOf(n);
    return bounds(n, range(id));
}

Bounds TileTree::tightBounds(const Node& n) const {
    const HeightRange& r = n.range;
    const double mid = 0.5 * (r.lo + r.hi), half = 0.5 * (r.hi - r.lo);
    const Vec3d c = {n.center.x + n.normal.x * mid, n.center.y + n.normal.y * mid, n.center.z + n.normal.z * mid};
    if (config_.domain.kind == Domain::Kind::Plane) return {c, std::sqrt(n.radius * n.radius + half * half)};
    // A base point b at height h sits at b + u_b h, u_b its own normal:
    // |b + u_b h - (c + n mid)| <= |b - c| + |h - mid| + |mid| |u_b - n|, and
    // |u_b - n| = |b - c| / radius on the sphere.
    return {c, n.radius * (1 + std::abs(mid) / config_.domain.radius) + half};
}

TileTree::Cull TileTree::cullFor(const View& view) const {
    Cull c;
    c.cx = 1 / std::sqrt(1 + view.tanHalfX * view.tanHalfX);
    c.cy = 1 / std::sqrt(1 + view.tanHalfY * view.tanHalfY);
    if (view.frustum && config_.domain.kind == Domain::Kind::CubeSphere) {
        c.r0 = std::max(config_.domain.radius + config_.minHeight, 0.0);
        const double d = length(sub(view.position, config_.domain.center));
        if (d > c.r0) {
            c.horizon = true;
            c.eyeReach = std::sqrt(d * d - c.r0 * c.r0);
        }
    }
    return c;
}

bool TileTree::visible(const Bounds& b, double top, const View& view, const Cull& cull) const {
    const Vec3d rel = sub(b.center, view.position);
    if (view.frustum) {
        const double z = dot(rel, view.forward);
        if (z < -b.radius) return false;
        // Each side plane through the eye, its normal's tangent-space form
        // scaled to unit length: a sphere beyond any of them is outside.
        const double x = std::abs(dot(rel, view.right)), y = std::abs(dot(rel, view.up));
        if ((x - z * view.tanHalfX) * cull.cx > b.radius) return false;
        if ((y - z * view.tanHalfY) * cull.cy > b.radius) return false;
    }
    if (cull.horizon) {
        // Beyond the horizon of the lowest surface (radius + minHeight): a
        // point h above it is seen no farther than the two tangent lengths
        // sqrt(d^2 - r0^2) + sqrt((r0 + h)^2 - r0^2), and no point of the tile
        // is more than its range's top above it.
        const double h = std::max(top - config_.minHeight, 0.0);
        const double reach = cull.eyeReach + std::sqrt(h * (2 * cull.r0 + h));
        if (length(rel) - b.radius > reach) return false;
    }
    return true;
}

double TileTree::error(const Node& n, const View& view, const Cull& cull, bool* seen) const {
    const Bounds b = tightBounds(n);
    // A focus the tile comes near: seen, and split down to the focus's cell
    // before anything the view wants (a capacity-bound cache gives the
    // focus its tiles first, and produces them first), its error raised
    // above any projection's. Coarser along a chain is still larger.
    bool focused = false;
    double focusError = 0;
    for (const View::Focus& f : view.focus) {
        if (length(sub(f.position, b.center)) - b.radius > f.radius) continue;
        focused = true;
        focusError = std::max(focusError, n.cell / std::max(f.cell, 1e-9));
    }
    if (focusError > 1.0) focusError += 1e12;
    *seen = visible(b, n.range.hi, view, cull);
    if (!*seen) {
        *seen = focused;
        return focusError;
    }
    // Two lower bounds on the distance to the tile, the larger kept: to its
    // bounding sphere, and to its slab (the base footprint's disc, extruded
    // over its height range along the base normal, the bottom lowered by the
    // base's own curvature). The sphere alone reads a camera within the
    // range's height of the base as touching every tile that near.
    const Vec3d rel = sub(view.position, n.center);
    const Vec3d& nn = n.normal;
    const double up = dot(rel, nn);
    const double across = length(sub(rel, {nn.x * up, nn.y * up, nn.z * up}));
    const double dh = std::max(across - n.radius, 0.0);
    const double bottom = n.range.lo - n.sag;
    const double dv = up > n.range.hi ? up - n.range.hi : (up < bottom ? bottom - up : 0.0);
    const double sphere = length(sub(view.position, b.center)) - b.radius;
    const double dist = std::max({sphere, std::sqrt(dh * dh + dv * dv), n.cell * 1e-3});
    const double cells = std::max(n.cell / dist * view.projScale / std::max(config_.pixelsPerCell, 1e-9), focusError);
    double err = cells;
    if (config_.pixelsPerDetail > 0 && n.detail >= 0) {
        err = std::max(cells, n.detail / dist * view.projScale / config_.pixelsPerDetail);
    }
    return std::isfinite(err) ? err : 0.0;
}

uint32_t TileTree::select(const View& view) {
    ++frame_;
    eye_ = view.position;
    wanted_.clear();
    open_.clear();
    // Split the largest-error tile first, while it projects too large and the
    // wanted tree (every tile in it holds a slot) still fits. A tile is
    // reached after its parent, so its range resolves from the parent's.
    // Only a tile that would split waits in the heap for its turn; one that
    // would not is a leaf whatever the order.
    const Cull cull = cullFor(view);
    auto cmp = [](const Open& a, const Open& b) { return a.error != b.error ? a.error < b.error : a.key > b.key; };
    auto offer = [&](int32_t i) {
        Node& n = nodes_[i];
        resolve(n);
        n.error = error(n, view, cull, &n.visible);
        n.leaf = true;
        n.lastWanted = frame_;
        wanted_.push_back(i);
        if (n.error > 1.0 && n.id.level < config_.maxLevel) {
            open_.push_back({n.error, n.id.key(), i});
            std::push_heap(open_.begin(), open_.end(), cmp);
        }
    };
    const uint32_t roots = config_.domain.rootCount();
    for (uint32_t r = 0; r < roots; ++r) offer(static_cast<int32_t>(r));
    uint32_t count = roots;
    while (!open_.empty() && count + 4 <= config_.capacity) {
        std::pop_heap(open_.begin(), open_.end(), cmp);
        const int32_t i = open_.back().node;
        open_.pop_back();
        nodes_[i].leaf = false;
        count += 4;
        for (uint32_t k = 0; k < 4; ++k) offer(ensureChild(i, k));
    }
    // Out of date and unwanted: evicted, unless a direct child is still
    // in-flight producing from this parent's slot. One being produced again
    // keeps its slot until it lands, and goes on a later select if still unwanted.
    auto hasInFlightChild = [&](const Node& p) {
        for (const int32_t c : p.child) {
            if (c >= 0 && (nodes_[c].state == State::Producing || nodes_[c].again)) return true;
        }
        return false;
    };
    uint32_t dropped = 0;
    if (generation_ > 0) {
        for (const int32_t v : slotNode_) {
            if (v < 0) continue;
            Node& n = nodes_[v];
            if (stale(n) && !n.again && !wantedNow(n) && !hasInFlightChild(n)) {
                evict(n);
                ++stats_.evicted;
                ++dropped;
            }
        }
    }
    prune();
    return dropped;
}

int32_t TileTree::slotOf(const TileId& id) const {
    const int32_t i = find(id);
    return i >= 0 && nodes_[i].state == State::Ready ? nodes_[i].slot : -1;
}

std::vector<Production> TileTree::readyTiles() const {
    std::vector<Production> out;
    for (const int32_t i : slotNode_) {
        if (i < 0 || nodes_[i].state != State::Ready) continue;
        const Node& n = nodes_[i];
        out.push_back({n.id, static_cast<uint32_t>(n.slot), -1});
    }
    return out;
}

void TileTree::evict(Node& n) {
    freeSlots_.push_back(static_cast<uint32_t>(n.slot));
    slotNode_[n.slot] = -1;
    n.slot = -1;
    n.state = State::Missing;
    n.again = false;
}

void TileTree::refresh() { ++generation_; }

void TileTree::refreshRegion(const Vec3d& center, double radius) {
    if (std::isnan(center.x) || std::isnan(center.y) || std::isnan(center.z) || std::isnan(radius)) {
        refresh();
        return;
    }
    if (radius < 0.0) return;
    // A refresh, with every tile clear of the region carried on to the new
    // generation as it stood: current stays current, out of date stays out
    // of date. A tile's descendants lie within its bounds, so a refreshed
    // tile's parent is refreshed too and is still produced before it.
    const uint64_t was = generation_++;
    for (Node& n : nodes_) {
        if (!n.live) continue;
        const Bounds b = bounds(n, n.range);
        const double dx = b.center.x - center.x, dy = b.center.y - center.y, dz = b.center.z - center.z;
        const double reach = b.radius + radius;
        if (dx * dx + dy * dy + dz * dz <= reach * reach) continue;
        if (n.gen == was) n.gen = generation_;
        if (n.takenGen == was) n.takenGen = generation_;
    }
}

uint32_t TileTree::stale() const {
    uint32_t n = 0;
    for (const int32_t i : wanted_)
        if (stale(nodes_[i])) ++n;
    return n;
}

bool TileTree::before(const Node& p) const {
    // A batch is produced at once (one dispatch over all of it), so a child
    // cannot read a parent beside it; an earlier batch runs first, and its
    // in-flight production must be for the current generation (else a child
    // would be marked up-to-date after refining from a stale parent).
    if (p.state == State::Producing || p.again) return p.batch != batch_ + 1 && p.takenGen == generation_;
    return p.state == State::Ready && p.gen == generation_;
}

std::vector<Production> TileTree::takeProductions(uint32_t n, double budget,
                                                  const std::function<double(uint32_t level)>& cost) {
    double spent = 0.0;
    bool full = false;
    auto afford = [&](const Node& m) {
        if (!cost) return true;
        const double c = cost(m.id.level);
        if (spent + c > budget) return !(full = true);
        spent += c;
        return true;
    };
    std::vector<int32_t> missing;
    for (const int32_t i : wanted_)
        if (nodes_[i].state == State::Missing) missing.push_back(i);
    // The largest projected error first: what is drawn most wrong, the
    // ground nearest the eye, refines before ground far off that a coarse
    // tile already draws nearly right. Siblings go together, ranked by their
    // parent's error: a parent draws in its children's place until all four
    // are ready, so one sibling left for last (culled, or far) would keep
    // the whole quad, and everything refined under it, at the parent. A
    // parent projects larger than its children, so along any chain the
    // parent still comes first (a child whose parent is not ready waits,
    // below).
    auto rank = [&](const Node& m) { return m.parent >= 0 ? nodes_[m.parent].error : m.error; };
    auto group = [&](const Node& m) { return m.parent >= 0 ? nodes_[m.parent].id.key() : m.id.key(); };
    std::sort(missing.begin(), missing.end(), [&](int32_t ia, int32_t ib) {
        const Node &a = nodes_[ia], &b = nodes_[ib];
        const double ra = rank(a), rb = rank(b);
        if (ra != rb) return ra > rb;
        if (a.id.level != b.id.level) return a.id.level < b.id.level;
        if (group(a) != group(b)) return group(a) < group(b);
        return a.id.key() < b.id.key();
    });
    // With no free slot, the ready tiles no view wants now give theirs: the
    // finest first, then the least recently wanted. Coarse tiles are few (a
    // level holds a quarter of the next), wanted again first (a turn, a
    // horizon's edge), and dearest to produce again (a cell of one stands
    // for the most ground), so keeping them costs little and losing them
    // brings a frame's worth of production back for one tile. Chosen once
    // for the batch.
    std::vector<int32_t> victims;
    size_t nextVictim = 0;
    bool victimsChosen = false;
    std::vector<Production> out;
    for (const int32_t i : missing) {
        if (out.size() >= n) break;
        Node& m = nodes_[i];
        int32_t parentSlot = -1;
        if (m.parent >= 0) {
            // Ready and up to date, or taken by an earlier batch.
            const Node& p = nodes_[m.parent];
            if (p.slot < 0 || !before(p)) continue;
            parentSlot = p.slot;
        }
        if (freeSlots_.empty()) {
            if (!victimsChosen) {
                victimsChosen = true;
                auto hasInFlightChild = [&](const Node& p) {
                    for (const int32_t c : p.child) {
                        if (c >= 0 && (nodes_[c].state == State::Producing || nodes_[c].again)) return true;
                    }
                    return false;
                };
                for (const int32_t v : slotNode_)
                    if (v >= 0 && nodes_[v].state == State::Ready && !nodes_[v].again &&
                        !wantedNow(nodes_[v]) && !hasInFlightChild(nodes_[v]))
                        victims.push_back(v);
                const size_t k = std::min<size_t>(victims.size(), n);
                std::partial_sort(victims.begin(), victims.begin() + k, victims.end(), [&](int32_t ia, int32_t ib) {
                    const Node &a = nodes_[ia], &b = nodes_[ib];
                    if (a.id.level != b.id.level) return a.id.level > b.id.level;
                    if (a.lastWanted != b.lastWanted) return a.lastWanted < b.lastWanted;
                    return a.id.key() < b.id.key();
                });
                victims.resize(k);
            }
            if (nextVictim >= victims.size()) break;
            if (!afford(m)) break;
            evict(nodes_[victims[nextVictim++]]);
            ++stats_.evicted;
        } else if (!afford(m)) {
            break;
        }
        m.slot = static_cast<int32_t>(freeSlots_.back());
        freeSlots_.pop_back();
        slotNode_[m.slot] = i;
        m.state = State::Producing;
        m.batch = batch_ + 1;
        m.takenGen = generation_;
        out.push_back({m.id, static_cast<uint32_t>(m.slot), parentSlot});
    }
    // Then the wanted tiles out of date, into their own slots, ranked as the
    // missing are: they draw, only from cells made for what has changed.
    if (out.size() < n && generation_ > 0 && !full) {
        std::vector<int32_t> stale;
        for (const int32_t i : wanted_)
            if (this->stale(nodes_[i]) && !nodes_[i].again) stale.push_back(i);
        std::sort(stale.begin(), stale.end(), [&](int32_t ia, int32_t ib) {
            const Node &a = nodes_[ia], &b = nodes_[ib];
            const double ra = rank(a), rb = rank(b);
            if (ra != rb) return ra > rb;
            if (a.id.level != b.id.level) return a.id.level < b.id.level;
            return a.id.key() < b.id.key();
        });
        for (const int32_t i : stale) {
            if (out.size() >= n) break;
            Node& m = nodes_[i];
            int32_t parentSlot = -1;
            if (m.parent >= 0) {
                const Node& p = nodes_[m.parent];
                if (p.slot < 0 || !before(p)) continue;
                parentSlot = p.slot;
            }
            if (!afford(m)) break;
            m.again = true;
            m.batch = batch_ + 1;
            m.takenGen = generation_;
            out.push_back({m.id, static_cast<uint32_t>(m.slot), parentSlot});
        }
    }
    if (!out.empty()) ++batch_;
    return out;
}

void TileTree::markReady(const TileId& id) {
    const int32_t i = find(id);
    if (i < 0) return;
    Node& m = nodes_[i];
    if (m.state == State::Producing) {
        m.state = State::Ready;
    } else if (m.state == State::Ready && m.again) {
        m.again = false;
    } else {
        return;
    }
    m.gen = m.takenGen;
    ++stats_.produced;
}

void TileTree::abandon(const TileId& id) {
    const int32_t i = find(id);
    if (i < 0) return;
    if (nodes_[i].again) {
        nodes_[i].again = false;   // still ready, its old cells still out of date
    } else if (nodes_[i].state == State::Producing) {
        evict(nodes_[i]);
    } else {
        return;
    }
    // A child taken after it was produced from what it never got.
    for (const int32_t c : nodes_[i].child)
        if (c >= 0 && (nodes_[c].state == State::Producing || nodes_[c].again)) abandon(nodes_[c].id);
}

uint32_t TileTree::pending() const {
    uint32_t n = 0;
    for (const int32_t i : wanted_)
        if (nodes_[i].state != State::Ready || stale(nodes_[i])) ++n;
    return n;
}

void TileTree::coverInto(int32_t node, std::vector<DrawTile>& out, bool& ok) const {
    const Node& n = nodes_[node];
    const bool wanted = wantedNow(n), ready = n.state == State::Ready;
    auto self = [&] {
        if (wanted && !n.visible) return;   // covered, but culled
        DrawTile d;
        d.id = n.id;
        d.slot = static_cast<uint32_t>(n.slot);
        d.parentSlot = n.parent >= 0 && nodes_[n.parent].state == State::Ready ? nodes_[n.parent].slot : -1;
        d.bounds = bounds(n, n.range);
        // A tile drawn for children not ready is past its own split; one
        // wanted as a leaf is as far from its parent's split (error 1) to
        // its own (its parent's error about 2, its own 1) as log2 of the
        // parent's error says.
        if (wanted && !n.leaf) d.blend = 1.0f;
        else if (n.parent >= 0 && wanted)
            d.blend = static_cast<float>(std::clamp(std::log2(std::max(nodes_[n.parent].error, 1e-9)), 0.0, 1.0));
        out.push_back(d);
    };
    if (!wanted || n.leaf) {
        ok = ready;
        if (ready) self();
        return;
    }
    const size_t mark = out.size();
    bool all = true;
    for (uint32_t i = 0; i < 4 && all; ++i) {
        if (n.child[i] < 0) all = false;
        else coverInto(n.child[i], out, all);
    }
    if (all) {
        ok = true;
        return;
    }
    out.resize(mark);
    ok = ready;
    if (ready) self();
}

std::vector<DrawTile> TileTree::drawSet() const {
    std::vector<DrawTile> out;
    out.reserve(wanted_.size());
    for (uint32_t r = 0; r < config_.domain.rootCount(); ++r) {
        bool ok = true;
        coverInto(static_cast<int32_t>(r), out, ok);
    }
    // Update temporal blend ramps ONLY on the finalized draw cover (never on
    // tentative child covers rolled back by out.resize(mark) inside coverInto).
    if (frame_ != lastDrawFrame_) {
        prevDrawFrame_ = lastDrawFrame_;
        lastDrawFrame_ = frame_;
    }
    const auto ramp = static_cast<uint64_t>(kBlendRampFrames);
    for (DrawTile& d : out) {
        const int32_t idx = find(d.id);
        if (idx < 0) continue;
        const Node& n = nodes_[idx];
        const bool wasShownPrev = (prevDrawFrame_ > 0 && n.shownLast == prevDrawFrame_) || n.shownLast == frame_;
        if (!wasShownPrev || n.shownFrom == 0) {
            bool merged = false;
            for (uint32_t i = 0; i < 4 && !merged; ++i)
                merged = n.child[i] >= 0 && prevDrawFrame_ > 0 && nodes_[n.child[i]].shownLast == prevDrawFrame_;
            n.shownFrom = merged && frame_ > ramp ? frame_ - ramp : frame_;
        }
        n.shownLast = frame_;
        if (n.parent >= 0 && nodes_[n.parent].state == State::Ready)
            d.blend = std::min(d.blend, static_cast<float>(frame_ - n.shownFrom) / kBlendRampFrames);
    }
    // Each edge's neighbour: the drawn tile holding a point just past the
    // edge's middle, when one coarser than the tile is (a coarser neighbour
    // spans the whole edge; a finer one meets it on its own vertices).
    // The tile holding the point at each coarser level is an ancestor of the
    // one holding it a level up from the tile's own (locate floors the same
    // root coordinate at every level), and a drawn tile is a node: the point
    // is located once, and the nodes over it are walked for a drawn one.
    std::vector<uint8_t> drawnNode(nodes_.size(), 0);
    for (const DrawTile& d : out)
        if (const int32_t i = find(d.id); i >= 0) drawnNode[i] = 1;
    const Domain& dom = config_.domain;
    for (DrawTile& d : out) {
        if (d.id.level == 0) continue;
        const Domain::Frame f = dom.frame(d.id);
        static constexpr double kPast = 1e-3;
        static constexpr double kEdge[4][2] = {{-kPast, 0.5}, {1 + kPast, 0.5}, {0.5, -kPast}, {0.5, 1 + kPast}};
        for (int e = 0; e < 4; ++e) {
            const double u = kEdge[e][0], v = kEdge[e][1];
            const Vec3d p = {f.corner.x + u * f.du.x + v * f.dv.x, f.corner.y + u * f.du.y + v * f.dv.y,
                             f.corner.z + u * f.du.z + v * f.dv.z};
            TileId t;
            if (!dom.locate(p, d.id.level - 1, t)) continue;
            int32_t i = find(t);
            while (i < 0 && t.level > 0) {
                t = t.parent();
                i = find(t);
            }
            for (; i >= 0; i = nodes_[i].parent) {
                if (!drawnNode[i]) continue;
                d.coarser[e] = static_cast<uint8_t>(std::min<uint32_t>(d.id.level - nodes_[i].id.level, 15));
                break;
            }
        }
    }
    std::vector<std::pair<double, uint32_t>> order(out.size());
    for (uint32_t i = 0; i < out.size(); ++i) {
        const Bounds& b = out[i].bounds;
        const double dx = b.center.x - eye_.x, dy = b.center.y - eye_.y, dz = b.center.z - eye_.z;
        const double d = std::sqrt(dx * dx + dy * dy + dz * dz) - b.radius;
        order[i] = {std::isfinite(d) ? d : std::numeric_limits<double>::max(), i};
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second < b.second;
    });
    std::vector<DrawTile> sorted;
    sorted.reserve(out.size());
    for (const auto& o : order) sorted.push_back(out[o.second]);
    return sorted;
}

} // namespace bro::tilecache
