#include "bronze_host/host_web_animations.h"
#include "bronze_host/host_web_animations_internal.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_globals_internal.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/control_state.h"
#include "dom/css_easing.h"
#include "dom/css_transitions.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "dom/web_animations.h"
#include "engine/engine.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <optional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

HostClass g_animationClass;
// CSSAnimation: the object a CSS @keyframes animation is seen through — an
// Animation with an animationName (CSS Animations 2).
HostClass g_cssAnimationClass;
// CSSTransition: a running CSS transition — an Animation with a
// transitionProperty (CSS Transitions 2).
HostClass g_cssTransitionClass;

std::unordered_map<uint64_t, AnimationState*>& liveStates() {
    static auto* m = new std::unordered_map<uint64_t, AnimationState*>();
    return *m;
}

std::unordered_map<uint64_t, ev::Persistent>& strongPins() {
    static auto* m = new std::unordered_map<uint64_t, ev::Persistent>();
    return *m;
}

void animationFinalizer(void* ptr) {
    auto* st = static_cast<AnimationState*>(ptr);
    if (!st) return;
    liveStates().erase(st->id);
    strongPins().erase(st->id);
    engine::Engine* eng = hostEngine();
    if (eng && dom::WebAnimationManager::isLive(&eng->webAnimationManager())) {
        forgetAnimation(st);
        if (dom::WebAnimationManager* mgr = eng->webAnimationManagerOf(st->id))
            mgr->releaseFromWrapper(st->id);
    }
    delete st;
}

void resolveFinishedPromise(AnimationState* st, Value animObj) {
    if (ev::isUndefined(st->finishedPromise.get()) || st->promiseSettled) return;
    st->promiseSettled = true;
    ev::resolvePromise(st->finishedPromise.get(), animObj);
}

void rejectFinishedPromise(AnimationState* st) {
    if (ev::isUndefined(st->finishedPromise.get()) || st->promiseSettled) return;
    st->promiseSettled = true;
    Value err = hostMakeDomError("AbortError", "The animation was aborted");
    ev::rejectPromise(st->finishedPromise.get(), err);
}

AnimationState* stateOf(Value self);
double timelineZero(const dom::WebAnimation& rec);

// A finish, cancel or remove that has happened: its event goes out before the
// next frame's callbacks (updateAnimationsAndSendEvents), whatever becomes of
// the animation until then.
struct PlaybackEvent {
    uint64_t id = 0;
    uint64_t compartment = 0;
    const char* type = "";
    double when = 0;  // on the engine's clock, the order of dispatch
    ev::Persistent animation;
    ev::Persistent currentTime;
    ev::Persistent timelineTime;
};

std::vector<PlaybackEvent>& playbackEvents() {
    static auto* v = new std::vector<PlaybackEvent>();
    return *v;
}

void queuePlaybackEvent(AnimationState* st, Value animObj, const char* type, std::optional<double> currentTime,
                        double when) {
    PlaybackEvent e;
    e.id = st->id;
    e.compartment = st->compartment;
    e.type = type;
    e.when = when;
    e.animation = ev::Persistent(animObj);
    e.currentTime = ev::Persistent(ev::null());
    e.timelineTime = ev::Persistent(ev::null());
    engine::Engine* eng = hostEngine();
    dom::WebAnimationManager* mgr = eng ? eng->webAnimationManagerOf(st->id) : nullptr;
    if (const dom::WebAnimation* rec = mgr ? mgr->find(st->id) : nullptr) {
        if (currentTime) e.currentTime.set(animationTimeValue(*rec, *currentTime));
        if (rec->timeline) {
            if (rec->timeline->last().active) e.timelineTime.set(animationTimeValue(*rec, rec->timeline->last().percent));
        } else if (!rec->noTimeline) {
            e.timelineTime.set(animationTimeValue(*rec, eng->clock().now() - timelineZero(*rec)));
        }
    }
    playbackEvents().push_back(std::move(e));
    // An idle page's next frame comes for it.
    postHostTask([] {});
}

void sendPlaybackEvent(const PlaybackEvent& e) {
    CompartmentScope scope(compartmentById(e.compartment));
    // (A record gone with its document fires nothing.)
    engine::Engine* eng = hostEngine();
    if (!scope.entered() || !eng || !eng->webAnimationManagerOf(e.id)) return;
    ev::GlobalValue eventG = ev::globalValue("AnimationPlaybackEvent");
    if (!eventG.found || !ev::isFunction(eventG.value)) return;
    const ev::Persistent ctor(eventG.value);
    const ev::Persistent type(ev::fromUtf8(e.type));
    const ev::Persistent init(ev::createObject());
    ev::setProperty(init.get(), "currentTime", e.currentTime.get());
    ev::setProperty(init.get(), "timelineTime", e.timelineTime.get());
    const Value made[2] = {type.get(), init.get()};
    ev::CallResult event = ev::construct(ctor.get(), std::span<const Value>(made, 2));
    if (event.thrown || !ev::isObject(event.value)) return;
    const ev::Persistent eventP(event.value);
    const ev::Persistent dispatch(ev::getProperty(e.animation.get(), "dispatchEvent"));
    if (!ev::isFunction(dispatch.get())) return;
    const Value args[1] = {eventP.get()};
    ev::CallResult r = ev::call(dispatch.get(), e.animation.get(), std::span<const Value>(args, 1));
    if (r.thrown) reportBronzeError(e.type, r.value);
}

void settleFinish(AnimationState* st, Value animObjIn) {
    if (st->finishDelivered) return;
    st->finishDelivered = true;
    // Resolving the promise allocates; what follows needs the object's
    // post-resolve address.
    ev::Persistent animP(animObjIn);
    resolveFinishedPromise(st, animP.get());
    engine::Engine* eng = hostEngine();
    dom::WebAnimationManager* mgr = eng ? eng->webAnimationManagerOf(st->id) : nullptr;
    const dom::WebAnimation* rec = mgr ? mgr->find(st->id) : nullptr;
    if (!rec) return;
    const uint64_t id = st->id;
    // One on a progress timeline can finish again.
    const bool again = rec->timeline != nullptr;
    queuePlaybackEvent(st, animP.get(), "finish", rec->currentTimeMs(eng->clock().now()),
                       rec->scheduledAt(rec->playbackRate < 0 ? 0.0 : rec->endTimeMs()));
    if (!again) strongPins().erase(id);
}

// cancel(): reject `finished` (and replace it with a fresh pending promise on
// the next read), queue the cancel event, release the pin.
void settleCancel(AnimationState* st, Value animObjIn) {
    ev::Persistent selfP(animObjIn);
    rejectFinishedPromise(st);
    st->finishedPromise.set(ev::undefined());
    st->promiseSettled = false;
    st->finishDelivered = false;
    // The play or pause it was waiting for will not come.
    if (!st->readyResolved && !ev::isUndefined(st->readyPromise.get())) {
        ev::rejectPromise(st->readyPromise.get(), hostMakeDomError("AbortError", "The animation was aborted"));
        st->readyPromise.set(ev::undefined());
    }
    engine::Engine* eng = hostEngine();
    queuePlaybackEvent(st, selfP.get(), "cancel", std::nullopt, eng ? eng->clock().now() : 0.0);
    strongPins().erase(st->id);
}

// The native side of an Animation method call: its state, the engine, and
// the record (any may be null).
struct Call {
    AnimationState* st = nullptr;
    engine::Engine* eng = nullptr;
    // The manager holding it: the app document's, or an iframe's or a
    // secondary window's (Engine::webAnimationManagerOf). Set with rec.
    dom::WebAnimationManager* mgr = nullptr;
    dom::WebAnimation* rec = nullptr;
};

// The receiver's state, or null when `self` is not an Animation (or a
// CSSAnimation / CSSTransition): a method borrowed onto another object, as
// `Animation.prototype.play.call(other)`, must not read that object's handle.
// An Animation is a real EventTarget (bronze's, whose addEventListener and
// dispatchEvent work only on one), given Animation's prototype; its native
// state is the host handle it holds under this key, which owns the state and
// frees it (animationFinalizer) when the Animation is collected.
constexpr const char* kAnimationHandleKey = "__broAnimationState";

AnimationState* stateOf(Value self) {
    if (!ev::isObject(self)) return nullptr;
    Value handle = ev::getProperty(self, kAnimationHandleKey);
    return static_cast<AnimationState*>(g_animationClass.unwrap(handle));
}

Call callOf(Value self) {
    Call c;
    c.st = stateOf(self);
    c.eng = hostEngine();
    if (c.st && c.eng) c.mgr = c.eng->webAnimationManagerOf(c.st->id);
    if (c.mgr) c.rec = c.mgr->find(c.st->id);
    return c;
}

void markTargetDirty(const Call& c) {
    if (!c.rec || !c.mgr) return;
    if (auto* el = c.mgr->resolveElement(*c.rec)) el->markDirty();
}

// The engine time its timeline calls 0 (in percent, 0 is 0).
double timelineZero(const dom::WebAnimation& rec) {
    return rec.timeline ? 0.0 : documentTimelineOrigin() + rec.timelineOrigin;
}

const char* replaceStateName(dom::WebAnimReplaceState s) {
    switch (s) {
        case dom::WebAnimReplaceState::Removed: return "removed";
        case dom::WebAnimReplaceState::Persisted: return "persisted";
        default: return "active";
    }
}

} // namespace

AnimationState* animationStateOf(Value self) { return stateOf(self); }

void pinAnimation(AnimationState* st) { strongPins()[st->id] = ev::Persistent(st->self.get()); }

void settleAnimationState(uint64_t id) {
    auto it = liveStates().find(id);
    engine::Engine* eng = hostEngine();
    dom::WebAnimationManager* mgr = eng ? eng->webAnimationManagerOf(id) : nullptr;
    const dom::WebAnimation* rec = mgr ? mgr->find(id) : nullptr;
    if (it == liveStates().end() || !rec) return;
    AnimationState* st = it->second;
    if (!rec->timeline && rec->state != dom::WebAnimState::Finished) {
        if (st->promiseSettled) {
            st->finishedPromise.set(ev::undefined());
            st->promiseSettled = false;
        }
        st->finishDelivered = false;
        if (rec->state != dom::WebAnimState::Idle) pinAnimation(st);
    }
    if (rec->pending != dom::WebAnimPending::None || st->readyResolved || ev::isUndefined(st->readyPromise.get())) return;
    st->readyResolved = true;
    ev::resolvePromise(st->readyPromise.get(), st->self.get());
}

Value wrapAnimation(uint64_t id, const std::string& name = "") {
    auto it = liveStates().find(id);
    if (it != liveStates().end()) {
        return it->second->self.get();
    }
    engine::Engine* eng = hostEngine();
    dom::WebAnimationManager* mgr = eng ? eng->webAnimationManagerOf(id) : nullptr;
    dom::WebAnimation* rec = mgr ? mgr->find(id) : nullptr;
    auto* st = new AnimationState();
    st->id = id;
    st->name = name;
    st->compartment = currentCompartmentId();
    HostClass& cls = rec && rec->isCssAnimation    ? g_cssAnimationClass
                     : rec && rec->isCssTransition ? g_cssTransitionClass
                                                   : g_animationClass;
    ev::Persistent handle(cls.make(st, animationFinalizer, ev::Finalize::Deferred));
    ev::GlobalValue etG = ev::globalValue("EventTarget");
    ev::CallResult made = etG.found ? ev::construct(etG.value, {}) : ev::CallResult{};
    if (!etG.found || made.thrown || !ev::isObject(made.value)) {
        LOG_ERROR("[bronze:Animation] EventTarget could not be constructed");
        return ev::undefined();
    }
    ev::Persistent target(made.value);
    ev::setPrototype(target.get(), cls.prototype());
    ev::defineProperty(target.get(), kAnimationHandleKey, handle.get(),
                       ev::PropertyAttributes{false, false, false});
    Value obj = target.get();
    st->self = ev::Persistent(obj);
    liveStates()[id] = st;
    if (mgr) {
        mgr->noteWrapped(id);
        rec = mgr->find(id);
        if (rec && (rec->state == dom::WebAnimState::Running ||
                    rec->state == dom::WebAnimState::Paused)) {
            strongPins()[id] = ev::Persistent(obj);
        }
    }
    return obj;
}

namespace {

// new Animation(effect = null, timeline = document.timeline)
Value animationConstructor(Value, std::span<const Value> a) {
    engine::Engine* eng = hostEngine();
    if (!eng) return ev::throwError("Animation: no engine");
    const Value effect = argAt(a, 0);
    const bool has = !ev::isUndefined(effect) && !ev::isNull(effect);
    if (has && !isAnimationEffect(effect)) return ev::throwTypeError("Animation: effect must be an AnimationEffect or null");
    std::shared_ptr<dom::ProgressTimeline> timeline;
    if (!parseTimelineValue(argAt(a, 1), timeline))
        return ev::throwTypeError("Animation: timeline must be an AnimationTimeline or null");
    // Of the document whose script made it (an iframe's, a window's, the app's).
    dom::WebAnimationManager& mgr = eng->webAnimationManagerFor(currentHostDocument());
    dom::WebAnimation& rec = mgr.create(nullptr, eng->clock().now());
    // It waits for play(), and has no effect until it is given one.
    mgr.cancelOp(rec);
    rec.settling = false;
    rec.hasEffect = false;
    const ev::Persistent animation(wrapAnimation(rec.id));
    AnimationState* st = stateOf(animation.get());
    if (!st) return animation.get();
    if (has) setAnimationEffect(st, argAt(a, 0));
    if (!ev::isUndefined(argAt(a, 1))) attachTimeline(animation.get(), argAt(a, 1), std::move(timeline));
    return animation.get();
}

void decorateAnimationProto(ObjectBuilder& b) {
    b.def("play", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        if (!c.mgr->play(*c.rec, c.eng->clock().now()))
            return ev::throwValue(hostMakeDomError("InvalidStateError", "play: an animation without an end cannot start from it"));
        c.rec->cssPlayOverride = true;  // animation-play-state no longer rules it
        if (c.rec->timeline) {
            if (c.st->promiseSettled) {
                c.st->finishedPromise.set(ev::undefined());
                c.st->promiseSettled = false;
            }
            c.st->finishDelivered = false;
        }
        settleAnimationState(c.st->id);
        strongPins()[c.st->id] = ev::Persistent(self_);
        markTargetDirty(c);
        return ev::undefined();
    });

    b.def("pause", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        if (!c.mgr->pause(*c.rec, c.eng->clock().now()))
            return ev::throwValue(hostMakeDomError("InvalidStateError", "pause: an animation without an end cannot be held at it"));
        c.rec->cssPlayOverride = true;
        settleAnimationState(c.st->id);
        markTargetDirty(c);
        return ev::undefined();
    });

    b.def("finish", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        if (c.rec->effectiveRate() == 0 ||
            (c.rec->effectiveRate() > 0 && !std::isfinite(c.rec->endTimeMs()))) {
            return ev::throwValue(hostMakeDomError("InvalidStateError", "Animation cannot be finished if playbackRate is 0 or end time is infinite"));
        }
        c.mgr->finishOp(*c.rec, c.eng->clock().now());
        settleAnimationState(c.st->id);
        markTargetDirty(c);
        settleFinish(c.st, self_);
        return ev::undefined();
    });

    b.def("cancel", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec || c.rec->state == dom::WebAnimState::Idle) return ev::undefined();
        c.mgr->cancelOp(*c.rec);
        markTargetDirty(c);
        settleCancel(c.st, self_);
        return ev::undefined();
    });

    b.def("reverse", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        if (!c.mgr->reverse(*c.rec, c.eng->clock().now()))
            return ev::throwValue(hostMakeDomError("InvalidStateError", "reverse: an animation without an end cannot start from it"));
        c.rec->cssPlayOverride = true;
        settleAnimationState(c.st->id);
        markTargetDirty(c);
        return ev::undefined();
    });

    // updatePlaybackRate(rate): the rate change without a jump. On a running
    // animation the rate is pending until the next tick (`playbackRate`
    // answers the old one, `pending` is true); otherwise it applies at once.
    b.def("updatePlaybackRate", 1, [](Value self_, std::span<const Value> a) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        double r = a.empty() ? 1.0 : ev::toDouble(a[0]);
        if (!std::isfinite(r)) return ev::throwTypeError("updatePlaybackRate: rate must be finite");
        c.mgr->updateRate(*c.rec, r, c.eng->clock().now());
        settleAnimationState(c.st->id);
        markTargetDirty(c);
        return ev::undefined();
    });

    // commitStyles(): write the effect's current values into the target's
    // inline style, so they outlast the animation (the idiom for keeping the
    // end state of a fill:'none' animation, or before cancel()).
    b.def("commitStyles", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        dom::WebAnimationManager& mgr = *c.mgr;
        dom::Element* el = mgr.resolveElement(*c.rec);
        if (!el) {
            return ev::throwValue(hostMakeDomError(
                "InvalidStateError", "commitStyles: the animation has no target element"));
        }
        if (c.rec->pseudo != dom::PseudoId::None) {
            return ev::throwValue(hostMakeDomError(
                "NoModificationAllowedError", "commitStyles: a pseudo-element has no style of its own to write to"));
        }
        const uint64_t id = c.st->id;
        c.eng->flushLayoutForRead(el->document());
        dom::WebAnimation* rec = mgr.find(id);
        el = rec ? mgr.resolveElement(*rec) : nullptr;
        if (!rec || !el) return ev::undefined();
        if (!dom::isConnected(el) || dom::inDisplayNoneSubtree(el)) {
            return ev::throwValue(hostMakeDomError(
                "InvalidStateError", "commitStyles: the target element is not rendered"));
        }
        std::vector<std::pair<std::string, std::string>> values;
        if (mgr.stackValues(*rec, dom::styleUnderAnimations(el), c.eng->clock().now(), values)) {
            for (const auto& [prop, value] : values) el->style().setProperty(prop, value);
        }
        return ev::undefined();
    });

    // persist(): exempt a finished fill-forwards animation from automatic
    // removal (or bring back one that was removed).
    b.def("persist", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        c.rec->replaceState = dom::WebAnimReplaceState::Persisted;
        markTargetDirty(c);
        return ev::undefined();
    });

    b.accessor("replaceState", [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        return ev::fromUtf8(c.rec ? replaceStateName(c.rec->replaceState) : "active");
    }, nullptr);

    b.accessor("playState", [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::fromUtf8("idle");
        return ev::fromUtf8(c.mgr->playState(*c.rec, c.eng->clock().now()));
    }, nullptr);

    b.accessor("playbackRate",
        [](Value self_, std::span<const Value>) {
            Call c = callOf(self_);
            return ev::fromDouble(c.rec ? c.rec->playbackRate : 1.0);
        },
        [](Value self_, std::span<const Value> a) {
            Call c = callOf(self_);
            if (c.rec) {
                double r = a.empty() ? 1.0 : ev::toDouble(a[0]);
                c.mgr->setRate(*c.rec, r, c.eng->clock().now());
                settleAnimationState(c.st->id);
                markTargetDirty(c);
            }
            return ev::undefined();
        });

    b.accessor("currentTime",
        [](Value self_, std::span<const Value>) {
            Call c = callOf(self_);
            if (!c.rec) return ev::null();
            auto ct = c.rec->currentTimeMs(c.eng->clock().now());
            return ct ? animationTimeValue(*c.rec, *ct) : ev::null();
        },
        [](Value self_, std::span<const Value> a) {
            Call c = callOf(self_);
            if (c.rec && !a.empty()) {
                double ct = 0;
                if (c.rec->timeline || ev::isObject(a[0])) {
                    if (!readAnimationTime(a[0], *c.rec, ct))
                        return ev::throwTypeError("Animation.currentTime: a percentage (CSSUnitValue) on a progress timeline, else milliseconds");
                } else {
                    ct = ev::toDouble(a[0]);
                }
                c.mgr->setCurrentTime(*c.rec, ct, c.eng->clock().now());
                settleAnimationState(c.st->id);
                markTargetDirty(c);
            }
            return ev::undefined();
        });

    // startTime: the timeline time at which currentTime was 0 — null while
    // idle, paused, or waiting to play.
    b.accessor("startTime",
        [](Value self_, std::span<const Value>) {
            Call c = callOf(self_);
            if (!c.rec || !c.rec->hasStartTime ||
                c.rec->state == dom::WebAnimState::Idle) {
                return ev::null();
            }
            return animationTimeValue(*c.rec, c.rec->startTime - timelineZero(*c.rec));
        },
        [](Value self_, std::span<const Value> a) {
            Call c = callOf(self_);
            double start = 0;
            if (!c.rec || a.empty()) return ev::undefined();
            if (ev::isNull(a[0])) c.mgr->setStartTime(*c.rec, std::nullopt, c.eng->clock().now());
            else if (readAnimationTime(a[0], *c.rec, start))
                c.mgr->setStartTime(*c.rec, start + timelineZero(*c.rec), c.eng->clock().now());
            else return ev::undefined();
            settleAnimationState(c.st->id);
            markTargetDirty(c);
            return ev::undefined();
        });

    decorateAnimationTimeline(b);

    b.accessor("effect", [](Value self_, std::span<const Value>) {
        auto* st = stateOf(self_);
        return st ? effectValueFor(st) : ev::null();
    }, [](Value self_, std::span<const Value> a) {
        const Value effect = argAt(a, 0);
        if (!ev::isNull(effect) && !ev::isUndefined(effect) && !isAnimationEffect(effect))
            return ev::throwTypeError("Animation.effect must be an AnimationEffect or null");
        if (auto* st = stateOf(self_)) setAnimationEffect(st, effect);
        return ev::undefined();
    });

    // overallProgress: how far through all its iterations it is, 0 to 1.
    b.accessor("overallProgress", [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec || !c.rec->hasEffect) return ev::null();
        const auto at = c.rec->currentTimeMs(c.eng->clock().now());
        if (!at) return ev::null();
        const double end = c.rec->endTimeMs();
        if (end == 0) return ev::fromDouble(*at < 0 ? 0.0 : 1.0);
        if (!std::isfinite(end)) return ev::fromDouble(0.0);
        return ev::fromDouble(std::clamp(*at / end, 0.0, 1.0));
    }, nullptr);

    b.accessor("ready", [](Value self_, std::span<const Value>) {
        auto* st = stateOf(self_);
        if (!st) return ev::null();
        Call c = callOf(self_);
        const bool pending = c.rec && c.rec->pending != dom::WebAnimPending::None;
        if (ev::isUndefined(st->readyPromise.get()) || (pending && st->readyResolved)) {
            ev::Persistent self(self_);
            st->readyPromise.set(ev::createPromise());
            st->readyResolved = false;
            if (!pending) {
                ev::resolvePromise(st->readyPromise.get(), self.get());
                st->readyResolved = true;
            }
        }
        return st->readyPromise.get();
    }, nullptr);

    b.accessor("pending", [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        return ev::fromBool(c.rec && c.rec->pending != dom::WebAnimPending::None);
    }, nullptr);

    b.accessor("id",
        [](Value self_, std::span<const Value>) {
            auto* st = stateOf(self_);
            return st ? ev::fromUtf8(st->name) : ev::fromUtf8("");
        },
        [](Value self_, std::span<const Value> a) {
            auto* st = stateOf(self_);
            if (st && !a.empty()) st->name = ev::toUtf8(a[0]);
            return ev::undefined();
        });

    b.accessor("finished", [](Value self_, std::span<const Value>) {
        auto* st = stateOf(self_);
        if (!st) return ev::null();
        Call c = callOf(self_);
        // Scrolled back from its end, it has yet to finish again.
        const bool again = st->promiseSettled && c.rec && c.rec->timeline &&
                           std::string(c.mgr->playState(*c.rec, 0)) != "finished";
        if (again || ev::isUndefined(st->finishedPromise.get())) {
            st->finishedPromise.set(ev::createPromise());
            st->promiseSettled = false;
            if (c.rec) {
                std::string ps = c.mgr->playState(*c.rec, c.eng->clock().now());
                if (ps == "finished") resolveFinishedPromise(st, self_);
            }
        }
        return st->finishedPromise.get();
    }, nullptr);

    // An on<type> handler is a listener whose place is where it was first
    // set: it calls whatever the slot holds then.
    auto handlerAccessor = [&b](const char* name, uint8_t bit, ev::Persistent AnimationState::*slot) {
        b.accessor(name,
            [slot](Value self_, std::span<const Value>) {
                auto* st = stateOf(self_);
                return (st && ev::isFunction((st->*slot).get())) ? (st->*slot).get() : ev::null();
            },
            [slot, bit, type = name + 2](Value self_, std::span<const Value> a) {
                auto* st = stateOf(self_);
                if (!st) return ev::undefined();
                const bool given = !a.empty() && ev::isFunction(a[0]);
                (st->*slot).set(given ? a[0] : ev::undefined());
                if (!given || (st->handlersListening & bit)) return ev::undefined();
                st->handlersListening |= bit;
                const ev::Persistent self(self_);
                const ev::Persistent add(ev::getProperty(self.get(), "addEventListener"));
                if (!ev::isFunction(add.get())) return ev::undefined();
                const ev::Persistent typeP(ev::fromUtf8(type));
                const ev::Persistent listener(ev::makeFunction(
                    [slot](Value on, std::span<const Value> args) -> Value {
                        auto* state = stateOf(on);
                        if (!state || !ev::isFunction((state->*slot).get())) return ev::undefined();
                        const ev::Persistent handler((state->*slot).get());
                        const ev::CallResult r = ev::call(handler.get(), on, args);
                        if (r.thrown) return ev::throwValue(r.value);
                        return ev::undefined();
                    },
                    1));
                const Value args[2] = {typeP.get(), listener.get()};
                ev::call(add.get(), self.get(), std::span<const Value>(args, 2));
                return ev::undefined();
            });
    };
    handlerAccessor("onfinish", 1, &AnimationState::onfinish);
    handlerAccessor("oncancel", 2, &AnimationState::oncancel);
    handlerAccessor("onremove", 4, &AnimationState::onremove);
}

void decorateCssAnimationProto(ObjectBuilder& b) {
    b.accessor("animationName", [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        return ev::fromUtf8(c.rec ? c.rec->cssName : std::string());
    }, nullptr);
}

void decorateCssTransitionProto(ObjectBuilder& b) {
    b.accessor("transitionProperty", [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        return ev::fromUtf8(c.rec ? c.rec->cssProperty : std::string());
    }, nullptr);
}

} // namespace

void installWebAnimationGlobals() {
    installWebAnimationHooks();
    installTimelineAndEffectClasses();

    g_animationClass.install("Animation", 0, animationConstructor, decorateAnimationProto);
    g_cssAnimationClass.install("CSSAnimation", 0, nullptr, decorateCssAnimationProto);
    g_cssAnimationClass.inherit(g_animationClass);
    g_cssTransitionClass.install("CSSTransition", 0, nullptr, decorateCssTransitionProto);
    g_cssTransitionClass.inherit(g_animationClass);

    // install() registered Animation, CSSAnimation and CSSTransition.
    ev::registerGlobal("WebAnimation", g_animationClass.constructor());

    // Animation is an EventTarget: addEventListener('finish' | 'cancel' |
    // 'remove') (Shoelace's animateTo waits on them). Each instance is one
    // (wrapAnimation), so EventTarget's methods, inherited here, accept it.
    ev::GlobalValue et = ev::globalValue("EventTarget");
    if (et.found && ev::isFunction(et.value)) {
        ev::Persistent etCtor(et.value);
        ev::Persistent etProto(ev::getProperty(etCtor.get(), "prototype"));
        if (ev::isObject(etProto.get())) {
            ev::Persistent proto(g_animationClass.prototype());
            ev::setPrototype(proto.get(), etProto.get());
            ev::Persistent ctor(g_animationClass.constructor());
            ev::setPrototype(ctor.get(), etCtor.get());
        }
    }
}

void decorateElementWebAnimations(ObjectBuilder& b) {
    b.def("animate", 2, [](Value self_, std::span<const Value> a) {
        HostNodeState* nst = hostNodeStateOfValue(self_);
        if (!nst || !nst->el) return ev::throwTypeError("Element.animate: invalid receiver");
        engine::Engine* eng = hostEngine();
        if (!eng) return ev::throwError("Element.animate: no engine");
        if (a.empty()) return ev::throwTypeError("Element.animate: keyframes (or null) are needed");

        dom::WebAnimEffect effect;
        EffectOptions given;
        readEffectTiming(argAt(a, 1), "animate", effect, given);
        std::shared_ptr<dom::ProgressTimeline> timeline;
        dom::TimelineRangeEdge rangeStart, rangeEnd;
        ev::Persistent timelineValue;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            timelineValue.set(ev::getProperty(a[1], "timeline"));
            if (!parseTimelineValue(timelineValue.get(), timeline))
                return ev::throwTypeError("Element.animate: timeline is not an AnimationTimeline");
            if (!parseRangeValue(ev::getProperty(a[1], "rangeStart"), rangeStart) ||
                !parseRangeValue(ev::getProperty(a[1], "rangeEnd"), rangeEnd))
                return ev::throwTypeError("Element.animate: not an animation range");
        }
        effect.keyframes = readKeyframes(a[0]);

        // (Reading ran script; the element's state is asked for again.)
        nst = hostNodeStateOfValue(self_);
        if (!nst || !nst->el) return ev::throwTypeError("Element.animate: invalid receiver");
        dom::WebAnimation& rec =
            eng->webAnimationManagerFor(nst->el->document()).create(nst->el, eng->clock().now(), effect.pseudo);
        effect.elem = rec.elem;
        effect.nodeId = rec.nodeId;
        effect.doc = rec.doc;
        static_cast<dom::WebAnimEffect&>(rec) = std::move(effect);
        rec.rangeStart = rangeStart;
        rec.rangeEnd = rangeEnd;

        nst->el->markDirty();
        const ev::Persistent animation(wrapAnimation(rec.id, given.id));
        if (a.size() >= 2 && ev::isObject(a[1]) && !ev::isUndefined(timelineValue.get()))
            attachTimeline(animation.get(), timelineValue.get(), std::move(timeline));
        return animation.get();
    });

    b.def("getAnimations", 0, [](Value self_, std::span<const Value> a) {
        HostNodeState* nst = hostNodeStateOfValue(self_);
        if (!nst || !nst->el) return makeEmptyArray();
        engine::Engine* eng = hostEngine();
        if (!eng) return makeEmptyArray();
        // Style first, as on the web: an animation a class change just
        // started is listed by the getAnimations() that follows it.
        dom::PseudoId pseudo = dom::PseudoId::None;
        if (!a.empty() && ev::isObject(a[0])) {
            const Value which = ev::getProperty(a[0], "pseudoElement");
            if (ev::isString(which)) pseudo = readPseudoElement(which);
        }
        eng->flushLayoutForRead(nst->el->document());
        dom::WebAnimationManager& mgr = eng->webAnimationManagerFor(nst->el->document());
        const double now = eng->clock().now();
        std::vector<uint64_t> ids;
        // { pseudoElement }: that one's. { subtree: true }: its descendants'
        // and its pseudo-elements' too.
        if (pseudo != dom::PseudoId::None) {
            ids = mgr.animationsFor(nst->el, now, pseudo);
        } else if (!a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "subtree"))) {
            ids = mgr.allAnimations(now);
            std::erase_if(ids, [&](uint64_t id) {
                const dom::WebAnimation* rec = mgr.find(id);
                dom::Element* on = rec ? mgr.resolveElement(*rec) : nullptr;
                return on != nst->el && !dom::isElementAncestor(nst->el, on);
            });
        } else {
            ids = mgr.animationsFor(nst->el, now);
        }
        return hostArrayOf(ids.size(), [&ids](size_t i) {
            return wrapAnimation(ids[i]);
        });
    });
}

Value animationsIn(dom::Document* doc, const dom::ShadowRoot* root) {
    engine::Engine* eng = hostEngine();
    if (!eng || !doc) return makeEmptyArray();
    eng->flushLayoutForRead(doc);
    dom::WebAnimationManager& mgr = eng->webAnimationManagerFor(doc);
    std::vector<uint64_t> ids = mgr.allAnimations(eng->clock().now());
    // Of this tree's elements: one in a shadow tree is its root's to list.
    std::erase_if(ids, [&](uint64_t id) {
        const dom::WebAnimation* rec = mgr.find(id);
        const dom::Element* on = rec ? mgr.resolveElement(*rec) : nullptr;
        return !on || on->document() != doc || on->containingShadowRoot() != root;
    });
    return hostArrayOf(ids.size(), [&ids](size_t i) { return wrapAnimation(ids[i]); });
}

void decorateDocumentWebAnimations(ObjectBuilder& b, dom::Document* fixed) {
    b.accessor("timeline", [](Value, std::span<const Value>) {
        return documentTimelineValue();
    }, nullptr);

    b.def("getAnimations", 0, [fixed](Value, std::span<const Value>) {
        return animationsIn(documentFor(fixed), nullptr);
    });
}

void deliverWebAnimationFinishEvents() {
    engine::Engine* eng = hostEngine();
    if (!eng) return;
    // Every manager's (the app document's, each iframe's and window's),
    // taken before any is delivered: a handler may take an iframe away.
    std::vector<uint64_t> ready, finished, canceled;
    struct Removed { uint64_t id; std::optional<double> currentTime; };
    std::vector<Removed> removed;
    const double now = eng->clock().now();
    eng->forEachWebAnimationManager([&](dom::WebAnimationManager& mgr) {
        for (uint64_t id : mgr.takeReadyEvents()) ready.push_back(id);
        for (uint64_t id : mgr.takeFinishedEvents()) finished.push_back(id);
        for (uint64_t id : mgr.takeCanceledEvents()) canceled.push_back(id);
        for (uint64_t id : mgr.takeRemovedEvents()) {
            Removed r{id, std::nullopt};
            if (dom::WebAnimation* rec = mgr.find(id)) r.currentTime = rec->currentTimeMs(now);
            removed.push_back(r);
        }
    });
    // A pending play or pause took hold: `ready` resolves, before any finish.
    for (uint64_t id : ready) settleAnimationState(id);
    for (uint64_t id : finished) {
        auto it = liveStates().find(id);
        if (it != liveStates().end()) {
            AnimationState* st = it->second;
            dom::WebAnimationManager* mgr = eng->webAnimationManagerOf(id);
            const dom::WebAnimation* rec = mgr ? mgr->find(id) : nullptr;
            if (rec && rec->timeline) {
                // Each arrival at the end is a finish of its own.
                st->finishDelivered = false;
                if (st->promiseSettled) {
                    st->finishedPromise.set(ev::undefined());
                    st->promiseSettled = false;
                }
            }
            settleFinish(st, st->self.get());
        }
    }
    // A CSS animation its markup stopped naming, while script held it.
    for (uint64_t id : canceled) {
        auto it = liveStates().find(id);
        if (it != liveStates().end()) {
            AnimationState* st = it->second;
            settleCancel(st, st->self.get());
        }
    }
    // Replaced by later animations (Web Animations §5.5).
    for (const Removed& r : removed) {
        auto it = liveStates().find(r.id);
        if (it != liveStates().end()) {
            AnimationState* st = it->second;
            ev::Persistent selfP(st->self.get());
            queuePlaybackEvent(st, selfP.get(), "remove", r.currentTime, now);
        }
    }
}

void updateAnimationsAndSendEvents() {
    engine::Engine* eng = hostEngine();
    if (!eng) return;
    eng->updateAnimations();
    deliverWebAnimationFinishEvents();
    if (ev::microtasksPending()) {
        // The promises' reactions, and the CSS events of what they did (a
        // cancel() in a `ready` reaction).
        drainMicrotasksAndLocalFetches(/*always=*/true);
        eng->updateAnimations(/*cssOnly=*/true);
    }

    struct CssEvent {
        dom::PendingCSSEvent event;
        dom::ElementHandle target;
        bool ofTransition;
    };
    std::vector<CssEvent> css;
    eng->takeCssEvents([&css](dom::PendingCSSEvent&& e, bool ofTransition) {
        dom::ElementHandle target(e.element->document(), e.element);
        css.push_back({std::move(e), target, ofTransition});
    });
    // What a listener queues goes out with the next frame's.
    std::vector<PlaybackEvent> playback;
    playback.swap(playbackEvents());
    if (css.empty() && playback.empty()) return;

    std::vector<dom::AnimationEventKey> keys;
    keys.reserve(playback.size() + css.size());
    for (const PlaybackEvent& e : playback) {
        dom::AnimationEventKey key;
        key.when = e.when;
        key.order = e.id;
        dom::WebAnimationManager* mgr = eng->webAnimationManagerOf(e.id);
        if (const dom::WebAnimation* rec = mgr ? mgr->find(e.id) : nullptr; rec && (rec->isCssTransition || rec->isCssAnimation)) {
            key.kind = rec->isCssTransition ? 0 : 1;
            key.element = mgr->resolveElement(*rec);
            key.pseudo = rec->pseudo;
            key.order = rec->isCssTransition ? rec->cssGeneration : static_cast<uint64_t>(rec->cssLayer);
            if (rec->isCssTransition) key.name = rec->cssProperty;
        }
        keys.push_back(std::move(key));
    }
    for (const CssEvent& e : css) keys.push_back(dom::cssEventKey(e.event, e.ofTransition));

    for (const size_t i : dom::eventOrder(keys)) {
        if (i < playback.size()) {
            sendPlaybackEvent(playback[i]);
        } else {
            const CssEvent& e = css[i - playback.size()];
            if (dom::Element* target = e.target.get())
                dom::dispatchCssEvent(target, e.event, e.ofTransition, &dom::dispatchDomEvent);
        }
        drainMicrotasksAndLocalFetches();
    }
}

} // namespace bro::bronze_host
