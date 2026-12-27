// ShadowCasters (scene/world/shadow_casters.h): the casters' still and moving
// states, and the loads that price a plants page.

#include "scene/tests/shadow_check.h"
#include "scene/world/shadow_casters.h"

#include <cmath>
#include <vector>

using namespace bro::scene;
using bromath::Vec3;

void testCasters() {
    ShadowPagesConfig c;
    c.staleNow = 0;   // (the redraws left to the world service, so they show)
    ShadowPages p;
    p.configure(c);
    ShadowPlan plan;
    ShadowCasters casters;
    const Vec3 eye{0.0f, 1.0f, 0.0f};
    frame(p, plan, eye, {});
    const int e = entryAt(p, eye, 3);
    frame(p, plan, eye, {e});
    frame(p, plan, eye, {e});
    const bromath::AABB3 box{{-0.3f, 0.0f, -0.3f}, {0.3f, 1.0f, 0.3f}};
    uint64_t edits = 0;
    const auto step = [&](uint64_t gen, bool always) {
        p.beginFrame(eye);
        p.setSun(downSun());
        p.endLights();
        casters.begin();
        const bool moving = casters.caster(5, gen, edits, box, always, p);
        casters.end(p);
        p.request(p.serial(), bitsOf(p, {e}));
        p.plan(plan);
        std::vector<uint64_t> keys;
        for (const ShadowPageWant& x : p.wants()) keys.push_back(x.key);
        p.grant(keys);
        return moving;
    };
    check(!step(1, false) && p.entry(e).dirty, "a still caster that appears redraws the pages it touches");
    // (A good while at rest: its next rest waits kSettleFrames again.)
    for (int i = 0; i < 4 * ShadowCasters::kSettleFrames + 1; ++i) step(1, false);
    check(!p.entry(e).dirty, "and they are redrawn");
    check(step(2, false) && p.entry(e).dirty, "a change moves it: out of the cached depth");
    bool moving = true;
    int frames = 0;
    while (moving && frames < 20) {
        moving = step(2, false);
        ++frames;
    }
    check(frames == ShadowCasters::kSettleFrames && p.entry(e).dirty, "still for a while, it rests: back in the depth");
    check(!p.settled(5), "and in the moving cascades still while its page is stale (its shadow in neither would wink out)");
    {
        ShadowViewPlan cached, cascade;
        cached.sun = true;
        cascade.kind = ShadowViewKind::Moving;
        check(casters.settling(5) && shadowCastsInto(cached, ShadowMotion::Settling, ShadowRange::All) &&
                  shadowCastsInto(cascade, ShadowMotion::Settling, ShadowRange::All),
              "settling, it is drawn into the cached pages and the cascades both");
    }
    step(2, false);
    check(!p.entry(e).dirty, "and its pages are redrawn with it");
    step(2, false);
    step(2, false);
    check(casters.settling(5), "in the cascades until the lit surfaces have eased into them");
    for (int i = 0; i < ShadowCasters::kFadeFrames; ++i) step(2, false);
    check(p.settled(5) && !casters.settling(5), "out of the cascades once they have");
    // An edit (a still hook's buffer bound again) redraws in place.
    ++edits;
    check(!step(2, false) && p.entry(e).dirty, "an edit is not a move: its pages are redrawn with it in them");
    step(2, false);
    check(!p.entry(e).dirty, "and they are redrawn");
    bool moved = false;
    for (int i = 0; i < ShadowCasters::kEditRun; ++i) {
        ++edits;
        moved = step(2, false);
    }
    check(moved, "edits every frame are a move");
    for (int i = 0; i < ShadowCasters::kMaxSettleFrames + 1 && casters.moving(5); ++i) step(2, false);
    for (int i = 0; i < 4; ++i) step(2, false);
    // Edits that say where they changed it redraw only the pages there, and
    // every frame are not a move.
    {
        const bromath::AABB3 far{{50.0f, 0.0f, 50.0f}, {51.0f, 1.0f, 51.0f}};
        const auto boxedStep = [&](const bromath::AABB3& at) {
            ++edits;
            p.beginFrame(eye);
            p.setSun(downSun());
            p.endLights();
            casters.begin();
            const bool mv = casters.caster(5, 2, edits, box, false, p, false, std::span<const bromath::AABB3>(&at, 1));
            casters.end(p);
            p.request(p.serial(), bitsOf(p, {e}));
            p.plan(plan);
            std::vector<uint64_t> keys;
            for (const ShadowPageWant& x : p.wants()) keys.push_back(x.key);
            p.grant(keys);
            return mv;
        };
        check(!casters.moving(5) && !p.entry(e).dirty, "(at rest, its pages drawn)");
        bool anyMove = false, anyDirty = false;
        for (int i = 0; i < 2 * ShadowCasters::kEditRun; ++i) {
            anyMove |= boxedStep(far);
            anyDirty |= p.entry(e).dirty;
        }
        check(!anyMove && !anyDirty, "edits bounded away from a page leave it, and every frame are not a move");
        check(!boxedStep(box) && p.entry(e).dirty, "an edit bounded over a page redraws it");
    }
    for (int i = 0; i < ShadowCasters::kMaxSettleFrames + 1 && casters.moving(5); ++i) step(2, false);
    check(!casters.moving(5), "and it rests again when they stop");
    check(step(2, true), "a caster told to move moves");
    // Gone: a still caster's pages are redrawn without it.
    for (int i = 0; i < ShadowCasters::kMaxSettleFrames + 2 && (casters.moving(5) || casters.settling(5)); ++i)
        step(2, false);
    p.beginFrame(eye);
    p.setSun(downSun());
    p.endLights();
    casters.begin();
    casters.end(p);
    check(p.entry(e).dirty && !casters.moving(5), "a still caster gone redraws its pages");
    // Moved in bursts with pauses past kSettleFrames (a worker's instances):
    // each rest that ends soon waits twice as long next time, so the pauses
    // stop putting it back into the cached depth.
    uint64_t g = 100;
    int rests = 0;
    for (int burst = 0; burst < 6; ++burst) {
        step(++g, false);
        for (int i = 0; i < ShadowCasters::kSettleFrames + 2; ++i)
            if (!step(g, false) && casters.settling(5)) {
                ++rests;
                break;
            }
    }
    check(rests <= 1, "a caster moved in bursts rests once, not at every pause (" + std::to_string(rests) + ")");
    // Moving, gone a few frames (its instances empty), and back: still
    // moving, no page redrawn into or out of the cached depth.
    step(++g, false);
    check(casters.moving(5), "(moving)");
    for (int i = 0; i < 3; ++i) {
        p.beginFrame(eye);
        p.setSun(downSun());
        p.endLights();
        casters.begin();
        casters.end(p);
        p.request(p.serial(), bitsOf(p, {e}));
        p.plan(plan);
    }
    step(g, false);
    step(g, false);
    check(!p.entry(e).dirty && casters.moving(5) && casters.redrawn().empty(),
          "a moving caster gone a few frames comes back moving, redrawing nothing");
}
