#pragma once

// Web Animations: the one animation model behind element.animate(), CSS
// @keyframes animations and CSS transitions. A CSS animation is a record here
// like any script animation (a CSSAnimation, per CSS Animations 2):
// AnimationManager in css_transitions.h creates, updates and cancels it from
// the element's animation-* longhands and derives the animation* events from
// its phase, and script sees the very same record through getAnimations() and
// can pause, seek or re-time it. A running CSS transition is one too (a
// CSSTransition, CSS Transitions 2), owned by TransitionManager the same way.
// Records plug into the style pipeline here: applyOverrides() during style
// resolution injects interpolated values into computed style, tick() advances
// the clock on the engine's scaled (bro.time) timeline, and activeThisTick()
// feeds the compositor-promotion decision.
//
// Threading: main thread only, like TransitionManager — records are mutated
// by JS and read/ticked by the frame's layout pass, which runs between script
// turns. No locks.
//
// Lifetime: a record never trusts its Element* — every dereference goes
// through Document::isLiveDocument + Document::resolveNode (generation-checked
// by nodeId, safe on dangling pointers), so destroyed elements and torn-down
// documents can never crash a tick. The JS Animation wrapper holds only the
// record id; when the wrapper is finalized after the manager itself died
// (engine teardown destroys members before the JS runtime), the static
// isLive() registry makes the release a no-op.

#include "dom/animation_timeline.h"
#include "dom/document.h"
#include "dom/pseudo_id.h"
#include "dom/element.h"
#include "dom/css_easing.h"

#include <css/cascade.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::dom { class Element; class Document; }

namespace bro::dom {

class AnimationManager;

// How an effect's (or a keyframe's) value goes with what is under it in the
// stack (Web Animations §5.4.4). Auto, on a keyframe: as its effect does.
enum class WebAnimComposite : uint8_t { Auto, Replace, Add, Accumulate };

// One keyframe: computed offset in [0,1], optional per-keyframe easing
// (applies to the segment from this keyframe to the next), and the declared
// properties (kebab-case name → CSS value string).
struct WebAnimKeyframe {
    double offset = 0.0;
    // `offset` as script gave it, NaN where it was computed (getKeyframes).
    double specifiedOffset = std::numeric_limits<double>::quiet_NaN();
    WebAnimComposite composite = WebAnimComposite::Auto;
    TimingFunction easing;  // linear
    bool hasEasing = false;
    // Longhands, which is what is animated.
    std::vector<std::pair<std::string, std::string>> props;
    // What script gave, shorthands whole (getKeyframes); empty where `props`
    // is the whole of it.
    std::vector<std::pair<std::string, std::string>> declared;
    // Which longhands `props` sets depends on the element: a shorthand holding
    // var(), or a side named by the text direction (bindKeyframes).
    bool bound = false;
    // A place on the animation's view timeline ("entry 25%"): `offset` follows
    // it at each sample. `placed` is false while it has none, on any other
    // timeline, and the keyframe then takes no part.
    std::string rangeName;
    float rangeOffset = 0.0f;
    bool placed = true;
};

enum class WebAnimDirection { Normal, Reverse, Alternate, AlternateReverse };
enum class WebAnimFill { None, Forwards, Backwards, Both };

// Idle only after cancel(); a canceled record is kept so play() can restart
// it (per spec), but it applies nothing and never ticks.
enum class WebAnimState { Idle, Running, Paused, Finished };

// Web Animations §5.5: a finished, forwards-filling script animation whose
// every property a later one of the same kind overrides is removed.
enum class WebAnimReplaceState { Active, Removed, Persisted };

// The effect's phase at a time (Web Animations §4.6), with the current
// iteration while active.
enum class WebAnimPhase { Idle, Before, Active, After };

// effect.updateTiming() members set by script. A CSS animation stops taking
// those members from its animation-* longhands once script has set them.
enum WebAnimTimingField : uint32_t {
    kTimingDuration = 1u << 0,
    kTimingDelay = 1u << 1,
    kTimingEndDelay = 1u << 2,
    kTimingIterations = 1u << 3,
    kTimingDirection = 1u << 4,
    kTimingFill = 1u << 5,
    kTimingEasing = 1u << 6,
    // Not of the effect, but overridden the same way: anim.timeline,
    // rangeStart, rangeEnd.
    kTimingTimeline = 1u << 7,
    kTimingRangeStart = 1u << 8,
    kTimingRangeEnd = 1u << 9,
    // effect.setKeyframes(): the @keyframes rule no longer applies.
    kTimingKeyframes = 1u << 10,
    // effect.composite, over animation-composition.
    kTimingComposite = 1u << 11,
    // anim.effect = another: none of its markup's timing or keyframes do.
    kTimingEffect = 0x7fu | kTimingKeyframes | kTimingComposite,
};

// The effect's times as they run: as specified on the document timeline; on a
// progress timeline, fitted to the animation's range, in percent of the
// timeline (Web Animations 2, "normalize specified timing").
struct WebAnimTimes {
    double duration = 0;  // of one iteration
    double delay = 0;
    double endDelay = 0;
};

// What waits for the next tick (Web Animations §4.4.7): a play or a pause that
// takes hold there, at the time it was asked for.
enum class WebAnimPending : uint8_t { None, Play, Pause };

// The effect of an animation: what it animates, its keyframes and its timing.
// A KeyframeEffect that belongs to no animation is one alone.
struct WebAnimEffect {
    // Target element — resolve via WebAnimationManager::resolveElement()
    // before ANY dereference. Raw pointers here may dangle.
    dom::Element* elem = nullptr;
    uint32_t nodeId = 0;
    dom::Document* doc = nullptr;
    PseudoId pseudo = PseudoId::None;  // effect.pseudoElement

    // Effect (timing + keyframes).
    std::vector<WebAnimKeyframe> keyframes; // sorted by offset
    double duration = 0;     // ms per iteration
    double delay = 0;        // ms
    double endDelay = 0;     // ms
    double iterations = 1.0; // may be INFINITY
    double iterationStart = 0.0;
    WebAnimDirection direction = WebAnimDirection::Normal;
    WebAnimFill fill = WebAnimFill::None;
    bool fillAuto = true;      // `fill` is None because it is "auto"
    bool durationAuto = true;  // `duration` is 0 because it is "auto"
    WebAnimComposite composite = WebAnimComposite::Replace;
    bool accumulateIterations = false;  // iterationComposite: "accumulate"
    TimingFunction easing;   // whole-iteration; WAAPI default linear
    // Easing of the 0% / 100% keyframes synthesized for a property no
    // explicit end keyframe names: linear for script animations, the
    // animation-timing-function for CSS ones.
    TimingFunction implicitKeyframeEasing;
};

struct WebAnimation : WebAnimEffect {
    uint64_t id = 0;

    // Whether it has an effect at all: `new Animation()` and `anim.effect =
    // null` have none, and end where they start.
    bool hasEffect = true;

    // Playback state (Web Animations §4.4): holdTime, where there is one, is
    // the current time; else startTime and the clock are. A finished
    // animation has both. `state` follows from them (updateFinishedState).
    double playbackRate = 1.0;
    WebAnimState state = WebAnimState::Running;
    bool hasStartTime = false;
    double startTime = 0;    // engine ms at which currentTime was 0 (rate-adjusted)
    bool hasHoldTime = false;
    double holdTime = 0;     // frozen currentTime (pending / paused / finished / rate 0)
    // The current time when the finished state was last updated.
    bool hasPreviousTime = false;
    double previousTime = 0;
    WebAnimPending pending = WebAnimPending::None;
    double pendingSince = 0;  // engine ms the play or pause was asked for at
    // `anim.timeline = null`: nothing moves it, and what is pending stays so.
    bool noTimeline = false;
    // originTime of the DocumentTimeline it runs on.
    double timelineOrigin = 0;
    // A pending playback rate (reverse(), updatePlaybackRate() on a running
    // animation): `playbackRate` still answers the old rate until the pending
    // play takes hold.
    bool hasPendingRate = false;
    double pendingRate = 1.0;
    WebAnimReplaceState replaceState = WebAnimReplaceState::Active;

    // --- Progress timeline (Scroll-driven Animations 1) -------------------
    // Null on the document timeline. With one, every time above (startTime,
    // holdTime, the current time) is in percent of the timeline, the record
    // stays Running where a clock-driven one would turn Finished (scrolling
    // back undoes it), and updateTimelines() moves it instead of the tick.
    std::shared_ptr<ProgressTimeline> timeline;
    TimelineRangeEdge rangeStart, rangeEnd;
    double rangeStartPercent = 0, rangeEndPercent = 100;
    // The start time follows the range's start (its end, playing backwards)
    // until script sets the times.
    bool autoAlignStart = true;
    // What its element was last styled with.
    struct TimelineSeen {
        bool active = false;
        double percent = 0, start = 0, end = 0;
        bool operator==(const TimelineSeen&) const = default;
    } timelineSeen;

    // --- CSS animation (CSSAnimation) ------------------------------------
    bool isCssAnimation = false;
    // Still tied to its animation-name layer: markup controls it and it
    // sorts with the CSS animations. Cleared when the layer goes away.
    bool cssOwned = false;
    std::string cssName;      // animationName
    int cssLayer = 0;         // position in the animation-name list
    // Script called play()/pause(): animation-play-state no longer applies.
    bool cssPlayOverride = false;
    uint32_t cssTimingOverride = 0; // WebAnimTimingField bits

    // --- CSS transition (CSSTransition) -----------------------------------
    // A running transition is a record too: two keyframes (the start and end
    // values), the transition-timing-function as the start keyframe's easing,
    // a backwards fill for the delay. cssOwned while the transition is running.
    bool isCssTransition = false;
    std::string cssProperty;      // transitionProperty
    // Transition generation (CSS Transitions 2 composite order): the style
    // change that started it. Ties sort by property name.
    uint64_t cssGeneration = 0;

    // Stopped contributing (finished without a forwards fill, or cancelled)
    // since its element last re-resolved: that re-resolve's drop from the
    // animated value to the base value is no style change to transition.
    // Cleared by applyOverrides at the re-resolve.
    mutable bool settling = false;

    bool wrapped = false;        // a JS Animation object exists for it
    bool orphaned = false;       // JS wrapper finalized; GC record when it stops contributing
    bool finishNotified = false; // finish event already queued/delivered

    WebAnimTimes times() const;
    // A progress timeline at its 0% or 100%: the active interval's own ends
    // are still inside it, so an animation without a fill shows there.
    bool atTimelineLimit() const;
    double activeDuration() const;               // duration * iterations (inf ok)
    double endTimeMs() const;                    // max(delay + activeDuration + endDelay, 0)
    std::optional<double> currentTimeMs(double now) const; // nullopt = unresolved (idle)
    // Phase at `now`; `iteration` is the current iteration index when
    // Active, and `localTime` the current time (both untouched when Idle).
    WebAnimPhase phaseAt(double now, double& iteration, double& localTime) const;
    double effectiveRate() const { return hasPendingRate ? pendingRate : playbackRate; }
    // The engine time its current time is `local` at; -infinity while it has
    // no start time (an event with no scheduled time goes before the others).
    double scheduledAt(double local) const {
        if (!hasStartTime || timeline || playbackRate == 0) return -std::numeric_limits<double>::infinity();
        return startTime + local / playbackRate;
    }
    bool fillsForwards() const {
        return fill == WebAnimFill::Forwards || fill == WebAnimFill::Both;
    }
    bool fillsBackwards() const {
        return fill == WebAnimFill::Backwards || fill == WebAnimFill::Both;
    }
};

// The effect at a current time (Web Animations §4.8-4.10).
struct WebAnimProgress {
    double overall = 0;    // iterations gone, the start's included
    double iteration = 0;  // the current one; may be INFINITY
    double progress = 0;   // through it, direction and effect easing applied
    bool beforeFlag = false;
};
// False when the effect is not in effect (outside its active interval with no
// fill there).
bool effectProgress(const WebAnimation& a, double localTime, WebAnimProgress& out);

class WebAnimationManager {
public:
    WebAnimationManager();
    ~WebAnimationManager();
    WebAnimationManager(const WebAnimationManager&) = delete;
    WebAnimationManager& operator=(const WebAnimationManager&) = delete;

    // True iff `m` points at a live manager. Wrapper finalizers use this so a
    // finalizer running after engine teardown (members die before the JS
    // runtime) never touches a destroyed manager.
    static bool isLive(const WebAnimationManager* m);

    // Create a record targeting `elem`, auto-playing from `now` (element.animate
    // semantics). Caller fills effect fields on the returned record.
    WebAnimation& create(dom::Element* elem, double now, PseudoId pseudo = PseudoId::None);

    WebAnimation* find(uint64_t id);
    const WebAnimation* find(uint64_t id) const;

    bool hasRecords() const { return !records_.empty(); }

    // Drop a record outright (its owner is done with it and nothing wraps it).
    void erase(uint64_t id);

    // A JS wrapper now exists for the record.
    void noteWrapped(uint64_t id);
    // JS wrapper finalized: drop the record unless it is still holding a
    // forwards-fill (a finished forwards animation keeps applying its final
    // value even with no JS reference, per spec — such records are marked
    // orphaned and reclaimed when their element/document goes away) or is a
    // CSS animation its markup still owns.
    void releaseFromWrapper(uint64_t id);

    // --- playback control (web_animations_playback.cpp; main thread, layout
    // idle) ---------------------------------------------------------------
    // play(), pause() and reverse() answer false, changing nothing, where the
    // animation would have to seek to an end it does not have (an
    // InvalidStateError to script).
    bool play(WebAnimation& a, double now, bool autoRewind = true);
    bool pause(WebAnimation& a, double now);
    void cancelOp(WebAnimation& a);                 // → Idle, applies nothing
    void finishOp(WebAnimation& a, double now);     // seek to boundary, → Finished
    bool reverse(WebAnimation& a, double now);      // pending flipped rate + play
    // updatePlaybackRate(): pending on a running animation, else at once.
    void updateRate(WebAnimation& a, double rate, double now);
    void setRate(WebAnimation& a, double rate, double now);
    void setStartTime(WebAnimation& a, std::optional<double> st, double now);
    void setCurrentTime(WebAnimation& a, double ct, double now);
    // The effect's timing changed (updateTiming, or a CSS animation's
    // longhands): a finished animation whose end moved past its current time
    // runs again.
    void timingChanged(WebAnimation& a, double now) { updateFinishedState(a, now, false); }
    // Web Animations §4.4.12: hold the current time at an end it has passed,
    // let go of it where it no longer has, and set `state`.
    static void updateFinishedState(WebAnimation& a, double now, bool didSeek);
    // No timeline, or the document's again.
    void setNoTimeline(WebAnimation& a, bool none, double now);
    // The effect moves to another element (or to none).
    void setTarget(WebAnimation& a, dom::Element* elem, PseudoId pseudo);

    // --- progress timelines (web_animations_timeline.cpp) ------------------
    // Move `a` to `timeline` (null: the document's), keeping how far along it
    // is where that can be kept.
    void setTimeline(WebAnimation& a, std::shared_ptr<ProgressTimeline> timeline, double now);
    void setRange(WebAnimation& a, const TimelineRangeEdge& start, const TimelineRangeEdge& end);
    bool hasTimelines() const { return !onTimeline_.empty(); }
    // Sample the progress timelines in use. An animation whose place on its
    // timeline moved marks its element dirty, and one that came to its end
    // queues its finish. Called before a style resolve, where a scroll since
    // the last one shows, and after a layout, which may have moved the boxes a
    // timeline measures; true when anything moved.
    bool updateTimelines();

    // The markup that owned a CSS animation stopped naming it (or its element
    // went away): the animation is canceled and handed to script if a JS
    // object holds it, dropped otherwise. The cancel is queued for the
    // wrapper (finished rejection + oncancel).
    void cancelFromMarkup(uint64_t id);

    // A CSS transition that ran to completion: its markup lets go of it. The
    // record stays (finished) while a JS object holds it, else it is dropped.
    void disownFromMarkup(uint64_t id);

    // Some animation on `elem` other than a CSS transition animates `prop`
    // and is in effect (running, paused, or holding a forwards fill), or just
    // stopped (settling). A value an animation drives, or drops on ending, is
    // not a style change a transition answers.
    bool animatesProperty(const dom::Element* elem, const std::string& prop,
                          PseudoId pseudo = PseudoId::None) const;

    // Fresh play state including boundary crossings between ticks:
    // "idle" | "running" | "paused" | "finished".
    const char* playState(const WebAnimation& a, double now) const;

    // Live, still-document-owned element for this record, or null. Never
    // dereferences a dangling pointer (generation-checked via nodeId).
    dom::Element* resolveElement(const WebAnimation& a) const;
    static dom::Element* resolveTarget(dom::Element* elem, uint32_t nodeId, dom::Document* doc);

    // --- engine seams (mirror TransitionManager) -------------------------
    // Advance clocks, detect finishes (queued for main-thread delivery),
    // remove replaced animations, and collect this tick's active elements.
    // Returns true if anything is running or just completed (document should
    // keep pumping frames).
    bool tick(double now);

    // A document whose SVG animations (dom/svg_animation.h) run with this
    // manager's: while one has something to change tick() answers true, and
    // its events are delivered with deliverSvgEvents(). Documents say so
    // themselves, at each style resolve.
    void attachSvg(dom::Document* doc);
    // Mark the documents whose SVG animations are running for another pass
    // (a sub-document, whose passes come from being dirty).
    void markSvgAnimating();
    void deliverSvgEvents();

    // Inject interpolated values into a computed style, after the CSS
    // transition overrides. Composite order: CSS animations first, in
    // animation-name order, then script animations in creation order, so a
    // later one wins per property.
    void applyOverrides(dom::Element* elem, htmlayout::css::ComputedStyle& style,
                        double now, PseudoId pseudo = PseudoId::None) const;
    // The custom properties among what applyOverrides() wrote into `style`,
    // with their values: the element's var()s are substituted again with them.
    std::vector<std::pair<std::string, std::string>> customValues(
        const dom::Element* elem, const htmlayout::css::ComputedStyle& style) const;

    // What `a` alone contributes on top of `base` right now: false when its
    // effect is not in effect.
    bool effectValues(const WebAnimation& a, const htmlayout::css::ComputedStyle& base,
                      double now,
                      std::vector<std::pair<std::string, std::string>>& out) const;
    // What commitStyles() writes: the values of the properties `a` animates
    // with everything under it in its element's stack applied first, and its
    // own effect, held at its end once past it, on top.
    bool stackValues(const WebAnimation& a, const htmlayout::css::ComputedStyle& base,
                     double now,
                     std::vector<std::pair<std::string, std::string>>& out) const;

    // Element has ≥1 running (not paused/finished/idle) animation — drives the
    // per-frame re-resolve (animatingSelf) and compositor promotion.
    bool hasActive(dom::Element* elem) const;

    // Element has any animation record at all, in whatever state: one that
    // could lay a value over its computed style (a filling finished one, a
    // paused one, a transition). False means applyOverrides() is a no-op.
    bool hasAny(const dom::Element* elem) const { return byElem_.count(elem) != 0; }

    // Union of properties across running animations on `elem` is a non-empty
    // subset of `allowed` (compositor-promotion hint, cf. TransitionManager).
    bool activeAnimatesOnly(dom::Element* elem,
                            const std::set<std::string>& allowed) const;

    // (Each read resolves the elements again, as a record's are: the lists
    // are read after the tick, by which time script may have removed an
    // element and its wrapper's collection freed it.)
    std::vector<dom::Element*> activeThisTick() const { return resolveTicked(activeThisTick_); }
    // Elements an animation finished on this tick: marked dirty so their
    // value settles (the fill, or back to the base). A layout pass that ticks
    // after its style resolve and then clears the document's dirty flag
    // marks them again after it, or the settling pass never runs.
    std::vector<dom::Element*> finishedThisTick() const { return resolveTicked(finishedThisTick_); }

    // Events queued by tick() / cancelFromMarkup, drained on the main thread
    // and delivered to the JS wrappers: finish (finished promise + onfinish),
    // cancel (rejection + oncancel), remove (onremove).
    std::vector<uint64_t> takeFinishedEvents() { return std::move(pendingFinished_); }
    std::vector<uint64_t> takeCanceledEvents() { return std::move(pendingCanceled_); }
    std::vector<uint64_t> takeRemovedEvents() { return std::move(pendingRemoved_); }
    // Animations whose pending rate a tick applied: their `ready` resolves.
    std::vector<uint64_t> takeReadyEvents() { return std::move(pendingReady_); }

    // Animation ids relevant to `elem` (running/paused, or finished while
    // holding a forwards fill), composite order, its pseudo-elements' left
    // out. For getAnimations().
    std::vector<uint64_t> animationsFor(const dom::Element* elem, double now, PseudoId pseudo = PseudoId::None) const;
    // Every relevant animation, in document composite order: CSS transitions,
    // then CSS animations, each by the tree order of their elements, then
    // script animations by creation.
    std::vector<uint64_t> allAnimations(double now) const;

    // The animations of `root`'s ::view-transition pseudo-elements, in no
    // order (view_transition.cpp), and their end with the transition. The tick
    // runs them without marking `root` dirty: they are drawn over the page,
    // whose own style they do not change.
    std::vector<uint64_t> viewTransitionAnimations(const dom::Element* root) const;
    void dropViewTransition(const dom::Element* root);

    // Whole-document teardown — Element*/Document* keys are about to dangle.
    void clearAll() {
        records_.clear();
        svgDocs_.clear();
        onTimeline_.clear();
        byElem_.clear();
        activeThisTick_.clear();
        finishedThisTick_.clear();
        pendingFinished_.clear();
        pendingCanceled_.clear();
        pendingRemoved_.clear();
        pendingReady_.clear();
    }

private:
    bool isRelevant(const WebAnimation& a, double now) const;
    bool applyOne(const WebAnimation& a, htmlayout::css::ComputedStyle& style,
                  double now) const;
    void eraseIndex(const WebAnimation& a);
    // Records on `elem`, composite order.
    std::vector<const WebAnimation*> stackFor(const dom::Element* elem, bool checkNode, PseudoId pseudo) const;
    void removeReplaced();
    static void applyPendingRate(WebAnimation& a);
    // The pending play or pause takes hold.
    static void resolvePending(WebAnimation& a);
    static void setCurrentTimeSilently(WebAnimation& a, double t, double now);
    // Fit a record on a progress timeline to the timeline's last sample:
    // its range, its keyframes placed by name, its start time. True when
    // that moved it.
    static bool syncToTimeline(WebAnimation& a);

    bool svgAnimating();
    std::vector<dom::Document*> svgDocs_;   // checked live before use
    std::unordered_map<uint64_t, WebAnimation> records_;
    std::set<uint64_t> onTimeline_;  // the records on a progress timeline
    // Element* used purely as a hash key (never dereferenced); entries carry a
    // nodeId generation check against address reuse.
    std::unordered_multimap<const dom::Element*, uint64_t> byElem_;
    // An element as a tick saw it, resolved again (generation-checked) when read.
    struct Ticked { dom::Element* elem; uint32_t nodeId; dom::Document* doc; };
    std::vector<dom::Element*> resolveTicked(const std::vector<Ticked>& list) const;
    std::vector<Ticked> activeThisTick_;
    std::vector<Ticked> finishedThisTick_;
    std::vector<uint64_t> pendingFinished_;
    std::vector<uint64_t> pendingCanceled_;
    std::vector<uint64_t> pendingRemoved_;
    std::vector<uint64_t> pendingReady_;
};

// (In the header: bro_dom's style pass reads the tick's lists, and a target
// that links bro_dom without bro_engine must still link.)
inline dom::Element* WebAnimationManager::resolveTarget(dom::Element* elem, uint32_t nodeId, dom::Document* doc) {
    if (!elem || !dom::Document::isLiveDocument(doc)) return nullptr;
    dom::Node* n = doc->resolveNode(elem, nodeId);
    if (!n) return nullptr;
    // Nodes queued in pendingFrees_ still resolve (memory alive) but are on
    // their way out — treat as gone so we never dirty or route them.
    if (!doc->ownsNode(n)) return nullptr;
    return static_cast<dom::Element*>(n);
}

inline std::vector<dom::Element*> WebAnimationManager::resolveTicked(const std::vector<Ticked>& list) const {
    std::vector<dom::Element*> out;
    out.reserve(list.size());
    for (const Ticked& t : list) {
        if (dom::Element* e = resolveTarget(t.elem, t.nodeId, t.doc)) out.push_back(e);
    }
    return out;
}

// A node's position in shadow-including tree order: compared as lists, the
// paths of two nodes are in the order of the nodes.
std::vector<int> treePath(const dom::Node* n);

// The style the rules give `elem` (or its pseudo-element), with no animation or
// transition laid over it. Resolved anew at each call: its computedStyle()
// holds the animated one.
htmlayout::css::ComputedStyle styleUnderAnimations(dom::Element* elem, PseudoId pseudo = PseudoId::None);

// Composite order of two records on one element: CSS transitions the markup
// owns first (by generation, then property name), then CSS animations it owns
// in animation-name order, then everything else by creation.
bool compositeOrderLess(const WebAnimation& a, const WebAnimation& b);

// After a layout of `doc`, before its dirty flags are cleared: the boxes its
// scroll-driven animations measure may have moved (or been placed for the first
// time), and where that moved an animation, the document is styled and laid out
// once more. True when it was.
bool settleTimelines(dom::Document& doc, WebAnimationManager& web, float width, float height,
                     htmlayout::layout::TextMetrics& metrics);

// Compositor hint — true iff the element has at least one running animation
// (CSS transition, CSS animation or script) and every running one is confined
// to transform/opacity.
bool isTransformOpacityOnly(dom::Element* elem, const WebAnimationManager& web);

} // namespace bro::dom
