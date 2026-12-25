// document.timeline and the KeyframeEffect behind `anim.effect` — the timing
// as given (getTiming), as it stands now (getComputedTiming), the keyframes
// (getKeyframes), and re-timing (updateTiming). The effect is a view over the
// engine record, not a copy, so it always reads the animation's current state
// — including a CSS animation's, whose record the markup keeps up to date.

#include "bronze_host/host_web_animations_internal.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "dom/element.h"
#include "dom/css_easing.h"
#include "dom/web_animations.h"
#include "engine/engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// document.timeline — the DocumentTimeline every animation runs on. Its
// currentTime is the engine's scaled clock (bro.time), the same clock a
// record's startTime is expressed in, so
//     anim.currentTime == (document.timeline.currentTime - anim.startTime) * rate
// holds for a running animation.
// ---------------------------------------------------------------------------
HostClass g_animationTimelineClass;
HostClass g_documentTimelineClass;

struct WebAnimationsTimelineState {
    std::unique_ptr<ev::Persistent> documentTimeline;
};

struct EffectState {
    uint64_t id = 0;
};
HostClass g_animationEffectClass;
HostClass g_keyframeEffectClass;

dom::WebAnimation* effectRecord(Value self) {
    auto* es = static_cast<EffectState*>(g_animationEffectClass.unwrap(self));
    engine::Engine* eng = hostEngine();
    if (!es || !eng) return nullptr;
    dom::WebAnimationManager* mgr = eng->webAnimationManagerOf(es->id);
    return mgr ? mgr->find(es->id) : nullptr;
}

// The manager holding animation `id` (the app document's, an iframe's, a
// window's), or null.
dom::WebAnimationManager* managerOf(uint64_t id) {
    engine::Engine* eng = hostEngine();
    return eng ? eng->webAnimationManagerOf(id) : nullptr;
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

std::string kebabToCamel(const std::string& s) {
    std::string out;
    bool up = false;
    for (char c : s) {
        if (c == '-') { up = true; continue; }
        out.push_back(up ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c);
        up = false;
    }
    return out;
}

// EffectTiming members, shared by getTiming and getComputedTiming.
void setTimingMembers(ObjectBuilder& o, const dom::WebAnimation& rec) {
    o.set("delay", ev::fromDouble(rec.delay));
    o.set("endDelay", ev::fromDouble(rec.endDelay));
    o.set("fill", ev::fromUtf8(fillName(rec.fill)));
    o.set("iterationStart", ev::fromDouble(0));
    o.set("iterations", ev::fromDouble(rec.iterations));
    o.set("duration", ev::fromDouble(rec.duration));
    o.set("direction", ev::fromUtf8(directionName(rec.direction)));
    o.set("easing", ev::fromUtf8(rec.easing.toString()));
}

// Web Animations §4.8-4.10: phase, overall / simple iteration progress, the
// current iteration, direction, then the effect easing. False when the
// effect is not in effect (outside its active interval with no fill there).
bool computedProgress(const dom::WebAnimation& rec, double localTime,
                      double& progress, double& iteration) {
    const dom::WebAnimTimes times = rec.times();
    const double active = rec.activeDuration();
    const double beforeEnd = std::max(std::min(times.delay, rec.endTimeMs()), 0.0);
    const double activeEnd = std::max(std::min(times.delay + active, rec.endTimeMs()), 0.0);
    // At a progress timeline's own ends the active interval includes its ends.
    const bool atLimit = rec.atTimelineLimit();
    if (atLimit && std::fabs(localTime - beforeEnd) < 1e-6) localTime = beforeEnd;
    if (atLimit && std::fabs(localTime - activeEnd) < 1e-6) localTime = activeEnd;
    double activeTime;
    bool after = false;
    bool before = false;
    if (localTime < beforeEnd) {
        if (!rec.fillsBackwards()) return false;
        before = true;
        activeTime = std::max(localTime - times.delay, 0.0);
    } else if (localTime >= activeEnd && std::isfinite(active)) {
        if (!rec.fillsForwards() && !(atLimit && localTime == activeEnd)) return false;
        after = true;
        activeTime = std::max(std::min(localTime - times.delay, active), 0.0);
    } else {
        activeTime = localTime - times.delay;
    }

    double overall = times.duration == 0 ? (after ? rec.iterations : 0.0)
                                         : activeTime / times.duration;
    // (Fitting times to a range rounds: a whole count of iterations stays one.)
    if (rec.timeline && std::fabs(overall - std::round(overall)) < 1e-9) overall = std::round(overall);
    double simple = std::isfinite(overall) ? std::fmod(overall, 1.0) : std::fmod(rec.iterations, 1.0);
    if (simple == 0 && (after || localTime >= beforeEnd) && activeTime == active &&
        rec.iterations != 0) {
        simple = 1.0;
    }
    if (after && !std::isfinite(rec.iterations)) {
        iteration = INFINITY;
    } else if (simple == 1.0) {
        iteration = std::floor(overall) - 1.0;
        if (iteration < 0) iteration = 0;
    } else {
        iteration = std::floor(overall);
    }

    bool reversed = false;
    switch (rec.direction) {
        case dom::WebAnimDirection::Reverse: reversed = true; break;
        case dom::WebAnimDirection::Alternate:
            reversed = std::isfinite(iteration) && std::fmod(iteration, 2.0) == 1.0;
            break;
        case dom::WebAnimDirection::AlternateReverse:
            reversed = !(std::isfinite(iteration) && std::fmod(iteration, 2.0) == 1.0);
            break;
        default: break;
    }
    const double directed = reversed ? 1.0 - simple : simple;
    progress = rec.easing.apply(static_cast<float>(directed), before);
    if (rec.easing.kind == dom::TimingFunction::Kind::Cubic) {
        // A cubic curve starts at 0 and ends at 1 exactly; steps() and
        // linear() report what they compute at the ends.
        if (directed <= 0.0) progress = 0.0;
        if (directed >= 1.0) progress = 1.0;
    }
    return true;
}

void decorateTimelineProto(ObjectBuilder& b) {
    b.accessor("currentTime",
               [](Value, std::span<const Value>) -> Value {
                   engine::Engine* eng = hostEngine();
                   return eng ? ev::fromDouble(eng->clock().now()) : ev::null();
               },
               nullptr);
}

void decorateKeyframeEffectProto(ObjectBuilder& b) {
    b.accessor("target",
               [](Value self, std::span<const Value>) -> Value {
                   dom::WebAnimation* rec = effectRecord(self);
                   dom::WebAnimationManager* mgr = rec ? managerOf(rec->id) : nullptr;
                   if (!rec || !mgr) return ev::null();
                   dom::Element* el = mgr->resolveElement(*rec);
                   return el ? hostElementValue(el) : ev::null();
               },
               nullptr);
    b.accessor("pseudoElement", [](Value self, std::span<const Value>) -> Value {
                   dom::WebAnimation* rec = effectRecord(self);
                   if (!rec || rec->pseudo == dom::PseudoId::None) return ev::null();
                   return ev::fromUtf8(dom::pseudoName(rec->pseudo));
               },
               nullptr);
    b.accessor("composite", [](Value, std::span<const Value>) { return ev::fromUtf8("replace"); },
               nullptr);

    b.def("getTiming", 0, [](Value self, std::span<const Value>) -> Value {
        dom::WebAnimation* rec = effectRecord(self);
        ObjectBuilder o;
        if (rec) setTimingMembers(o, *rec);
        return o.get();
    });

    b.def("getComputedTiming", 0, [](Value self, std::span<const Value>) -> Value {
        dom::WebAnimation* rec = effectRecord(self);
        engine::Engine* eng = hostEngine();
        ObjectBuilder o;
        if (!rec || !eng) return o.get();
        setTimingMembers(o, *rec);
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
        double progress = 0, iteration = 0;
        if (local && computedProgress(*rec, *local, progress, iteration)) {
            o.set("localTime", animationTimeValue(*rec, *local));
            o.set("progress", ev::fromDouble(progress));
            o.set("currentIteration", ev::fromDouble(iteration));
        } else {
            o.set("localTime", local ? animationTimeValue(*rec, *local) : ev::null());
            o.set("progress", ev::null());
            o.set("currentIteration", ev::null());
        }
        return o.get();
    });

    b.def("getKeyframes", 0, [](Value self, std::span<const Value>) -> Value {
        dom::WebAnimation* rec = effectRecord(self);
        if (!rec) return makeEmptyArray();
        // A copy: building the objects allocates, and nothing may hold a
        // pointer into the record across that.
        const std::vector<dom::WebAnimKeyframe> frames = rec->keyframes;
        return hostArrayOf(frames.size(), [&frames](size_t i) {
            const dom::WebAnimKeyframe& kf = frames[i];
            ObjectBuilder o;
            o.set("offset", kf.rangeName.empty() ? ev::fromDouble(kf.offset) : keyframeRangeValue(kf));
            o.set("computedOffset", kf.placed ? ev::fromDouble(kf.offset) : ev::null());
            o.set("easing", ev::fromUtf8(kf.hasEasing ? kf.easing.toString() : "linear"));
            o.set("composite", ev::fromUtf8("auto"));
            for (const auto& [prop, value] : kf.props) {
                o.set(kebabToCamel(prop).c_str(), ev::fromUtf8(value));
            }
            return o.get();
        });
    });

    // updateTiming(partial EffectTiming): re-time the running effect. On a
    // CSS animation the members set here stop following its animation-*
    // longhands (CSS Animations 2 §4.3).
    b.def("updateTiming", 1, [](Value self, std::span<const Value> a) -> Value {
        dom::WebAnimation* rec = effectRecord(self);
        engine::Engine* eng = hostEngine();
        if (!rec || !eng) return ev::undefined();
        Value arg = a.empty() ? ev::undefined() : a[0];
        if (ev::isUndefined(arg) || ev::isNull(arg)) return ev::undefined();
        if (!ev::isObject(arg)) return ev::throwTypeError("updateTiming: timing must be an object");
        const uint64_t id = rec->id;
        dom::WebAnimation scratch;
        scratch.duration = rec->duration;
        scratch.delay = rec->delay;
        scratch.endDelay = rec->endDelay;
        scratch.iterations = rec->iterations;
        scratch.direction = rec->direction;
        scratch.fill = rec->fill;
        scratch.easing = rec->easing;
        uint32_t mask = 0;
        std::string error;
        if (!parseEffectTiming(arg, scratch, mask, error, nullptr))
            return ev::throwTypeError(("updateTiming: " + error).c_str());
        // Reading the members ran script getters: find the record again.
        dom::WebAnimationManager* mgr = eng->webAnimationManagerOf(id);
        rec = mgr ? mgr->find(id) : nullptr;
        if (!rec) return ev::undefined();
        rec->duration = scratch.duration;
        rec->delay = scratch.delay;
        rec->endDelay = scratch.endDelay;
        rec->iterations = scratch.iterations;
        rec->direction = scratch.direction;
        rec->fill = scratch.fill;
        rec->easing = scratch.easing;
        if (rec->isCssAnimation) rec->cssTimingOverride |= mask;
        mgr->timingChanged(*rec, eng->clock().now());
        if (auto* el = mgr->resolveElement(*rec)) el->markDirty();
        return ev::undefined();
    });
}

}  // namespace

bool parseEffectTiming(Value objIn, dom::WebAnimation& a, uint32_t& setMask,
                       std::string& error, std::string* id) {
    const Rooted opt(objIn);  // each property read allocates

    Value durVal = ev::getProperty(opt, "duration");
    if (ev::isNumber(durVal)) {
        double d = ev::toDouble(durVal);
        if (!(d >= 0)) { error = "duration must be a non-negative number"; return false; }
        a.duration = d;
        setMask |= dom::kTimingDuration;
    } else if (ev::isString(durVal)) {
        if (ev::toUtf8(durVal) != "auto") { error = "duration must be a number or 'auto'"; return false; }
        a.duration = 0;
        setMask |= dom::kTimingDuration;
    }

    Value delVal = ev::getProperty(opt, "delay");
    if (ev::isNumber(delVal)) {
        double d = ev::toDouble(delVal);
        if (!std::isfinite(d)) { error = "delay must be finite"; return false; }
        a.delay = d;
        setMask |= dom::kTimingDelay;
    }

    Value endDelVal = ev::getProperty(opt, "endDelay");
    if (ev::isNumber(endDelVal)) {
        double d = ev::toDouble(endDelVal);
        if (!std::isfinite(d)) { error = "endDelay must be finite"; return false; }
        a.endDelay = d;
        setMask |= dom::kTimingEndDelay;
    }

    Value iterVal = ev::getProperty(opt, "iterations");
    if (ev::isNumber(iterVal)) {
        double d = ev::toDouble(iterVal);
        if (std::isnan(d) || d < 0) { error = "iterations must be a non-negative number"; return false; }
        a.iterations = d;
        setMask |= dom::kTimingIterations;
    }

    Value dirVal = ev::getProperty(opt, "direction");
    if (ev::isString(dirVal)) {
        std::string dir = ev::toUtf8(dirVal);
        if (dir == "normal") a.direction = dom::WebAnimDirection::Normal;
        else if (dir == "reverse") a.direction = dom::WebAnimDirection::Reverse;
        else if (dir == "alternate") a.direction = dom::WebAnimDirection::Alternate;
        else if (dir == "alternate-reverse") a.direction = dom::WebAnimDirection::AlternateReverse;
        else { error = "invalid direction '" + dir + "'"; return false; }
        setMask |= dom::kTimingDirection;
    }

    Value fillVal = ev::getProperty(opt, "fill");
    if (ev::isString(fillVal)) {
        std::string fill = ev::toUtf8(fillVal);
        if (fill == "none" || fill == "auto") a.fill = dom::WebAnimFill::None;
        else if (fill == "forwards") a.fill = dom::WebAnimFill::Forwards;
        else if (fill == "backwards") a.fill = dom::WebAnimFill::Backwards;
        else if (fill == "both") a.fill = dom::WebAnimFill::Both;
        else { error = "invalid fill '" + fill + "'"; return false; }
        setMask |= dom::kTimingFill;
    }

    Value easeVal = ev::getProperty(opt, "easing");
    if (ev::isString(easeVal)) {
        std::string easing = ev::toUtf8(easeVal);
        if (!dom::tryParseEasing(easing, a.easing)) {
            error = "invalid easing '" + easing + "'";
            return false;
        }
        setMask |= dom::kTimingEasing;
    }

    if (id) {
        Value idVal = ev::getProperty(opt, "id");
        if (ev::isString(idVal)) *id = ev::toUtf8(idVal);
    }
    return true;
}

Value documentTimelineValue() {
    auto& st = hostContext().slot<WebAnimationsTimelineState>(HostSlot::WebAnimations);
    if (!st.documentTimeline) {
        st.documentTimeline = std::make_unique<ev::Persistent>(
            // (a payload, if an empty one, so the class knows it: isDocumentTimeline)
            g_documentTimelineClass.make(&g_documentTimelineClass, [](void*) {}));
    }
    return st.documentTimeline->get();
}

bool isDocumentTimeline(Value v) { return g_documentTimelineClass.isInstance(v); }

void installTimelineAndEffectClasses() {
    g_animationTimelineClass.install("AnimationTimeline", 0, nullptr, decorateTimelineProto);
    g_documentTimelineClass.install("DocumentTimeline", 0, nullptr, nullptr);
    g_documentTimelineClass.inherit(g_animationTimelineClass);
    installScrollTimelineClasses(g_animationTimelineClass);
    g_animationEffectClass.install("AnimationEffect", 0, nullptr, nullptr);
    g_keyframeEffectClass.install("KeyframeEffect", 0, nullptr, decorateKeyframeEffectProto);
    g_keyframeEffectClass.inherit(g_animationEffectClass);
}

Value effectValueFor(AnimationState* st) {
    if (ev::isUndefined(st->effect.get())) {
        auto* es = new EffectState();
        es->id = st->id;
        st->effect.set(g_keyframeEffectClass.make(es, [](void* p) {
            delete static_cast<EffectState*>(p);
        }));
    }
    return st->effect.get();
}

} // namespace bro::bronze_host
