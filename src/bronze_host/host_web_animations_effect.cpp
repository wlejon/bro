// document.timeline and KeyframeEffect: the timing as given (getTiming), as it
// stands now (getComputedTiming), the keyframes, and changing any of them. The
// effect of an animation is a view over the engine record, not a copy, so it
// always reads the animation's current state (a CSS animation's too, whose
// record the markup keeps up to date). One that belongs to no animation has a
// record of its own, which goes into the animation it is given to and comes
// back when it is taken away.

#include "bronze_host/host_web_animations_internal.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/element.h"
#include "dom/css_easing.h"
#include "dom/value_composition.h"
#include "dom/web_animations.h"
#include "engine/engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

struct EffectState {
    AnimationState* anim = nullptr;          // the animation it belongs to
    std::unique_ptr<dom::WebAnimation> own;  // its record while it has none
    // The target's object while `own` is set: nothing else may hold it.
    ev::Persistent target;
};

namespace {

// ---------------------------------------------------------------------------
// document.timeline: the DocumentTimeline every animation runs on. It is the
// engine's scaled clock (bro.time), counted as requestAnimationFrame's
// timestamps are, and a startTime is expressed in it, so
//     anim.currentTime == (document.timeline.currentTime - anim.startTime) * rate
// holds for a running animation.
// ---------------------------------------------------------------------------
HostClass g_animationTimelineClass;
HostClass g_documentTimelineClass;

struct WebAnimationsTimelineState {
    std::unique_ptr<ev::Persistent> documentTimeline;
    std::optional<double> origin;
};

struct DocumentTimelineState {
    double origin = 0;  // originTime
};

HostClass g_animationEffectClass;
HostClass g_keyframeEffectClass;

// An effect's record, wherever it is.
struct Held {
    EffectState* es = nullptr;
    dom::WebAnimationManager* mgr = nullptr;  // null for an effect with no animation
    dom::WebAnimation* rec = nullptr;
};

Held recordOf(AnimationState* st) {
    Held h;
    engine::Engine* eng = hostEngine();
    if (!st || !eng) return h;
    h.es = st->effectState;
    h.mgr = eng->webAnimationManagerOf(st->id);
    h.rec = h.mgr ? h.mgr->find(st->id) : nullptr;
    return h;
}

Held heldBy(Value self) {
    Held h;
    auto* es = static_cast<EffectState*>(g_animationEffectClass.unwrap(self));
    if (!es) return h;
    if (es->anim) h = recordOf(es->anim);
    else h.rec = es->own.get();
    h.es = es;
    return h;
}

dom::Element* targetOf(const Held& h) {
    return h.rec ? dom::WebAnimationManager::resolveTarget(h.rec->elem, h.rec->nodeId, h.rec->doc) : nullptr;
}

void markTarget(const Held& h) {
    if (!h.mgr) return;
    if (dom::Element* el = targetOf(h)) el->markDirty();
}

// The animation's end or keyframes changed.
void changed(const Held& h) {
    if (!h.mgr || !h.rec) return;
    const uint64_t id = h.rec->id;
    if (h.rec->timeline) h.mgr->setRange(*h.rec, h.rec->rangeStart, h.rec->rangeEnd);
    h.mgr->timingChanged(*h.rec, hostEngine()->clock().now());
    markTarget(h);
    settleAnimationState(id);
}

const char* fillName(dom::WebAnimFill f) {
    switch (f) {
        case dom::WebAnimFill::Forwards: return "forwards";
        case dom::WebAnimFill::Backwards: return "backwards";
        case dom::WebAnimFill::Both: return "both";
        default: return "none";
    }
}

const char* directionName(dom::WebAnimDirection d) {
    switch (d) {
        case dom::WebAnimDirection::Reverse: return "reverse";
        case dom::WebAnimDirection::Alternate: return "alternate";
        case dom::WebAnimDirection::AlternateReverse: return "alternate-reverse";
        default: return "normal";
    }
}

const char* compositeName(dom::WebAnimComposite c, const char* automatic) {
    switch (c) {
        case dom::WebAnimComposite::Replace: return "replace";
        case dom::WebAnimComposite::Add: return "add";
        case dom::WebAnimComposite::Accumulate: return "accumulate";
        default: return automatic;
    }
}

// A property as a keyframe's member.
std::string scriptName(const std::string& s) {
    if (s.starts_with("--")) return s;
    if (s == "float") return "cssFloat";
    if (s == "offset") return "cssOffset";
    std::string out;
    bool up = false;
    // (-webkit-x is webkitX.)
    for (size_t i = s.starts_with("-webkit-") ? 1 : 0; i < s.size(); ++i) {
        if (s[i] == '-') { up = true; continue; }
        out.push_back(up ? static_cast<char>(std::toupper(static_cast<unsigned char>(s[i]))) : s[i]);
        up = false;
    }
    return out;
}

// EffectTiming's members: as given, `auto` where that is what it is, or as
// they come to.
void setTimingMembers(ObjectBuilder& o, const dom::WebAnimation& rec, bool computed) {
    o.set("delay", ev::fromDouble(rec.delay));
    o.set("endDelay", ev::fromDouble(rec.endDelay));
    o.set("fill", ev::fromUtf8(!computed && rec.fillAuto ? "auto" : fillName(rec.fill)));
    o.set("iterationStart", ev::fromDouble(rec.iterationStart));
    o.set("iterations", ev::fromDouble(rec.iterations));
    o.set("duration", !computed && rec.durationAuto ? ev::fromUtf8("auto") : ev::fromDouble(rec.duration));
    o.set("direction", ev::fromUtf8(directionName(rec.direction)));
    o.set("easing", ev::fromUtf8(rec.easing.toString()));
}

void copyTiming(dom::WebAnimEffect& to, const dom::WebAnimEffect& from) {
    to.duration = from.duration;
    to.delay = from.delay;
    to.endDelay = from.endDelay;
    to.iterations = from.iterations;
    to.iterationStart = from.iterationStart;
    to.direction = from.direction;
    to.fill = from.fill;
    to.fillAuto = from.fillAuto;
    to.durationAuto = from.durationAuto;
    to.easing = from.easing;
}

void decorateTimelineProto(ObjectBuilder& b) {
    b.accessor("currentTime",
               [](Value self, std::span<const Value>) -> Value {
                   engine::Engine* eng = hostEngine();
                   auto* st = static_cast<DocumentTimelineState*>(g_documentTimelineClass.unwrap(self));
                   if (!eng || !st) return ev::null();
                   return ev::fromDouble(roundedTime(eng->clock().now() - documentTimelineOrigin() - st->origin));
               },
               nullptr);
}

Value makeDocumentTimeline(double origin) {
    return g_documentTimelineClass.make(new DocumentTimelineState{origin},
                                        [](void* p) { delete static_cast<DocumentTimelineState*>(p); });
}

Value documentTimelineConstructor(Value, std::span<const Value> a) {
    double origin = 0;
    if (hasArg(a, 0) && ev::isObject(a[0])) {
        const Value given = ev::getProperty(a[0], "originTime");
        if (ev::isNumber(given)) origin = ev::toDouble(given);
        else if (!ev::isUndefined(given)) return ev::throwTypeError("DocumentTimeline: originTime must be a number");
        if (!std::isfinite(origin)) return ev::throwTypeError("DocumentTimeline: originTime must be finite");
    }
    return makeDocumentTimeline(origin);
}

// The element a `target` names: null for none, a TypeError for what is neither.
dom::Element* readTarget(Value v) {
    if (ev::isNull(v) || ev::isUndefined(v)) return nullptr;
    HostNodeState* st = hostNodeStateOfValue(v);
    if (!st || !st->el) ev::throwTypeError("KeyframeEffect: target must be an Element or null");
    return st->el;
}

void aimAt(const Held& h, dom::Element* el, dom::PseudoId pseudo) {
    if (h.mgr) {
        markTarget(h);
        h.mgr->setTarget(*h.rec, el, pseudo);
        markTarget(h);
        return;
    }
    h.rec->elem = el;
    h.rec->nodeId = el ? el->nodeId() : 0;
    h.rec->doc = el ? el->document() : nullptr;
    h.rec->pseudo = pseudo;
}

std::unique_ptr<dom::WebAnimation> freeRecord() {
    auto rec = std::make_unique<dom::WebAnimation>();
    rec->state = dom::WebAnimState::Idle;
    return rec;
}

// The record's effect becomes `data`, target and all.
void putEffect(const Held& h, dom::WebAnimEffect data, bool has) {
    dom::WebAnimation& rec = *h.rec;
    markTarget(h);
    dom::Element* target = dom::WebAnimationManager::resolveTarget(data.elem, data.nodeId, data.doc);
    const dom::PseudoId pseudo = data.pseudo;
    // (setTarget moves the index from the old target to the new.)
    data.elem = rec.elem;
    data.nodeId = rec.nodeId;
    data.doc = rec.doc;
    data.pseudo = rec.pseudo;
    static_cast<dom::WebAnimEffect&>(rec) = std::move(data);
    rec.hasEffect = has;
    h.mgr->setTarget(rec, target, pseudo);
    // Its markup no longer has a say in it.
    if (rec.isCssAnimation) rec.cssTimingOverride |= dom::kTimingEffect;
    changed(h);
}

// The animation keeps nothing of its effect, whose object is its own again.
void releaseEffect(const Held& h) {
    if (EffectState* es = h.es) {
        es->own = freeRecord();
        if (h.rec) static_cast<dom::WebAnimEffect&>(*es->own) = *h.rec;
        es->anim->effectState = nullptr;
        es->anim->effect.set(ev::undefined());
        es->anim = nullptr;
    }
}

Value makeEffectValue(EffectState* es) {
    return g_keyframeEffectClass.make(es, [](void* p) {
        auto* dead = static_cast<EffectState*>(p);
        if (dead->anim) dead->anim->effectState = nullptr;
        delete dead;
    }, ev::Finalize::Deferred);
}

// new KeyframeEffect(target, keyframes, options), and its copy of another.
Value keyframeEffectConstructor(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("KeyframeEffect: a target and keyframes are needed");
    auto rec = freeRecord();
    if (a.size() == 1) {
        const Held source = heldBy(a[0]);
        if (!source.es) return ev::throwTypeError("KeyframeEffect: a KeyframeEffect, or a target and keyframes, are needed");
        if (source.rec) static_cast<dom::WebAnimEffect&>(*rec) = *source.rec;
    } else {
        readTarget(a[0]);
        EffectOptions given;
        readEffectTiming(argAt(a, 2), "effect", *rec, given);
        rec->keyframes = readKeyframes(a[1]);
        // (Reading ran script: the element is looked at again.)
        if (dom::Element* el = readTarget(a[0])) {
            rec->elem = el;
            rec->nodeId = el->nodeId();
            rec->doc = el->document();
        }
    }
    auto* es = new EffectState();
    es->own = std::move(rec);
    Held h;
    h.rec = es->own.get();
    if (dom::Element* el = targetOf(h)) es->target.set(hostElementValue(el));
    return makeEffectValue(es);
}

void decorateAnimationEffectProto(ObjectBuilder& b) {
    b.def("getTiming", 0, [](Value self, std::span<const Value>) -> Value {
        const Held h = heldBy(self);
        ObjectBuilder o;
        if (h.rec) {
            const dom::WebAnimation& rec = *h.rec;
            setTimingMembers(o, rec, false);
        }
        return o.get();
    });

    b.def("getComputedTiming", 0, [](Value self, std::span<const Value>) -> Value {
        const Held h = heldBy(self);
        engine::Engine* eng = hostEngine();
        ObjectBuilder o;
        if (!h.rec || !eng) return o.get();
        const dom::WebAnimation* rec = h.rec;
        setTimingMembers(o, *rec, true);
        if (rec->timeline) {
            // As they run: fitted to the range, in percent of the timeline.
            const dom::WebAnimTimes times = rec->times();
            o.set("delay", animationTimeValue(*rec, times.delay));
            o.set("endDelay", animationTimeValue(*rec, times.endDelay));
            o.set("duration", animationTimeValue(*rec, times.duration));
        }
        o.set("activeDuration", animationTimeValue(*rec, rec->activeDuration()));
        o.set("endTime", animationTimeValue(*rec, rec->endTimeMs()));
        std::optional<double> local = rec->state == dom::WebAnimState::Idle
                                          ? std::nullopt
                                          : rec->currentTimeMs(eng->clock().now());
        dom::WebAnimProgress at;
        if (local && dom::effectProgress(*rec, *local, at)) {
            o.set("localTime", animationTimeValue(*rec, *local));
            o.set("progress", ev::fromDouble(at.progress));
            o.set("currentIteration", ev::fromDouble(at.iteration));
        } else {
            o.set("localTime", local ? animationTimeValue(*rec, *local) : ev::null());
            o.set("progress", ev::null());
            o.set("currentIteration", ev::null());
        }
        return o.get();
    });

    // updateTiming(partial EffectTiming): re-time the effect as it runs. On a
    // CSS animation the members set here stop following its animation-*
    // longhands (CSS Animations 2 §4.3).
    b.def("updateTiming", 1, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent me(self);
        Held h = heldBy(self);
        if (!h.rec) return ev::undefined();
        dom::WebAnimEffect timing;
        copyTiming(timing, *h.rec);
        EffectOptions given;
        readEffectTiming(argAt(a, 0), "timing", timing, given);
        // Reading the members ran script getters: find the record again.
        h = heldBy(me.get());
        if (!h.rec) return ev::undefined();
        copyTiming(*h.rec, timing);
        if (h.rec->isCssAnimation) h.rec->cssTimingOverride |= given.mask;
        changed(h);
        return ev::undefined();
    });
}

void decorateKeyframeEffectProto(ObjectBuilder& b) {
    b.accessor("target",
               [](Value self, std::span<const Value>) -> Value {
                   dom::Element* el = targetOf(heldBy(self));
                   return el ? hostElementValue(el) : ev::null();
               },
               [](Value self, std::span<const Value> a) -> Value {
                   dom::Element* el = readTarget(argAt(a, 0));
                   const Held h = heldBy(self);
                   if (!h.rec) return ev::undefined();
                   aimAt(h, el, h.rec->pseudo);
                   if (!h.mgr) h.es->target.set(el ? argAt(a, 0) : ev::undefined());
                   return ev::undefined();
               });
    b.accessor("pseudoElement",
               [](Value self, std::span<const Value>) -> Value {
                   const Held h = heldBy(self);
                   if (!h.rec || h.rec->pseudo == dom::PseudoId::None) return ev::null();
                   return ev::fromUtf8(dom::pseudoName(h.rec->pseudo));
               },
               [](Value self, std::span<const Value> a) -> Value {
                   const ev::Persistent me(self);
                   const Value v = argAt(a, 0);
                   dom::PseudoId pseudo = dom::PseudoId::None;
                   if (!ev::isNull(v) && !ev::isUndefined(v)) {
                       const ev::Persistent text(ev::fromUtf8(hostDomString(v)));
                       pseudo = readPseudoElement(text.get());
                   }
                   const Held h = heldBy(me.get());
                   if (h.rec) aimAt(h, targetOf(h), pseudo);
                   return ev::undefined();
               });
    b.accessor("composite",
               [](Value self, std::span<const Value>) -> Value {
                   const Held h = heldBy(self);
                   return ev::fromUtf8(h.rec ? compositeName(h.rec->composite, "replace") : "replace");
               },
               [](Value self, std::span<const Value> a) -> Value {
                   const ev::Persistent me(self);
                   const std::string text = hostDomString(argAt(a, 0));
                   const Held h = heldBy(me.get());
                   if (!h.rec) return ev::undefined();
                   if (text == "replace") h.rec->composite = dom::WebAnimComposite::Replace;
                   else if (text == "add") h.rec->composite = dom::WebAnimComposite::Add;
                   else if (text == "accumulate") h.rec->composite = dom::WebAnimComposite::Accumulate;
                   else return ev::undefined();
                   if (h.rec->isCssAnimation) h.rec->cssTimingOverride |= dom::kTimingComposite;
                   markTarget(h);
                   return ev::undefined();
               });
    b.accessor("iterationComposite",
               [](Value self, std::span<const Value>) -> Value {
                   const Held h = heldBy(self);
                   return ev::fromUtf8(h.rec && h.rec->accumulateIterations ? "accumulate" : "replace");
               },
               [](Value self, std::span<const Value> a) -> Value {
                   const ev::Persistent me(self);
                   const std::string text = hostDomString(argAt(a, 0));
                   const Held h = heldBy(me.get());
                   if (!h.rec || (text != "replace" && text != "accumulate")) return ev::undefined();
                   h.rec->accumulateIterations = text == "accumulate";
                   markTarget(h);
                   return ev::undefined();
               });

    b.def("getKeyframes", 0, [](Value self, std::span<const Value>) -> Value {
        const Held h = heldBy(self);
        if (!h.rec) return makeEmptyArray();
        // A copy: building the objects allocates, and nothing may hold a
        // pointer into the record across that.
        std::vector<dom::WebAnimKeyframe> frames = h.rec->keyframes;
        const bool markup = h.rec->isCssAnimation || h.rec->isCssTransition;
        dom::Element* el = targetOf(h);
        if (el && h.rec->isCssAnimation && !frames.empty() && !(h.rec->cssTimingOverride & dom::kTimingKeyframes)) {
            // (A pseudo-element inherits from its element.)
            const dom::Element* up = h.rec->pseudo == dom::PseudoId::None ? el->parentElement() : el;
            frames = dom::computedKeyframes(*h.rec, dom::styleUnderAnimations(el, h.rec->pseudo),
                                            up ? &up->computedStyle() : nullptr);
        }
        return hostArrayOf(frames.size(), [&](size_t i) {
            const dom::WebAnimKeyframe& kf = frames[i];
            ObjectBuilder o;
            const double given = markup && std::isnan(kf.specifiedOffset) ? kf.offset : kf.specifiedOffset;
            o.set("offset", !kf.rangeName.empty() ? keyframeRangeValue(kf)
                            : std::isnan(given)   ? ev::null()
                                                  : ev::fromDouble(given));
            o.set("computedOffset", kf.placed ? ev::fromDouble(kf.offset) : ev::null());
            o.set("easing", ev::fromUtf8(kf.hasEasing ? kf.easing.toString() : "linear"));
            o.set("composite", ev::fromUtf8(compositeName(kf.composite, "auto")));
            for (const auto& [prop, value] : kf.declared.empty() ? kf.props : kf.declared)
                o.set(scriptName(prop).c_str(), ev::fromUtf8(value));
            return o.get();
        });
    });

    b.def("setKeyframes", 1, [](Value self, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::throwTypeError("setKeyframes: keyframes (or null) are needed");
        const ev::Persistent me(self);
        std::vector<dom::WebAnimKeyframe> frames = readKeyframes(a[0]);
        const Held h = heldBy(me.get());
        if (!h.rec) return ev::undefined();
        h.rec->keyframes = std::move(frames);
        h.rec->implicitKeyframeEasing = {};
        if (h.rec->isCssAnimation) h.rec->cssTimingOverride |= dom::kTimingKeyframes;
        changed(h);
        return ev::undefined();
    });
}

}  // namespace

double roundedTime(double ms) { return std::isfinite(ms) ? std::round(ms * 1e6) / 1e6 : ms; }

double documentTimelineOrigin() {
    auto& st = hostContext().slot<WebAnimationsTimelineState>(HostSlot::WebAnimations);
    if (!st.origin) {
        engine::Engine* eng = hostEngine();
        if (!eng) return 0;
        const double origin = eng->clock().now() - hostClockMs();
        if (!hostClockFramed()) return origin;  // the first frame sets the page's clock
        st.origin = origin;
    }
    return *st.origin;
}

Value documentTimelineValue() {
    auto& st = hostContext().slot<WebAnimationsTimelineState>(HostSlot::WebAnimations);
    if (!st.documentTimeline) st.documentTimeline = std::make_unique<ev::Persistent>(makeDocumentTimeline(0));
    return st.documentTimeline->get();
}

bool isDocumentTimeline(Value v) { return g_documentTimelineClass.isInstance(v); }

double originOfTimeline(Value v) {
    auto* st = static_cast<DocumentTimelineState*>(g_documentTimelineClass.unwrap(v));
    return st ? st->origin : 0.0;
}

bool isAnimationEffect(Value v) { return g_animationEffectClass.unwrap(v) != nullptr; }

void installTimelineAndEffectClasses() {
    g_animationTimelineClass.install("AnimationTimeline", 0, nullptr, decorateTimelineProto);
    g_documentTimelineClass.install("DocumentTimeline", 0, documentTimelineConstructor, nullptr);
    g_documentTimelineClass.inherit(g_animationTimelineClass);
    installScrollTimelineClasses(g_animationTimelineClass);
    g_animationEffectClass.install("AnimationEffect", 0, nullptr, decorateAnimationEffectProto);
    g_keyframeEffectClass.install("KeyframeEffect", 1, keyframeEffectConstructor, decorateKeyframeEffectProto);
    g_keyframeEffectClass.inherit(g_animationEffectClass);
}

Value effectValueFor(AnimationState* st) {
    if (const Held h = recordOf(st); h.rec && !h.rec->hasEffect) return ev::null();
    if (!st->effectState) {
        auto* es = new EffectState();
        es->anim = st;
        st->effectState = es;
        st->effect.set(makeEffectValue(es));
    }
    return st->effect.get();
}

void setAnimationEffect(AnimationState* st, Value effect) {
    auto* es = static_cast<EffectState*>(g_animationEffectClass.unwrap(effect));
    if (es && es->anim == st) return;
    const ev::Persistent value(effect);
    if (es && es->anim) {
        // It comes away from the animation it was the effect of.
        const Held from = recordOf(es->anim);
        releaseEffect(from.es ? from : Held{es, nullptr, nullptr});
        if (from.rec) putEffect(from, {}, false);
    }
    const Held h = recordOf(st);
    if (!h.rec) return;
    if (h.es) releaseEffect(h);
    if (!es) {
        putEffect(h, {}, false);
        return;
    }
    dom::WebAnimEffect data = es->own ? static_cast<const dom::WebAnimEffect&>(*es->own) : dom::WebAnimEffect{};
    es->own.reset();
    es->target.set(ev::undefined());
    es->anim = st;
    st->effectState = es;
    st->effect.set(value.get());
    putEffect(h, std::move(data), true);
}

void forgetAnimation(AnimationState* st) {
    if (!st->effectState) return;
    const Held h = recordOf(st);
    EffectState* es = st->effectState;
    es->own = freeRecord();
    if (h.rec) static_cast<dom::WebAnimEffect&>(*es->own) = *h.rec;
    es->anim = nullptr;
    st->effectState = nullptr;
}

} // namespace bro::bronze_host
