#pragma once

// Shared between the Animation bindings (host_web_animations.cpp) and the
// timeline / KeyframeEffect bindings (host_web_animations_effect.cpp).

#include "bronze_host/host_class.h"

#include <cstdint>
#include <memory>
#include <string>

namespace bro::dom {
struct WebAnimation;
struct WebAnimKeyframe;
struct TimelineRangeEdge;
class ProgressTimeline;
}

namespace bro::bronze_host {

// The native state behind one JS Animation (or CSSAnimation) object.
struct AnimationState {
    uint64_t id = 0;
    std::string name;
    ev::Persistent self;
    ev::Persistent onfinish;
    ev::Persistent oncancel;
    ev::Persistent onremove;
    ev::Persistent finishedPromise;
    // `ready`: minted on first read. Resolved at once unless a pending
    // playback rate (reverse(), updatePlaybackRate()) waits for the next
    // tick; then a fresh promise, resolved when the tick applies the rate
    // (deliverWebAnimationFinishEvents). Play and pause are not pending.
    ev::Persistent readyPromise;
    bool readyResolved = false;
    // `effect`: the KeyframeEffect, minted on first read and kept so
    // `anim.effect === anim.effect`.
    ev::Persistent effect;
    // `timeline`, when it is a progress timeline: its object, and the
    // timeline that object is of (a CSS animation's changes with its style).
    ev::Persistent timeline;
    std::shared_ptr<dom::ProgressTimeline> timelineOf;
    bool promiseSettled = false;
    bool finishDelivered = false;
};

// Read the EffectTiming members of `obj` (element.animate() options,
// effect.updateTiming()) into `a`, recording which members were present in
// `setMask` (dom::WebAnimTimingField bits). False, with `error` set, on a
// value the spec answers with a TypeError (a negative or NaN duration, an
// unparseable easing, ...). `id` receives options.id when present.
bool parseEffectTiming(Value obj, dom::WebAnimation& a, uint32_t& setMask,
                       std::string& error, std::string* id);

void installTimelineAndEffectClasses();
Value documentTimelineValue();
// The KeyframeEffect for an animation, minted once.
Value effectValueFor(AnimationState* st);
bool isDocumentTimeline(Value v);

// The state of an Animation object, or null for anything else; and keeping
// one alive while its finish can still be delivered.
AnimationState* animationStateOf(Value self);
void pinAnimation(AnimationState* st);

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
// A `timeline`: null `out` for the document's. False for what is no timeline.
bool parseTimelineValue(Value v, std::shared_ptr<dom::ProgressTimeline>& out);
void attachTimeline(Value animation, Value timelineValue, std::shared_ptr<dom::ProgressTimeline> timeline);

} // namespace bro::bronze_host
