#pragma once

// One frame's shadow plan: the virtual maps every shadowed light samples
// (the sun's clipmap levels, a spot's map, a point light's six faces), the
// page table that finds each map's resident pages in the physical pool, and
// what the frame draws: the rects of pages it redraws (views), each into the
// scratch target, the copies between the scratch and the pool, and the sun's
// moving maps, drawn every frame with what moves and sways. Built by
// SceneRenderer's planner (scene_renderer_shadow.cpp) over the paging policy
// (world/shadow_pages.h); drawn by the Vulkan shadow pass
// (vulkan/shadow/pass_shadow.h), marked by the marking pass
// (vulkan/shadow/pass_shadow_mark.h) and sampled by every lit shader
// (common/lighting.bk).

#include "scene/vulkan/shaders/shadow/shadow_pages_layout.h"

#include <bromath/frustum.h>
#include <bromath/mat.h>
#include <bromath/vec.h>

#include <cstdint>
#include <vector>

namespace bro::scene {

class LightNode;

/// A virtual map as sampled this frame.
struct ShadowMapPlan {
    /// Positions relative to ShadowPlan::origin -> clip (bromath's y-up
    /// convention, [0,1] depth, never reversed) over the whole map: a
    /// clipmap level's window, a local map's face. Vulkan's clip of it is
    /// the map's (u, v, depth) once its x, y are taken to [0, 1].
    bromath::Mat4 relViewProj;
    bromath::Mat4 viewProj;      // the same for absolute positions (culling)
    int kind = SP_KIND_CLIPMAP;
    int light = -1;              // index in SceneRenderer::frameLights()
    int level = 0;               // a clipmap level's
    int firstEntry = 0;          // its run of the page table
    int originX = 0, originY = 0;   // a clipmap window's origin page, mod SP_WINDOW
    float texel = 0.0f;          // world size of a texel: a clipmap level's (m)
    float texelPerMetre = 0.0f;  // a local map's finest mip's, a metre from the light
    float zNear = 0.0f, zFar = 1.0f;
    bool ortho = true;
    float bias = 0.0f;           // the light's constant depth bias
    float normalBias = 0.0f;     // the light's normal offset (m)
};

/// Which of the swaying plants a sun view draws: the moving map of what
/// sways takes them (Swaying), the cached pages past the sway level take
/// them as they stand (All), where their sway hides under the filter, and
/// the cached pages of the sway level and finer none (the lit shaders read
/// the swaying map over those). A local light's pages take them as they
/// stand.
enum class ShadowPlants : uint8_t { None, Swaying, All };

/// What a view draws: a rect of a map's pages (into the scratch target,
/// copied into the pool), or one of the sun's moving maps (into the moving
/// atlas, sampled there): what sways, or a cascade of what moves.
enum class ShadowViewKind : uint8_t { Pages, Sway, Moving };

/// Which of its casters a view of a local light's pages draws: all of them;
/// those that hold still alone (a page's kept still depth); or what moves
/// alone, over that depth copied in (ShadowPlan::copyIn).
enum class ShadowPart : uint8_t { All, Still, Over };

/// A view drawn this frame: a rect of a map's pages and their border, or a
/// moving map.
struct ShadowViewPlan {
    int map = 0;
    int mip = 0;                 // a local map's mip
    int x = 0, y = 0, w = 0, h = 0;   // pages, in the map's (mip's) grid of (u, v) (a moving map's: texels)
    ShadowViewKind kind = ShadowViewKind::Pages;
    bool sun = false;            // of the sun's clipmap (not a local light's map)
    ShadowPlants plants = ShadowPlants::None;   // the swaying plants' casters that go in
    ShadowPart part = ShadowPart::All;          // a local light's pages': what goes in
    int scratchX = 0, scratchY = 0;   // the rect's first texel in its target (the scratch target, the moving atlas)
    int texelsW = 0, texelsH = 0;     // its size
    bromath::Mat4 relViewProj;   // relative to ShadowPlan::origin, cropped to the bordered rect
    bromath::Frustum frustum;    // of the absolute view-projection: caster culling
    float texel = 0.0f;          // an ortho view's texel (m)
    float texelPerMetre = 0.0f;  // a perspective view's, a metre from the light
    bool ortho = true;
};

/// How a caster casts: still (in the pages' cached depth), moving (in the
/// sun's moving cascades, drawn every frame; into the local lights' pages it
/// touches each frame it moves, over their kept still depth), swaying (in the sun's moving
/// map of what sways, which the sway level and finer read, and the cached
/// depth of the coarser levels, where its sway hides under the filter),
/// settling (come to rest and back in the cached depth, and in the moving
/// cascades too until the pages it is back in are redrawn with it).
enum class ShadowMotion : uint8_t { Still, Moving, Swaying, Settling };

/// Which part of a caster's sun shadow it casts (MeshNode::shadowRange): All;
/// Near, the moving map of what sways alone (as swaying vegetation does, in
/// any wind), so its coming and going redraws no cached page; Far, the
/// cached pages past the sway level alone. A plant drawn in detail near the
/// eye casts Near and a stable stand-in for it Far: the shadow sways where
/// it shows and is cached where it does not, and the detailed plant's
/// levels of detail come and go without redrawing the cache. A local
/// light's pages take Near, not Far.
enum class ShadowRange : uint8_t { All, Near, Far };

/// Whether a caster of `motion` and `range` draws into view `v`.
inline bool shadowCastsInto(const ShadowViewPlan& v, ShadowMotion motion, ShadowRange range) {
    switch (v.kind) {
    case ShadowViewKind::Moving:
        return range == ShadowRange::All && (motion == ShadowMotion::Moving || motion == ShadowMotion::Settling);
    case ShadowViewKind::Sway: return range == ShadowRange::Near || (range == ShadowRange::All && motion == ShadowMotion::Swaying);
    case ShadowViewKind::Pages: break;
    }
    // A local light's pages: all but the far stand-ins, or the part of them
    // the view is of.
    if (!v.sun)
        return range != ShadowRange::Far &&
               (v.part == ShadowPart::All || (v.part == ShadowPart::Over) == (motion == ShadowMotion::Moving));
    switch (range) {
    case ShadowRange::Near: return false;
    case ShadowRange::Far: return v.plants == ShadowPlants::All;
    case ShadowRange::All: break;
    }
    switch (motion) {
    case ShadowMotion::Still:
    case ShadowMotion::Settling: return true;
    case ShadowMotion::Moving: return false;
    case ShadowMotion::Swaying: return v.plants == ShadowPlants::All;
    }
    return false;
}

/// One of the sun's moving maps this frame: a square of the moving atlas
/// over a rect of clipmap level `level`'s window, snapped in whole texels.
struct ShadowMovingMap {
    int level = -1;              // -1: none this frame
    int view = -1;               // its view in ShadowPlan::views
    int originX = 0, originY = 0;   // its first texel in the level's window (texels)
    int atlasX = 0, atlasY = 0;  // and in the atlas
};

/// A page redrawn this frame, copied from the scratch target into the pool,
/// SP_STRIDE texels square (the page and its border).
struct ShadowPageCopy {
    int scratchX = 0, scratchY = 0;   // the bordered page's first texel in the scratch target
    int physical = 0;                 // its page in the pool
    bool plants = false;              // drawn in a view every plant draws into (its job's kind)
};

struct ShadowPlan {
    static constexpr int kMaxLights = 32;

    bromath::Vec3 origin{0.0f, 0.0f, 0.0f};   // the camera eye relViewProj is relative to
    uint64_t serial = 0;         // the plan's (a marking pass's requests name it)
    int pcfTaps = 3;             // receiver PCF grid side: 1, 3 or 5

    int mapCount = 0;
    ShadowMapPlan maps[SP_MAX_MAPS];
    // Per light, indexed like SceneRenderer::frameLights(): its first map
    // (-1 when unshadowed), how many (the sun's levels, a point's 6 faces),
    // and how far from the eye its shadow reaches (m; 0 none).
    int lightMap[kMaxLights] = {};
    int lightMapCount[kMaxLights] = {};
    float lightReach[kMaxLights] = {};
    // The sun's next clipmap while it is built (ShadowPages::building()):
    // its levels, marked and drawn, not sampled until it is shown.
    int nextCount = 0;
    ShadowMapPlan next[SP_MAX_LEVELS];
    float finestTexel = 0.0f;    // the sun's level 0 texel (m)
    int levels = 0;              // the sun's clipmap levels
    int swayLevel = 0;           // the levels to it read the moving map of what sways (ShadowPages::swayLevel)
    // Something casts into the swaying map this frame (a swaying plant, a
    // near-range caster): the sway level and finer lack its shadow outside
    // the map, so a lookup there is taken no finer than a level past it.
    bool swaying = false;
    // A screen pixel's footprint, which picks the level (or mip) a surface
    // samples and the marking pass marks: metres a pixel a metre from the
    // eye (a perspective camera), or metres a pixel (an orthographic one).
    float pixelAngle = 0.0f, orthoPixel = 0.0f;

    // The page table, a word an entry (a sampled map's run each): its cached
    // page (SP_RESIDENT | physical), and the pool's size in pages. The
    // entries the marking pass may name run on past it (the next clipmap's).
    std::vector<uint32_t> table;
    int entryCount = 0;
    int poolColumns = 0, poolRows = 0;
    int scratchSize = 0;         // the scratch target's side, texels

    // The sun's moving maps: [0] what sways, [1] fitted to what moves
    // most in view (level -1: nothing to fit), then the cascades of what
    // moves, finest first; each movingSize texels a side in an atlas of
    // SP_MOVING_COLUMNS x SP_MOVING_ROWS of them (0: none this frame).
    int movingSize = 0;
    ShadowMovingMap moving[SP_MOVING_MAPS];

    // What the frame draws: the views of pages, whose pages are copied out
    // to the pool (copyOut), then the moving maps'.
    int viewCount = 0;
    ShadowViewPlan views[SP_MAX_VIEWS + SP_MOVING_MAPS];
    std::vector<ShadowPageCopy> copyOut;
    // The still depth what moves is drawn over, from the pool into the
    // scratch target before the views are drawn (ShadowPart::Over).
    std::vector<ShadowPageCopy> copyIn;
    uint32_t staticPages = 0;    // pages the static views redraw (the world service's jobs)
    uint32_t plantPages = 0;     // of them, in views every plant draws into (ShadowPlants::All)
    double stillUnits = 0.0;     // the others' views' cost (shadowViewUnits, summed)
    double plantUnits = 0.0;     // and theirs

    bool any() const { return mapCount > 0; }
};

/// What a view of `pages` pages costs, in views of one: its casters are
/// found, bound and transformed once however many pages it holds.
inline constexpr double kMorePage = 0.2;
inline double shadowViewUnits(int pages) { return pages > 0 ? 1.0 + kMorePage * (pages - 1) : 0.0; }

}  // namespace bro::scene
