#pragma once
// What each shadow caster did since the last frame, for the cached shadow
// pages (shadow_pages.h): a caster that does not move is in the pages'
// cached depth, and its change invalidates the pages its bounds touch; one
// that moves is drawn every frame over that depth instead.
//
// A caster moves when it is told to (skinned, a vertex chunk, swaying
// vegetation: alwaysMoving) or when its change generation moved last frame;
// it holds still again after kSettleFrames frames without a change (twice
// that each time it moves again soon after it rested, to kMaxSettleFrames:
// what is updated in bursts stays moving). Going from still to moving takes
// it out of the cached depth (its old bounds' pages are redrawn without it;
// it is in the sun's moving cascades from that frame), coming to rest puts
// it back (its bounds' pages are redrawn with it, and it stays in the
// cascades until none of them needed is stale: a page waits frames for its
// turn, and a shadow in neither would wink out), and a still caster that
// appears or goes redraws the pages it touches.
//
// An edit is not a move: a change of a still caster's edit generation (a
// still vertex hook's buffer or uniform bound again: a city's buildings
// placed from one buffer of records, a few of them taken down) redraws the
// pages its bounds touch with it still in them, the old depth shown until
// each is redrawn. Taking a caster the size of a city out of the cached
// depth for an edit would leave its shadow to the moving cascades, which
// cover the eye's surroundings, not such a view: its shadows would drop out
// until it settled. Edits on
// kEditRun frames running are a move after all (a hook placed from a
// uniform set every frame).

#include "scene/world/shadow_pages.h"

#include <bromath/aabb.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

namespace bro::scene {

class ShadowCasters {
public:
    static constexpr int kSettleFrames = 8;
    static constexpr int kMaxSettleFrames = 256;
    static constexpr int kFadeFrames = 24;   // the cached pages' shadow has eased in by then
    static constexpr int kEditRun = 4;

    void begin() {
        ++frame_;
        redrawn_.clear();
    }
    /// Caster `id` this frame: its change generation, edit generation and
    /// world bounds. True when it moves (drawn into the moving cascades).
    /// One that holds still but `sways` (vegetation in a wind) is out of the
    /// cached depth of the sway level and finer and in the swaying map, so a
    /// turn of the wind to or from a calm redraws the pages it touches.
    /// `editBoxes`, where the edits since the last frame changed what it
    /// casts (world space; SceneNode::addEditBoxes): an edit so bounded
    /// redraws the pages those touch, not all of its bounds', and edits so
    /// bounded every frame are not a move (a city's buildings taken down a
    /// few at a time redrew the whole city's pages at each).
    /// `parts`, where within its bounds it is (a few instances far apart):
    /// as it moves, a local light's pages that only its bounds touch hold.
    bool caster(uint32_t id, uint64_t generation, uint64_t edits, const bromath::AABB3& bounds, bool alwaysMoving,
                ShadowPages& pages, bool sways = false, std::span<const bromath::AABB3> editBoxes = {},
                std::span<const bromath::AABB3> parts = {}) {
        auto [it, added] = states_.try_emplace(id);
        State& s = it->second;
        bool redrew = false;
        const auto redraw = [&](const bromath::AABB3& box) {
            pages.invalidate(box);
            redrew = true;
        };
        const auto redrawWorld = [&](const ShadowWorldBox& box) {
            pages.invalidateWorld(box);
            redrew = true;
        };
        const bool edited = !added && edits != s.edits;
        const bool boxed = edited && !editBoxes.empty();
        s.editRun = edited && !boxed ? (s.editFrame + 1 == frame_ ? s.editRun + 1 : 1) : 0;
        if (edited && !boxed) s.editFrame = frame_;
        if (added) {
            s.moving = alwaysMoving;
            if (!alwaysMoving) redraw(bounds);
        } else if (alwaysMoving || generation != s.generation || s.editRun >= kEditRun) {
            if (!s.moving) {
                redrawWorld(s.bounds);
                // Moved again soon after it came to rest (instances a worker
                // sends when it can, a pause between steps): it waits twice
                // as long to rest next time, or its pages are redrawn into
                // the cached depth and out again at every pause. One that
                // stayed at rest a good while waits kSettleFrames again.
                s.settleFrames = s.restFrame != 0 && frame_ - s.restFrame <= static_cast<uint64_t>(4 * s.settleFrames)
                                     ? std::min(2 * s.settleFrames, kMaxSettleFrames)
                                     : kSettleFrames;
            }
            s.moving = true;
            s.still = 0;
            s.settling = false;
        } else if (s.moving && !edited && ++s.still >= s.settleFrames) {
            s.moving = false;
            s.restFrame = frame_;
            redraw(bounds);
            s.settling = true;
            s.settlingSeen = false;
        } else if (s.moving && edited) {
            s.still = 0;
        } else if (boxed) {
            // In place, where it says it changed.
            // (An empty box: the edit changed nothing it casts.)
            for (const bromath::AABB3& b : editBoxes)
                if (!bromath::aisEmpty(b)) redraw(b);
        } else if (edited) {
            // In place: the pages it touched and touches, with it in them.
            redrawWorld(s.bounds);
            redraw(bounds);
        }
        if (!added && !s.moving && sways != s.sways) redraw(bounds);
        if (redrew) redrawn_.push_back(id);
        s.generation = generation;
        s.edits = edits;
        s.bounds = pages.toWorldBox(bounds);
        s.sways = sways;
        s.frame = frame_;
        if (s.moving && parts.empty()) pages.addDynamic(bounds);
        if (s.moving)
            for (const bromath::AABB3& part : parts) pages.addDynamic(part);
        // Come to rest: in the moving cascades still until the pages it is
        // back in are redrawn with it (the last plan's word, once it has had
        // one).
        if (!s.moving && s.settling) {
            // (And while the pages' shadow fades in: vulkan/shadow/pass_shadow_history.h.)
            if (!s.settlingSeen || !pages.settled(id)) s.settledFor = 0;
            if (s.settlingSeen && ++s.settledFor > kFadeFrames) {
                s.settling = false;
            } else {
                pages.addSettling(id, bounds);
                s.settlingSeen = true;
            }
        }
        return s.moving;
    }
    /// Caster `id` this frame, one that never moves out of the cached depth
    /// (the plants, whose sway the swaying map carries near the eye):
    /// its change redraws the pages its old and new bounds touch, or, when
    /// it knows what changed since the generation it was last seen with
    /// (`changes`, given that generation: its cells come and go), the pages
    /// those boxes touch.
    using Changes = std::function<bool(uint64_t since, std::vector<bromath::AABB3>& boxes)>;
    void still(uint32_t id, uint64_t generation, const bromath::AABB3& bounds, ShadowPages& pages,
               const Changes& changes = {}) {
        auto [it, added] = states_.try_emplace(id);
        State& s = it->second;
        std::vector<bromath::AABB3> boxes;
        if (added) {
            pages.invalidate(bounds);
        } else if (generation != s.generation && changes && changes(s.generation, boxes)) {
            for (const bromath::AABB3& b : boxes) pages.invalidate(b);
        } else if (generation != s.generation) {
            pages.invalidateWorld(s.bounds);
            pages.invalidate(bounds);
        }
        s.generation = generation;
        s.bounds = pages.toWorldBox(bounds);
        s.moving = false;
        s.frame = frame_;
    }
    /// The frame's casters are in: those gone take their depth with them.
    /// One that moved is in no cached page: it is remembered while it is
    /// gone a while (a set of instances empty between the worker's frames),
    /// so it comes back moving, not as a still caster drawn into every page
    /// it touches and out again.
    void end(ShadowPages& pages) {
        for (auto it = states_.begin(); it != states_.end();) {
            const State& s = it->second;
            if (s.frame == frame_ || (s.moving && frame_ - s.frame < static_cast<uint64_t>(kMaxSettleFrames))) {
                ++it;
                continue;
            }
            if (!s.moving) {
                pages.invalidateWorld(s.bounds);
                redrawn_.push_back(it->first);
            }
            it = states_.erase(it);
        }
    }
    /// The casters whose change this frame (moved, came to rest, edited,
    /// appeared still or went) made the pages they touch stale.
    const std::vector<uint32_t>& redrawn() const { return redrawn_; }
    bool moving(uint32_t id) const {
        const auto it = states_.find(id);
        return it != states_.end() && it->second.moving;
    }
    /// At rest and back in the cached depth, and drawn into the moving
    /// cascades too until its pages are redrawn with it (ShadowMotion::Settling).
    bool settling(uint32_t id) const {
        const auto it = states_.find(id);
        return it != states_.end() && !it->second.moving && it->second.settling;
    }
    void clear() { states_.clear(); }

private:
    struct State {
        uint64_t generation = 0;
        ShadowWorldBox bounds;
        bool moving = false;
        bool sways = false;
        bool settling = false;       // come to rest, its pages not all redrawn with it yet
        bool settlingSeen = false;   // and a plan has looked since
        int settledFor = 0;          // frames since every page was redrawn with it
        int still = 0;
        int settleFrames = kSettleFrames;   // frames still before it rests (grows while it moves again soon)
        uint64_t restFrame = 0;             // the frame it last came to rest
        uint64_t frame = 0;
        uint64_t edits = 0;
        uint64_t editFrame = 0;   // the frame of its last edit
        int editRun = 0;          // frames running with an edit, to this one
    };
    std::unordered_map<uint32_t, State> states_;
    std::vector<uint32_t> redrawn_;   // redrawn(), this frame's
    uint64_t frame_ = 0;
};

}  // namespace bro::scene
