#pragma once

// Shared between the Animation bindings (host_web_animations.cpp) and the
// timeline / KeyframeEffect bindings (host_web_animations_effect.cpp).

#include "bronze_host/host_class.h"
#include "dom/pseudo_id.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::dom {
struct WebAnimation;
struct WebAnimEffect;
struct WebAnimKeyframe;
struct TimelineRangeEdge;
class ProgressTimeline;
}

namespace bro::bronze_host {

struct EffectState;  // behind one KeyframeEffect object (host_web_animations_effect.cpp)

// The native state behind one JS Animation (or CSSAnimation) object.
struct AnimationState {
    uint64_t id = 0;
    std::string name;
    ev::Persistent self;
    ev::Persistent onfinish;
    ev::Persistent oncancel;
    ev::Persistent onremove;
    ev::Persistent finishedPromise;
    // `ready`: minted on first read. Resolved at once unless a play or a
    // pause is pending; then a fresh promise, resolved when a tick takes that
    // up (updateAnimationsAndSendEvents) or script settles it.
    ev::Persistent readyPromise;
    bool readyResolved = false;
    // `effect`: the KeyframeEffect, minted on first read (or given by script)
    // and kept so `anim.effect === anim.effect`; and its native state, null
    // while there is no such object.
    ev::Persistent effect;
    EffectState* effectState = nullptr;
    // `timeline`, when it is not document.timeline: its object, and the
    // progress timeline that object is of (a CSS animation's changes with its
    // style), null for a DocumentTimeline.
    ev::Persistent timeline;
    std::shared_ptr<dom::ProgressTimeline> timelineOf;
    bool promiseSettled = false;
    bool finishDelivered = false;
    // The on<type> slots with a listener on the object that calls them (one
    // bit each), and the compartment it was made in.
    uint8_t handlersListening = 0;
    uint64_t compartment = 0;
};

// --- what script hands the API (host_keyframes.cpp) --------------------------
// `__bro_web_animations` and its module; before anything below is called.
void installWebAnimationHooks();
// A keyframes argument, in either form. Throws to script what is none.
std::vector<dom::WebAnimKeyframe> readKeyframes(Value source);
struct EffectOptions {
    uint32_t mask = 0;  // dom::WebAnimTimingField, the members given
    std::string id;
};
// The members given of an effect timing dictionary (or the number that stands
// for a duration) into `e`: `kind` is "timing" (updateTiming's), "effect"
// (KeyframeEffect's options, pseudoElement and composite too) or "animate" (id
// as well). Throws to script what is none.
void readEffectTiming(Value options, const char* kind, dom::WebAnimEffect& e, EffectOptions& out);
// A `pseudoElement`: None for null, a SyntaxError for what names none.
dom::PseudoId readPseudoElement(Value v);

void installTimelineAndEffectClasses();
Value documentTimelineValue();
// document.timeline's zero on the engine's clock, and a time as script sees it
// (a sum of frame times without its last bits).
double documentTimelineOrigin();
double roundedTime(double ms);
// The KeyframeEffect for an animation, minted once; null when it has none.
Value effectValueFor(AnimationState* st);
bool isAnimationEffect(Value v);
// `effect` (an AnimationEffect, or null) becomes the animation's, leaving the
// animation it was the effect of without one.
void setAnimationEffect(AnimationState* st, Value effect);
// The animation's object is going: an effect script still holds keeps what the
// animation had.
void forgetAnimation(AnimationState* st);
bool isDocumentTimeline(Value v);
// A DocumentTimeline's originTime.
double originOfTimeline(Value v);

// The state of an Animation object, or null for anything else; and keeping
// one alive while its finish can still be delivered.
AnimationState* animationStateOf(Value self);
void pinAnimation(AnimationState* st);
// After script changed the times of animation `id`: a `finished` it no longer
// has gives way to a new promise, and a `ready` nothing holds up resolves.
void settleAnimationState(uint64_t id);

// --- progress timelines (host_scroll_timelines.cpp) -------------------------
void installScrollTimelineClasses(const HostClass& animationTimeline);
// Animation's timeline, rangeStart and rangeEnd.
void decorateAnimationTimeline(ObjectBuilder& b);
// A CSSUnitValue (unit "percent" for %).
Value makeUnitValue(double value, const char* unit);
// A time of `rec`: a number of ms on the document timeline, a percentage
// (CSSUnitValue) on a progress timeline. Reading one refuses the other kind.
Value animationTimeValue(const dom::WebAnimation& rec, double time);
bool readAnimationTime(Value v, const dom::WebAnimation& rec, double& out);
// animate()'s and Animation's `rangeStart` / `rangeEnd`: "entry 25%", or
// { rangeName, offset }.
bool parseRangeValue(Value v, dom::TimelineRangeEdge& out);
// A keyframe's `offset` that is not a number: a percentage (into `offset`),
// or a place on a named range (into `kf`).
bool parseKeyframeRange(Value v, dom::WebAnimKeyframe& kf, double& offset);
Value keyframeRangeValue(const dom::WebAnimKeyframe& kf);
// A `timeline`: null `out` for a DocumentTimeline, or for null (no timeline).
// False for what is no timeline.
bool parseTimelineValue(Value v, std::shared_ptr<dom::ProgressTimeline>& out);
void attachTimeline(Value animation, Value timelineValue, std::shared_ptr<dom::ProgressTimeline> timeline);

} // namespace bro::bronze_host
