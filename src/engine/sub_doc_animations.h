#pragma once

// A sub-document's CSS transitions, CSS animations and Web Animations (an
// <iframe>'s, a bro.window.open() window's, a system panel's, laid out in
// SystemPanels::layout and ticked as a record does). The app document's are the
// engine's own, ticked by the frame's layout pass; a sub-document is styled
// and laid out on the main thread (recordHostedDoc), which ticks these the same
// way: the resolve starts and samples them at the scaled clock (attach), the
// tick after it advances them and queues their events, and what is animating
// or just finished is marked for the next pass once the pass has cleared the
// document's dirty flag.

#include "dom/css_transitions.h"
#include "dom/web_animations.h"

#include <functional>
#include <vector>

namespace bro::dom { class Document; }

namespace bro::engine {

struct SubDocAnimations {
    dom::TransitionManager transitions;
    dom::AnimationManager animations;
    dom::WebAnimationManager web;

    SubDocAnimations() {
        transitions.setWebAnimations(&web);
        animations.setWebAnimations(&web);
    }
    SubDocAnimations(const SubDocAnimations&) = delete;
    SubDocAnimations& operator=(const SubDocAnimations&) = delete;

    // Hand `doc` the managers, and the clock each style resolve of it starts
    // and samples them at (the engine's scaled clock: Document::setAnimationClock).
    void attach(dom::Document* doc, std::function<double()> clock);
    // After a resolve of `doc`: advance them to `nowMs`; true while one runs.
    bool tick(dom::Document* doc, double nowMs);
    // After the pass cleared the document's dirty flag: mark the elements
    // animating (their next value) and those whose animation just finished
    // (their settled value), so the next pass runs.
    void markForNextPass();
    // The transition and animation events the last tick queued, dispatched
    // (at the start of a frame, outside its record).
    void deliverEvents();
    // Its document is going: every record and its events.
    void clear();
};

}  // namespace bro::engine
