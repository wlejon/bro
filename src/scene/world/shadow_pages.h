#pragma once
// Cached shadow pages: the paging
// policy, the CPU half, testable without a GPU (bro_shadow_pages_test). The
// GPU half draws what it plans (vulkan/shadow/pass_shadow.h), marks the
// pages each frame's pixels want (vulkan/shadow/pass_shadow_mark.h) and
// samples them (common/lighting.bk); the numbers they share are
// shaders/shadow/shadow_pages_layout.h's.
//
// Virtual maps. The sun's shadow is a clipmap (SP_MAX_LEVELS levels, level
// L's texel the finest texel times 2^L), each level a window of SP_WINDOW
// pages a side fixed in light space and snapped in whole pages about the
// eye: a camera move changes which pages are in the windows, never what a
// page holds, so a page drawn stays valid and its edges do not swim. Light
// space is the plane across the light (a, b) and the depth along it (c), in
// double, about an anchor: the eye where the clipmap was begun, its plane
// coordinates there kept from the clipmap before. A spot light's map and
// each of a point light's faces is a mip chain of SP_LOCAL_MIPS levels; a
// light that moves redraws its pages.
//
// The sun's turn. A page drawn under one direction is wrong under another
// everywhere at once, so pages are not redrawn one by one as the sun turns
// (each would show the new sun while its neighbours show the old). When the
// sun has turned sunTurn past the clipmap shown, or its casters outgrow its
// depth range, the next clipmap is begun (building()): a second set of
// levels in light space of the sun as it is then, marked by the marking
// pass, drawn by the world service from what the shown one leaves of the
// budget (its pages' error is under any shown page's), never sampled. When
// the pages it needs are drawn, as fine as asked, it is shown in one frame
// (after buildFrames as it is, but only where the shown one's range is
// outgrown or the sun is kTurnLate past it: shown with holes or coarse, every
// shadow blurred and sharpened again at each turn), the old one's pages freed: every shadow moves at once by the
// turn, as the sun moved, the lit surfaces easing across
// (vulkan/shadow/pass_shadow_history.h). A turn while one is built waits for
// it. While the sun turns steadily, frame after frame, fast enough to pass
// sunTurn within a few seconds (a day run past), the next begins as soon as
// the last is shown, not at sunTurn: steps a few frames apart, which the
// ease glides together, where steps of sunTurn surged and stalled. While it
// turns so fast that it would be kTurnLate past, the next one goes ahead of the shown one's
// refinement and is drawn as many levels coarser as lets it be whole in
// about ten frames (planNext): the shadows move softer, and sharpen once
// the sun rests.
//
// Pages. Each map's entries hold the page they stand for, its physical page
// in the pool (SP_STRIDE texels with its border) when it has one, whether it
// holds depth (drawn) and whether that depth is stale (dirty: a caster or
// the light moved since). The marking pass's requests, read back a frame or
// two late, name what the pixels need (needed); a needed page not drawn or
// dirty is a job for the world service (wants()), ranked by its error in
// pixels: what shows in its place is its coarsest drawn ancestor's depth
// (2^k pixels for an ancestor k levels up), a stale page's is a pixel's; a
// needed page with no needed ancestor is the top of its chain and required.
// A page the swaying casters draw into (a sun page past the sway level) is a
// job of another kind than one they do not, priced apart, since a dense
// stand of vegetation costs many times what only what stands still does.
// What a page costs is mostly its view's (its casters found, bound and
// transformed), so pages are offered in the order of blocks that share a
// view, and priced by it (ShadowPageWant::units).
// A view that needs more pages than the pool holds (a wide view of a large
// world) takes its levels a level coarser for a
// pixel (footprintScale()), and again while still short; finer once it
// needs few. (Else what found no physical page waited forever, its grants
// spent and undrawn every frame and every other producer's held back.)
// The world service's grants (grant()) are drawn the next frame, into
// physical pages from the free list, else the least recently needed, and
// sampled the frame they are drawn (copied into the pool ahead of the lit
// passes); a stale one keeps drawing until it is redrawn in place.
//
// What moves. A page holds what does not move. What moves is in no page of
// the sun's: it is drawn every frame into the sun's moving maps
// (planMoving), SP_MOVING_MAPS squares of movingSize texels, each a rect of
// a clipmap level's window snapped in whole texels about the eye, so they
// cover all about it whatever moves and wherever: three cascades of what
// moves (from the sway level, movingStep levels apart), multiplied into the
// cached shadow, one more fitted about what moves largest in view at the
// finest level that holds it and its pixels can show (fitMoving: at the sway
// level's texel a walking bird's feathers shadowed each other in blocks that
// crawled over it, and sprang fine as it came to rest), and one of what sways at the sway level (swayLevel(), its
// texel about swayTexel). What sways is out of the cached depth of the sway
// level and every finer one, and the lookups of those levels multiply in
// the swaying map (they are taken no finer than a level past the sway level
// outside it, so it covers every lookup that reads it); coarser, where its
// sway hides under the filter, it holds still in the cached depth. A local
// light's pages take what moves too: each page a moving caster's bounds
// touch, or touched the frame before, lacks it as it is now (addDynamic) and
// is drawn the frame it is needed: what moves alone, over the page's still
// depth. That is kept in a second page of the pool while something moves
// over the page (Entry::still): the page as it was before it came, or, where
// that had a mover in it already, drawn once for it (ShadowPart::Still, the
// page sampled as it was that one frame).
// When nothing moves over it any more the still depth is the page. (A deer
// walking by a fire redrew every stone and blade of grass the fire lights,
// each frame.) What a caster's change invalidates is the pages its bounds
// (padded by a page's border) touch (invalidate()).
//
// What a frame draws (plan()): rects of pages (views) cut from the pages it
// redraws, each map's covered exactly while the frame's SP_MAX_VIEWS allow,
// coarser blocks where they do not, packed into the scratch target: the
// pages required now (base pages, stale ones), then the world service's
// grants, which wait a frame where they do not fit; then the moving maps.

#include "scene/world/shadow_plan.h"

#include <bromath/aabb.h>
#include <bromath/mat.h>
#include <bromath/vec.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace bro::scene {

struct ShadowPagesConfig {
    float finestTexel = 1.0f / 1024.0f;   // the sun's level 0 texel (m)
    float steadyTurn = 0.0017f;           // radians it turns while the next one is drawn, where it turns on and on
    int levels = SP_MAX_LEVELS;           // the sun's clipmap levels
    int poolColumns = 80, poolRows = 80;  // the pool, pages a side (two clipmaps of a wide view)
    int staleNow = 128;                   // stale needed pages redrawn the frame they go stale, at most
    int scratchSize = 4096;               // the scratch target's side, texels
    float sunTurn = 0.0017f;              // radians the sun turns before the next clipmap is begun (~0.1 degree)
    int buildFrames = 90;                 // frames after which a next clipmap that is overdue is shown as it is
    // The sway level's texel (m): the moving maps start at the level with
    // about this texel, and the levels to it read the swaying map.
    float swayTexel = 0.016f;
    int movingSize = 2048;                // a moving map's side, texels
    int movingStep = 2;                   // levels between the cascades of what moves
};

/// The sun this frame.
struct ShadowSun {
    uint32_t lightId = 0;
    int lightIndex = 0;                   // in SceneRenderer::frameLights()
    bromath::Vec3 direction{0.0f, -1.0f, 0.0f};   // light -> scene
    bromath::AABB3 casters;               // every caster's bounds, cull margins in: where shadows can fall
    bromath::AABB3 depthCasters = bromath::aempty3();   // without the margins: the depth range (empty: casters)
    float bias = 0.0f, normalBias = 0.0f;
    float reach = 0.0f;                   // how far from the eye it shadows (m; 0 none)
};

/// A world-space f64 bounding box, invariant to shifts in `SceneGraph::cameraOrigin`.
struct ShadowWorldBox {
    double min[3] = {0.0, 0.0, 0.0};
    double max[3] = {0.0, 0.0, 0.0};
    bool empty = true;
};

/// A local light this frame: a spot (one face) or a point light (six).
struct ShadowLocal {
    uint32_t lightId = 0;
    int lightIndex = 0;
    int faces = 1;
    bromath::Mat4 viewProj[6];            // scene-space -> clip (bromath's), each face
    bromath::Mat4 relViewProj[6];         // relative to the frame's eye
    bromath::Mat4 rotProj[6];             // translation-free proj * lookAt(0, dir, up), for cameraOrigin-invariant cache checks
    double worldPos[3] = {0.0, 0.0, 0.0}; // absolute f64 world position
    bool hasWorldPos = false;
    float texelPerMetre = 0.0f;           // the finest mip's texel a metre from the light
    float zNear = 0.1f, zFar = 1.0f;
    float bias = 0.0f, normalBias = 0.0f;
};

/// A page the world service may draw (WorldJob's fields).
struct ShadowPageWant {
    uint64_t key = 0;
    float error = 0.0f;
    double size = 0.0;
    bool required = false;
    bool plants = false;   // the swaying casters draw into it (a sun page past the sway level): the dearer kind
    /// Its cost in its kind's units: a view of one page (shadowViewUnits):
    /// the first wanted of a block of pages the whole of it, the rest, drawn
    /// in the same view, kMorePage each.
    double units = 1.0;
    uint64_t order = 0;    // along a curve through the level's blocks: neighbours near each other
};

struct ShadowPagesStats {
    uint32_t needed = 0;        // pages the newest requests name
    uint32_t resident = 0;      // needed and sampled this frame
    uint32_t drawn = 0;         // pages the views redraw
    uint32_t wanted = 0;        // needed, not drawn or stale, left for later frames
    uint32_t evicted = 0;       // pages taken from another this frame
    uint32_t views = 0;         // views of pages
    uint32_t building = 0;      // the next clipmap's needed pages not drawn yet
    uint32_t leftOut = 0;       // lights that were to cast and found no maps left
};

class ShadowPages {
public:
    static constexpr double kTurnLate = 0.03;   // radians past the shown clipmap at which the sun's shadows look wrong

    ShadowPages();
    void configure(const ShadowPagesConfig& config);
    const ShadowPagesConfig& config() const { return config_; }

    /// A frame begins about `eye` at world origin `origin`: its plan's serial is the next.
    void beginFrame(const bromath::Vec3& eye, const std::array<double, 3>& origin = {0.0, 0.0, 0.0});
    /// This frame's shadowed lights: at most one sun, then local lights
    /// while the maps hold them (SP_MAX_MAPS less the sun's levels); false
    /// for a light there is no room for (it casts no shadow).
    void setSun(const ShadowSun& sun);
    bool addLocal(const ShadowLocal& local);
    /// The lights are set: a light not set this frame gives its pages back.
    void endLights();

    /// Convert between scene-relative f32 AABB3 and absolute f64 world bounds.
    ShadowWorldBox toWorldBox(const bromath::AABB3& box) const;
    bromath::AABB3 toSceneBox(const ShadowWorldBox& box) const;
    /// A caster changed inside `box` (scene-relative or absolute f64 world): the pages
    /// it touches are stale (from endLights() on, when the frame's maps are set: met
    /// before, it waits for them).
    void invalidate(const bromath::AABB3& box);
    void invalidateWorld(const ShadowWorldBox& box);
    void invalidateAll();
    /// The pages this frame's plan drew lack a caster (its pipeline was not
    /// in): redrawLacking() makes them stale.
    void drewLacking();
    /// Every page drawn lacking a caster since the last call is stale: a
    /// frame skipped nothing, so it would now be drawn whole.
    void redrawLacking();
    /// Something moves inside `box` this frame (drawn into the sun's moving
    /// cascades): the local maps' pages it touches, and those it touched last
    /// frame, which it may have left, are to be drawn with it as it is now.
    void addDynamic(const bromath::AABB3& box);
    /// Caster `id` has come to rest inside `box` and is back in the cached
    /// depth, which the pages it touches show only once they are redrawn:
    /// while any of them needed is still stale it is drawn into the moving
    /// cascades as well (settled() false), so its shadow is never in neither.
    void addSettling(uint32_t id, const bromath::AABB3& box);
    /// Whether the last plan found every needed page caster `id`'s settling
    /// box touches redrawn (it was not added, or nothing it touches waits).
    bool settled(uint32_t id) const;
    /// What the camera sees this frame (its frustum's bounds). Its base
    /// pages, which cover where a caster's shadow can fall in it (across the
    /// light, it and the casters overlap) at the sun's finest level spanning
    /// that in a few pages, and a local map's coarsest mip, are always
    /// needed and drawn the frame they are missing or stale, not left to the
    /// world service: a pixel whose own page waits (a cut, the first frame)
    /// shows them rather than no shadow.
    void setSeen(const bromath::AABB3& box);
    /// The sun's level whose texel is about ShadowPagesConfig::swayTexel:
    /// the swaying map's, read by it and every finer level.
    int swayLevel() const;

    /// The marking pass's requests for the plan `serial` named: a bit an
    /// entry (SP_LEVEL_ENTRIES a clipmap level, then the local maps', then
    /// the next clipmap's levels), set where a pixel needed the page.
    void request(uint64_t serial, std::span<const uint32_t> bits);

    /// The frame's plan: its maps and page table, and what it draws (the
    /// pages required now and the grants the world service made last frame,
    /// the moving maps).
    void plan(ShadowPlan& out);
    /// The pages wanted and not drawn this frame, for the world service.
    const std::vector<ShadowPageWant>& wants() const { return wants_; }
    /// The world service's grants of wants() (a call a kind of them, added
    /// together): drawn next frame.
    void grant(std::span<const uint64_t> keys);

    const ShadowPagesStats& stats() const { return stats_; }
    /// What a pixel's footprint is taken as, picking a level (the marking
    /// pass's and the lit shaders'): 1, or a power of two more while the
    /// view needs more pages than the pool holds, so it falls short a level
    /// coarser everywhere rather than its grants going undrawn.
    float footprintScale() const { return std::ldexp(1.0f, bias_); }
    /// Never finer than `levels` levels coarser than a pixel (the viewer's
    /// low shadow quality: a quarter of the near pages a level).
    /// The viewer's lower shadow qualities, 1 or more: as much farther the sun
    /// turns from one clipmap to the next while it turns on and on, and as
    /// many fewer stale pages (staleNow) are redrawn in one frame.
    void setThrift(float s) { thrift_ = s < 1.0f ? 1.0f : s; }
    void setLeastBias(int levels) { least_ = levels < 0 ? 0 : levels > kMaxBias ? kMaxBias : levels; }
    int entryCount() const { return static_cast<int>(entries_.size()); }
    uint64_t serial() const { return serial_; }

    // --- The paging's view, for tests and the stats ---
    /// The shown clipmap's (`next`: the one built) light-space plane
    /// coordinates (a, b) and depth (c) of `p`.
    void sunCoordinates(const bromath::Vec3& p, double& a, double& b, double& c, bool next = false) const;
    /// Clipmap level `level`'s window origin page (absolute).
    void window(int level, int64_t& x, int64_t& y) const;
    /// The page of `level` that holds the plane point (a, b).
    static int64_t pageOf(double coordinate, double pageSize);
    double pageSize(int level) const;
    /// The entry of the shown (`next`: the built) clipmap level `level`'s
    /// absolute page (x, y), -1 outside its window.
    int clipmapEntry(int level, int64_t x, int64_t y, bool next = false) const;
    /// A next clipmap is being built.
    bool building() const { return building_; }
    struct EntryView {
        int64_t x = 0, y = 0;
        int physical = -1;
        bool drawn = false, dirty = false, needed = false;
    };
    EntryView entry(int index) const;
    bool hasSun() const { return sun_.on; }

private:
    struct Entry {
        int64_t x = 0, y = 0;    // its page: a clipmap level's absolute plane page, a local mip's
        int32_t physical = -1;
        int32_t still = -1;      // a local page's kept still depth, while something moves over it
        uint64_t crossed = 0;    // the plan serial something last moved over it
        bool moved = false;      // what moves over it is not in it as it is now
        bool pure = false;       // it holds no mover
        uint64_t needed = 0;    // the newest plan serial whose requests named it
        uint64_t base = 0;       // the plan serial it was a base page of (setSeen)
        bool occupied = false;   // a clipmap slot: (x, y) is in its level's window
        bool drawn = false;
        bool dirty = false;
        bool fresh = false;      // first drawn this frame
        uint16_t waited = 0;     // frames running it was to be drawn and was not
    };
    struct Map {
        int kind = SP_KIND_CLIPMAP;
        int level = 0;           // clipmap level, or the local slot
        int first = 0;           // its entries
        int light = -1;
        uint32_t lightId = 0;
        int face = 0;
        bromath::Mat4 relViewProj, viewProj;
        float texel = 0.0f, texelPerMetre = 0.0f, zNear = 0.0f, zFar = 1.0f;
        bool ortho = true;
        float bias = 0.0f, normalBias = 0.0f;
        bool next = false;       // a level of the clipmap being built
    };
    struct Sun {
        bool on = false, had = false;
        uint32_t lightId = 0;
        int lightIndex = 0;
        double s[3] = {}, u[3] = {}, d[3] = {};   // the basis: across (a), up (-b), along (c)
        double anchor[3] = {};
        double offset[3] = {};                    // (a, b, c) at the anchor
        double zLo = 0.0, zHi = 0.0;              // the depth range (c)
        double casterRect[4] = {};                // the casters' (a0, a1, b0, b1) this frame
        bool haveRange = false;
        int64_t ox[SP_MAX_LEVELS] = {}, oy[SP_MAX_LEVELS] = {};
        bool haveWindows = false;
        float bias = 0.0f, normalBias = 0.0f, reach = 0.0f;
    };
    struct LocalSlot {
        bool used = false, seen = false;
        uint32_t lightId = 0;
        int face = 0;
        bromath::Mat4 viewProj;
        bromath::Mat4 rotProj;
        double worldPos[3] = {0.0, 0.0, 0.0};
        bool hasWorldPos = false;
    };
    static constexpr int kLocalSlots = SP_MAX_MAPS - SP_MAX_LEVELS;
    static constexpr double kBasePages = 4.0;   // the sun's base level spans what is seen in this many pages
    struct History {
        uint64_t serial = 0;
        int64_t ox[SP_MAX_LEVELS] = {}, oy[SP_MAX_LEVELS] = {};
        int64_t nx[SP_MAX_LEVELS] = {}, ny[SP_MAX_LEVELS] = {};   // the built clipmap's windows
        uint32_t localId[kLocalSlots] = {};
        int localFace[kLocalSlots] = {};
        bool sun = false;
        bool building = false;
        uint64_t shown = 0;      // shown_ then
    };
    struct Rect {
        int map, mip, x, y, w, h;
        ShadowPart part = ShadowPart::All;
        uint16_t waited = 0;     // its pages' longest wait
    };

    int localFirst(int slot) const { return config_.levels * SP_LEVEL_ENTRIES + slot * SP_LOCAL_ENTRIES; }
    /// The first entry of the shown clipmap (0) or the one built (past the
    /// local maps': the page table the lit shaders read ends before it).
    int clipFirst(bool next) const {
        return next ? config_.levels * SP_LEVEL_ENTRIES + kLocalSlots * SP_LOCAL_ENTRIES : 0;
    }
    bool isNext(int index) const { return index >= clipFirst(true); }
    const Sun& sunOf(bool next) const { return next ? next_ : sun_; }
    int mapOfEntry(int index, int& mip) const;
    float levelTexel(int level) const;
    static void sunPlane(const Sun& sun, const double p[3], double& a, double& b, double& c);
    void moveWindows(Sun& sun, int first);
    /// Begin `sun`'s light space along `d` about the eye, its plane
    /// coordinates there kept from `from`'s.
    void beginBasis(Sun& sun, const double d[3], const Sun* from) const;
    /// Fit `sun`'s depth range to the casters' `depthBox` (`box` where it is
    /// empty) and its casters' plane rect to `box`; true when a range it had
    /// must grow (grown only with `grow`).
    bool fitRange(Sun& sun, const bromath::AABB3& box, const bromath::AABB3& depthBox, bool grow) const;
    /// `sun`'s levels' maps, appended to maps_.
    void addLevelMaps(const Sun& sun, bool next);
    /// The built clipmap becomes the shown one, the shown one's pages freed.
    void show();
    void release(int index);
    void releaseMap(int first, int count);
    /// Calls f(entry) for each entry of each map whose page (padded by the
    /// border) `box` touches, the clipmap levels minLevel to maxLevel (the
    /// built clipmap's too with `next`).
    template <class F> void forPages(const bromath::AABB3& box, int minLevel, int maxLevel, bool next, F&& f);
    /// Calls f(map index, mip, pages[4]) with the pages (x0, x1, y0, y1) of
    /// each map forPages walks: a clipmap level's absolute plane pages (mip
    /// 0), a local map's mip's cells.
    template <class F> void forPageRects(const bromath::AABB3& box, int minLevel, int maxLevel, bool next, F&& f);
    /// The pages (x0, x1, y0, y1) of clipmap level map `m` the plane rect
    /// (padded by the border) touches; false when it misses the window.
    bool levelRect(const Map& m, const double rect[4], int64_t r[4]) const;
    /// `sun`'s plane rect (a0, a1, b0, b1) of `box` (scene-relative, shifted by `origin_`).
    void planeRect(const Sun& sun, const bromath::AABB3& box, double rect[4]) const;
    /// Calls f(entry) for each page of clipmap level map `m` the plane rect
    /// (padded by the border) touches.
    template <class F> void forLevelRect(const Map& m, const double rect[4], F&& f);
    /// The local maps' pages the frame's moving bounds touch are stale.
    void markDynamic();
    /// The settling casters whose pages are still stale: into unsettled_.
    void markSettling();
    /// The level and the middle (the sun's plane) of the map fitted to what
    /// moves largest in view: -1, nothing finer than the cascades to gain.
    int fitMoving(const ShadowPlan& plan, double& a, double& b);
    /// The sun's moving maps, and their views (appended).
    void planMoving(ShadowPlan& out);
    /// Flag the frame's base pages (setSeen).
    void markBase();
    bool neededNow(const Entry& e) const {
        return (e.needed != 0 && e.needed + 1 >= newestRequest_) || e.base == serial_;
    }
    /// Holds depth that is not as it would be drawn now.
    static bool stale(const Entry& e) { return e.dirty || e.moved; }
    int allocate();
    /// A physical page for entry `i` (kept from eviction while the frame
    /// allocates), -1 when there is none.
    int allocateFor(int i);
    void freePage(int32_t& page);
    /// How drawn page `i` that something moved over is drawn: Over its still
    /// depth, Still to have that, or All where the pool has no page for it.
    /// Nothing to draw (its still depth is the page again): false.
    bool overPart(int i, ShadowPart& part);
    void viewMatrix(const Map& m, const Rect& r, ShadowViewPlan& v) const;
    /// `v`'s matrices and size: map `m`'s (mip's) texels [x0, x1) x [y0, y1).
    void cropView(const Map& m, int mip, double x0, double y0, double x1, double y1, ShadowViewPlan& v) const;

    ShadowPagesConfig config_;
    std::vector<Entry> entries_;
    std::vector<int32_t> owner_;      // each physical page's entry (-1 free)
    std::vector<int32_t> free_;
    Sun sun_;                         // the clipmap shown
    Sun next_;                        // the one built (building_)
    bool building_ = false;
    bool outgrown_ = false;           // the shown one no longer holds every caster
    bool ready_ = false;              // the built one's needed pages are all drawn
    uint64_t begun_ = 0;              // the serial it was begun in
    uint64_t shown_ = 0;              // the clipmaps shown so far
    LocalSlot locals_[kLocalSlots];
    uint32_t leftOut_ = 0;      // this frame's lights addLocal had no maps for
    std::vector<Map> maps_;           // this frame's: the sun's levels, then local faces
    std::vector<ShadowWorldBox> dynamic_;   // this frame's moving bounds (addDynamic)
    std::vector<ShadowWorldBox> dynamicWas_;   // and last frame's: the pages it left
    std::vector<std::pair<uint32_t, bromath::AABB3>> settling_;   // this frame's (addSettling)
    int fitted_ = -1;                 // the level fitMoving last chose, kept while it does
    std::vector<uint32_t> unsettled_;   // those the last plan found pages still stale for
    std::vector<int> stalePages_;       // markSettling: the entries that are stale, in order
    std::vector<int32_t> touched_;    // entries flagged fresh since beginFrame
    std::vector<ShadowWorldBox> invalid_;   // invalidate()s met before endLights(), applied there
    std::vector<int32_t> drawnNow_;   // the entries the last plan drew
    std::vector<int32_t> lacking_;    // drawn lacking a caster (drewLacking)
    /// The built clipmap's wants (and whether it is ready), appended to wants_.
    void planNext();
    double turnNow_[3] = {};          // the sun's direction last set
    double turnRate_ = 0.0;           // radians a frame it turns by, smoothed
    int turning_ = 0;                 // frames in a row it has turned
    double behind_ = 0.0;             // radians the shown clipmap is behind it
    double drawRate_ = 8.0;           // pages the grants draw a frame, smoothed
    int coarser_ = 0;                 // levels coarser than asked the built clipmap is drawn
    bool lightsSet_ = false;
    bromath::AABB3 seen_ = bromath::aempty3();
    History history_[8];
    uint64_t serial_ = 0;
    static constexpr int kMaxBias = 4;
    static constexpr int kSteadyRun = 8;  // frames on end the sun has turned: it turns steadily
    static constexpr int kBiasHold = 8;   // frames
    static constexpr int kMaxSlow = 2;
    int bias_ = 0;
    float thrift_ = 1.0f;                 // setThrift
    static constexpr int kSpreadMost = 240;   // frames one clipmap's drawing is spread over at most
    int least_ = 0;                       // setLeastBias
    int slow_ = 0;                        // the least bias_ while the sun turns on: builds came late
    bool late_ = false;                   // the one built now did (or began late: a jump of the sun)
    int lates_ = 0;                       // how many did in a row
    int biasHeld_ = 0;
    uint64_t newestRequest_ = 0;      // the newest plan serial requests came back for
    bromath::Vec3 eye_{0.0f, 0.0f, 0.0f};
    std::array<double, 3> origin_{0.0, 0.0, 0.0};
    std::vector<uint64_t> granted_;
    std::vector<ShadowPageWant> wants_;
    ShadowPagesStats stats_;
};

/// The rects covering `grid`'s set cells (w x h, row-major), none wider or
/// taller than `maxSide`: each the row run from the first set cell left
/// grown down while every cell under it is set. With `block` > 1, the cells
/// are blocks of block x block (any set cell sets its block) and the rects
/// are in cells again, clipped to the grid.
void shadowCoverRects(const std::vector<uint8_t>& grid, int w, int h, int maxSide, int block,
                      std::vector<int>& out /* x, y, w, h each */);

}  // namespace bro::scene
