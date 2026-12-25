#include "bronze_host/host_web_animations.h"
#include "bronze_host/host_web_animations_internal.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_globals_internal.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/css_easing.h"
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

static bool isJsArray(Value vIn) {
    if (!ev::isObject(vIn)) return false;
    const Rooted v(vIn);  // looking up Array.isArray allocates
    Value isArrFn = ev::getProperty(ev::globalValue("Array").value, "isArray");
    if (!ev::isFunction(isArrFn)) return false;
    const Value arg = v.get();
    Value res = ev::call(isArrFn, ev::undefined(), std::span<const Value>(&arg, 1)).value;
    return ev::toBool(res);
}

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

// An Animation is an EventTarget (bronze's; see stateOf): the event (an Event carrying currentTime, as AnimationPlaybackEvent does) goes
// to the on<type> handler, then to the addEventListener listeners.
void fireHandler(Value handler, Value animObj, const char* type, Value currentTime) {
    // Rooted before the event object is built: its allocations would leave
    // the raw parameters pointing at the old semispace.
    ev::Persistent handlerP(handler);
    ev::Persistent animP(animObj);
    ev::Persistent timeP(currentTime);
    ev::Persistent dispatch(ev::getProperty(animP.get(), "dispatchEvent"));
    ev::GlobalValue eventG = ev::globalValue("Event");
    if (!eventG.found || !ev::isFunction(eventG.value)) return;
    ev::Persistent eventCtor(eventG.value);
    ev::Persistent typeV(ev::fromUtf8(type));
    Value ctorArgs[1] = {typeV.get()};
    ev::CallResult made = ev::construct(eventCtor.get(), std::span<const Value>(ctorArgs, 1));
    if (made.thrown || !ev::isObject(made.value)) return;
    ev::Persistent evt(made.value);
    ev::setProperty(evt.get(), "currentTime", timeP.get());
    ev::setProperty(evt.get(), "timelineTime", ev::null());
    // The handler runs before the dispatch, so target is not yet set (it is
    // the Event's own, which only dispatchEvent writes); `this` is the
    // Animation.
    if (ev::isFunction(handlerP.get())) {
        Value args[1] = {evt.get()};
        ev::CallResult r = ev::call(handlerP.get(), animP.get(), std::span<const Value>(args, 1));
        if (r.thrown) reportBronzeError(type, r.value);
    }
    if (ev::isFunction(dispatch.get())) {
        Value args[1] = {evt.get()};
        ev::CallResult r = ev::call(dispatch.get(), animP.get(), std::span<const Value>(args, 1));
        if (r.thrown) reportBronzeError(type, r.value);
    }
}

AnimationState* stateOf(Value self);

void settleFinish(AnimationState* st, Value animObjIn) {
    if (st->finishDelivered) return;
    st->finishDelivered = true;
    // Resolving the promise allocates; the handler call below needs the
    // object's post-resolve address.
    ev::Persistent animP(animObjIn);
    resolveFinishedPromise(st, animP.get());
    engine::Engine* eng = hostEngine();
    Value ct = ev::null();
    if (eng) {
        dom::WebAnimationManager* mgr = eng->webAnimationManagerOf(st->id);
        dom::WebAnimation* rec = mgr ? mgr->find(st->id) : nullptr;
        if (rec) {
            double now = eng->clock().now();
            auto cur = rec->currentTimeMs(now);
            if (cur) ct = animationTimeValue(*rec, *cur);
        }
    }
    // The finish event is a task of its own, queued after the promise's
    // reactions (Web Animations "finish notification steps"); one cancelled
    // or replayed before it runs fires none, as in Chromium.
    auto pending = std::make_shared<ev::Persistent>(animP.get());
    auto ctP = std::make_shared<ev::Persistent>(ct);
    const uint64_t id = st->id;
    const uint32_t compId = currentCompartmentId();
    postHostTask([pending, ctP, id, compId] {
        CompartmentScope scope(compartmentById(compId));
        if (scope.entered()) {
            AnimationState* now = stateOf(pending->get());
            if (now && now->id == id && now->finishDelivered)
                fireHandler(now->onfinish.get(), pending->get(), "finish", ctP->get());
        }
        // One on a progress timeline can finish again.
        engine::Engine* e = hostEngine();
        dom::WebAnimationManager* mgr = e ? e->webAnimationManagerOf(id) : nullptr;
        const dom::WebAnimation* rec = mgr ? mgr->find(id) : nullptr;
        if (!rec || !rec->timeline) strongPins().erase(id);
    });
}

// cancel(): reject `finished` (and replace it with a fresh pending promise on
// the next read), fire oncancel, release the pin.
void settleCancel(AnimationState* st, Value animObjIn) {
    ev::Persistent selfP(animObjIn);
    rejectFinishedPromise(st);
    st->finishedPromise.set(ev::undefined());
    st->promiseSettled = false;
    st->finishDelivered = false;
    fireHandler(st->oncancel.get(), selfP.get(), "cancel", ev::null());
    strongPins().erase(st->id);
}

std::string camelToKebab(const std::string& str) {
    std::string out;
    for (char c : str) {
        if (std::isupper(static_cast<unsigned char>(c))) {
            out.push_back('-');
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string keyToCssProp(const std::string& key) {
    if (key == "cssFloat") return "float";
    if (key == "cssOffset") return "offset";
    return camelToKebab(key);
}

bool computeOffsets(std::vector<double>& spec, std::vector<dom::WebAnimKeyframe>& frames) {
    size_t n = frames.size();
    if (n == 0) return true;
    for (double o : spec) {
        if (o >= 0 && (o < 0 || o > 1 || std::isnan(o))) return false;
    }
    if (n == 1) {
        if (spec[0] < 0) spec[0] = 1.0;
    } else {
        if (spec[0] < 0) spec[0] = 0.0;
        if (spec[n - 1] < 0) spec[n - 1] = 1.0;
        size_t i = 0;
        while (i < n) {
            if (spec[i] >= 0) { ++i; continue; }
            size_t runStart = i;
            while (i < n && spec[i] < 0) ++i;
            double lo = spec[runStart - 1];
            double hi = spec[i];
            size_t count = i - runStart + 1;
            for (size_t k = runStart; k < i; ++k)
                spec[k] = lo + (hi - lo) * static_cast<double>(k - runStart + 1) / count;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && spec[i] < spec[i - 1]) return false;
        frames[i].offset = static_cast<float>(spec[i]);
    }
    return true;
}

// Object.keys(obj) as strings. Everything is rooted across the call and the
// element reads, which allocate.
std::vector<std::string> ownKeys(Value objIn) {
    std::vector<std::string> keys;
    ev::Persistent obj(objIn);
    ev::Persistent objCtor(ev::globalValue("Object").value);
    ev::Persistent keysFn(ev::getProperty(objCtor.get(), "keys"));
    Value arg = obj.get();
    ev::CallResult r = ev::call(keysFn.get(), objCtor.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) return keys;
    ev::Persistent arr(r.value);
    Value lenVal = ev::getProperty(arr.get(), "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenVal) || !lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) return keys;
    keys.reserve(len);
    for (uint32_t k = 0; k < len; ++k) keys.push_back(ev::toUtf8(ev::getElement(arr.get(), k)));
    return keys;
}

// A keyframe value as its string: strings as they are, numbers through
// ToString, anything else empty. Converted at once, never held raw.
std::string keyframeValueString(Value v) {
    return (ev::isString(v) || ev::isNumber(v)) ? ev::toUtf8(v) : std::string();
}

// A keyframe's `easing`: a TypeError on anything that is not an
// <easing-function>, as the spec has it (it used to fall back to `ease`).
bool parseKeyframeEasing(const std::string& es, dom::WebAnimKeyframe& kf, std::string& error) {
    if (es.empty()) return true;
    if (!dom::tryParseEasing(es, kf.easing)) {
        error = "invalid easing '" + es + "'";
        return false;
    }
    kf.hasEasing = true;
    return true;
}

bool parseKeyframeArray(Value arrIn, std::vector<dom::WebAnimKeyframe>& frames,
                        std::string& error) {
    ev::Persistent arr(arrIn);
    Value lenVal = ev::getProperty(arr.get(), "length");
    uint32_t len = 0;
    if (ev::isNumber(lenVal) && !lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) return false;
    std::vector<double> offsets;
    // Those a named range places have no offset to distribute.
    std::vector<dom::WebAnimKeyframe> named;

    for (int64_t i = 0; i < len; ++i) {
        ev::Persistent item(ev::getElement(arr.get(), static_cast<uint32_t>(i)));
        if (!ev::isObject(item.get())) return false;
        dom::WebAnimKeyframe kf;
        double off = -1.0;

        for (const std::string& pname : ownKeys(item.get())) {
            Value pv = ev::getProperty(item.get(), pname.c_str());
            if (pname == "offset") {
                if (ev::isNumber(pv)) {
                    off = ev::toDouble(pv);
                } else if ((ev::isString(pv) || ev::isObject(pv)) && !parseKeyframeRange(pv, kf, off)) {
                    error = "invalid keyframe offset";
                    return false;
                }
            } else if (pname == "easing") {
                if (!parseKeyframeEasing(ev::toUtf8(pv), kf, error)) return false;
            } else if (pname != "composite") {
                kf.props.emplace_back(keyToCssProp(pname), keyframeValueString(pv));
            }
        }
        if (!kf.rangeName.empty()) {
            named.push_back(std::move(kf));
            continue;
        }
        offsets.push_back(off);
        frames.push_back(std::move(kf));
    }
    if (!computeOffsets(offsets, frames)) return false;
    frames.insert(frames.end(), std::make_move_iterator(named.begin()), std::make_move_iterator(named.end()));
    return true;
}

bool parseKeyframeObject(Value obj, std::vector<dom::WebAnimKeyframe>& frames,
                         std::string& error) {
    struct PropList {
        std::string prop;
        std::vector<std::string> values;
    };
    std::vector<PropList> lists;
    std::vector<std::string> easings;

    ev::Persistent objP(obj);
    for (const std::string& pname : ownKeys(objP.get())) {
        // Rooted: each element read and number conversion below allocates.
        ev::Persistent pv(ev::getProperty(objP.get(), pname.c_str()));

        auto collect = [&](std::vector<std::string>& out) {
            if (isJsArray(pv.get())) {
                Value lv = ev::getProperty(pv.get(), "length");
                int64_t arrLen = ev::isNumber(lv) ? satCast<int64_t>(ev::toDouble(lv)) : 0;
                for (int64_t i = 0; i < arrLen; ++i) {
                    out.push_back(keyframeValueString(ev::getElement(pv.get(), static_cast<uint32_t>(i))));
                }
            } else {
                out.push_back(keyframeValueString(pv.get()));
            }
        };

        if (pname == "offset" || pname == "composite") {
            // Ignore explicit offset list in object form (distributes evenly)
        } else if (pname == "easing") {
            collect(easings);
        } else {
            PropList pl;
            pl.prop = keyToCssProp(pname);
            collect(pl.values);
            if (!pl.values.empty()) lists.push_back(std::move(pl));
        }
    }

    std::vector<float> offsets;
    auto offsetFor = [](size_t k, size_t m) -> float {
        return m <= 1 ? 1.0f : static_cast<float>(k) / static_cast<float>(m - 1);
    };
    for (const auto& pl : lists) {
        for (size_t k = 0; k < pl.values.size(); ++k) {
            float o = offsetFor(k, pl.values.size());
            if (std::find(offsets.begin(), offsets.end(), o) == offsets.end())
                offsets.push_back(o);
        }
    }
    std::sort(offsets.begin(), offsets.end());

    for (size_t f = 0; f < offsets.size(); ++f) {
        dom::WebAnimKeyframe kf;
        kf.offset = offsets[f];
        for (const auto& pl : lists) {
            for (size_t k = 0; k < pl.values.size(); ++k) {
                if (offsetFor(k, pl.values.size()) == offsets[f]) {
                    kf.props.emplace_back(pl.prop, pl.values[k]);
                    break;
                }
            }
        }
        if (!easings.empty() && !parseKeyframeEasing(easings[f % easings.size()], kf, error))
            return false;
        frames.push_back(std::move(kf));
    }
    return true;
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

Value animationConstructor(Value self, std::span<const Value> a) {
    (void)self;
    (void)a;
    engine::Engine* eng = hostEngine();
    uint64_t id = 0;
    if (eng) {
        // Of the document whose script made it (an iframe's, a window's, the app's).
        dom::WebAnimation& rec =
            eng->webAnimationManagerFor(currentHostDocument()).create(nullptr, eng->clock().now());
        id = rec.id;
    }
    return wrapAnimation(id);
}

void decorateAnimationProto(ObjectBuilder& b) {
    b.def("play", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        c.mgr->play(*c.rec, c.eng->clock().now());
        c.rec->cssPlayOverride = true;  // animation-play-state no longer rules it
        if (c.st->promiseSettled) {
            c.st->finishedPromise.set(ev::undefined());
            c.st->promiseSettled = false;
        }
        c.st->finishDelivered = false;
        strongPins()[c.st->id] = ev::Persistent(self_);
        markTargetDirty(c);
        return ev::undefined();
    });

    b.def("pause", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        c.mgr->pause(*c.rec, c.eng->clock().now());
        c.rec->cssPlayOverride = true;
        markTargetDirty(c);
        return ev::undefined();
    });

    b.def("finish", 0, [](Value self_, std::span<const Value>) {
        Call c = callOf(self_);
        if (!c.rec) return ev::undefined();
        if (c.rec->playbackRate == 0 ||
            (c.rec->playbackRate > 0 && !std::isfinite(c.rec->endTimeMs()))) {
            return ev::throwValue(hostMakeDomError("InvalidStateError", "Animation cannot be finished if playbackRate is 0 or end time is infinite"));
        }
        c.mgr->finishOp(*c.rec);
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
        c.mgr->reverse(*c.rec, c.eng->clock().now());
        c.rec->cssPlayOverride = true;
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
        const uint64_t id = c.st->id;
        c.eng->flushLayoutForRead(el->document());
        dom::WebAnimation* rec = mgr.find(id);
        el = rec ? mgr.resolveElement(*rec) : nullptr;
        if (!rec || !el) return ev::undefined();
        std::vector<std::pair<std::string, std::string>> values;
        if (mgr.effectValues(*rec, el->computedStyle(), c.eng->clock().now(), values)) {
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
                markTargetDirty(c);
            }
            return ev::undefined();
        });

    // startTime: the timeline time at which currentTime was 0 — null while
    // a hold time (pause, finish, idle) resolves currentTime instead.
    b.accessor("startTime",
        [](Value self_, std::span<const Value>) {
            Call c = callOf(self_);
            if (!c.rec || c.rec->hasHoldTime || !c.rec->hasStartTime ||
                c.rec->state == dom::WebAnimState::Idle) {
                return ev::null();
            }
            return animationTimeValue(*c.rec, c.rec->startTime);
        },
        [](Value self_, std::span<const Value> a) {
            Call c = callOf(self_);
            double start = 0;
            if (!c.rec || a.empty() || !readAnimationTime(a[0], *c.rec, start)) return ev::undefined();
            c.mgr->setStartTime(*c.rec, start, c.eng->clock().now());
            markTargetDirty(c);
            return ev::undefined();
        });

    decorateAnimationTimeline(b);

    b.accessor("effect", [](Value self_, std::span<const Value>) {
        auto* st = stateOf(self_);
        return st ? effectValueFor(st) : ev::null();
    }, nullptr);

    b.accessor("ready", [](Value self_, std::span<const Value>) {
        auto* st = stateOf(self_);
        if (!st) return ev::null();
        Call c = callOf(self_);
        const bool pending = c.rec && c.rec->hasPendingRate;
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
        return ev::fromBool(c.rec && c.rec->hasPendingRate);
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

    auto handlerAccessor = [&b](const char* name, ev::Persistent AnimationState::*slot) {
        b.accessor(name,
            [slot](Value self_, std::span<const Value>) {
                auto* st = stateOf(self_);
                return (st && ev::isFunction((st->*slot).get())) ? (st->*slot).get() : ev::null();
            },
            [slot](Value self_, std::span<const Value> a) {
                auto* st = stateOf(self_);
                if (st) {
                    if (!a.empty() && ev::isFunction(a[0])) (st->*slot).set(a[0]);
                    else (st->*slot).set(ev::undefined());
                }
                return ev::undefined();
            });
    };
    handlerAccessor("onfinish", &AnimationState::onfinish);
    handlerAccessor("oncancel", &AnimationState::oncancel);
    handlerAccessor("onremove", &AnimationState::onremove);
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
        if (a.empty() || (!ev::isObject(a[0]) && !isJsArray(a[0]))) {
            return ev::throwTypeError("Element.animate: keyframes must be an object or array");
        }

        std::vector<dom::WebAnimKeyframe> frames;
        std::string error;
        bool ok = isJsArray(a[0]) ? parseKeyframeArray(a[0], frames, error)
                                  : parseKeyframeObject(a[0], frames, error);
        if (!ok) {
            return ev::throwTypeError(
                ("Element.animate: " + (error.empty() ? std::string("invalid keyframes") : error)).c_str());
        }

        dom::WebAnimation scratch;
        std::string name;
        dom::PseudoId pseudo = dom::PseudoId::None;
        std::shared_ptr<dom::ProgressTimeline> timeline;
        dom::TimelineRangeEdge rangeStart, rangeEnd;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            if (!parseTimelineValue(ev::getProperty(a[1], "timeline"), timeline))
                return ev::throwTypeError("Element.animate: timeline is not an AnimationTimeline");
            if (!parseRangeValue(ev::getProperty(a[1], "rangeStart"), rangeStart) ||
                !parseRangeValue(ev::getProperty(a[1], "rangeEnd"), rangeEnd))
                return ev::throwTypeError("Element.animate: not an animation range");
            const Value which = ev::getProperty(a[1], "pseudoElement");
            if (ev::isString(which)) {
                const std::string w = ev::toUtf8(which);
                if (w == "::before" || w == ":before") pseudo = dom::PseudoId::Before;
                else if (w == "::after" || w == ":after") pseudo = dom::PseudoId::After;
                else if (pseudo = dom::viewTransitionPseudo(w); pseudo == dom::PseudoId::None)
                    return ev::throwTypeError(("Element.animate: pseudoElement '" + w + "' is not one that can be animated (::before, ::after, the ::view-transition ones)").c_str());
            }
        }
        if (a.size() >= 2 && !ev::isUndefined(a[1]) && !ev::isNull(a[1])) {
            if (ev::isNumber(a[1])) {
                double d = ev::toDouble(a[1]);
                if (!(d >= 0)) return ev::throwTypeError("Element.animate: duration must be a non-negative number");
                scratch.duration = d;
            } else if (ev::isObject(a[1])) {
                uint32_t mask = 0;
                if (!parseEffectTiming(a[1], scratch, mask, error, &name))
                    return ev::throwTypeError(("Element.animate: " + error).c_str());
            } else {
                return ev::throwTypeError("Element.animate: invalid options");
            }
        }

        double now = eng->clock().now();
        dom::WebAnimation& rec = eng->webAnimationManagerFor(nst->el->document()).create(nst->el, now, pseudo);
        rec.keyframes = std::move(frames);
        rec.duration = scratch.duration;
        rec.delay = scratch.delay;
        rec.endDelay = scratch.endDelay;
        rec.iterations = scratch.iterations;
        rec.direction = scratch.direction;
        rec.fill = scratch.fill;
        rec.easing = scratch.easing;
        rec.rangeStart = rangeStart;
        rec.rangeEnd = rangeEnd;

        nst->el->markDirty();
        const Value animation = wrapAnimation(rec.id, name);
        if (timeline) attachTimeline(animation, ev::getProperty(a[1], "timeline"), std::move(timeline));
        return animation;
    });

    b.def("getAnimations", 0, [](Value self_, std::span<const Value> a) {
        HostNodeState* nst = hostNodeStateOfValue(self_);
        if (!nst || !nst->el) return makeEmptyArray();
        engine::Engine* eng = hostEngine();
        if (!eng) return makeEmptyArray();
        // Style first, as on the web: an animation a class change just
        // started is listed by the getAnimations() that follows it.
        eng->flushLayoutForRead(nst->el->document());
        dom::WebAnimationManager& mgr = eng->webAnimationManagerFor(nst->el->document());
        const double now = eng->clock().now();
        std::vector<uint64_t> ids;
        // { subtree: true }: its descendants' and its pseudo-elements' too.
        if (!a.empty() && ev::isObject(a[0]) && ev::toBool(ev::getProperty(a[0], "subtree"))) {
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

void decorateDocumentWebAnimations(ObjectBuilder& b) {
    b.accessor("timeline", [](Value, std::span<const Value>) {
        return documentTimelineValue();
    }, nullptr);

    b.def("getAnimations", 0, [](Value, std::span<const Value>) {
        engine::Engine* eng = hostEngine();
        if (!eng) return makeEmptyArray();
        // The animations of the document whose script asks (an iframe's, a
        // window's, the app's).
        dom::Document* doc = currentHostDocument();
        if (!doc) doc = eng->document();
        if (doc) eng->flushLayoutForRead(doc);
        auto ids = eng->webAnimationManagerFor(doc).allAnimations(eng->clock().now());
        return hostArrayOf(ids.size(), [&ids](size_t i) {
            return wrapAnimation(ids[i]);
        });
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
    // A pending rate applied: `ready` resolves, before any finish.
    for (uint64_t id : ready) {
        auto it = liveStates().find(id);
        if (it == liveStates().end()) continue;
        AnimationState* st = it->second;
        if (ev::isUndefined(st->readyPromise.get()) || st->readyResolved) continue;
        st->readyResolved = true;
        ev::Persistent selfP(st->self.get());
        ev::Persistent promise(st->readyPromise.get());
        ev::resolvePromise(promise.get(), selfP.get());
    }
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
            Value ct = r.currentTime ? ev::fromDouble(*r.currentTime) : ev::null();
            fireHandler(st->onremove.get(), selfP.get(), "remove", ct);
        }
    }
}

} // namespace bro::bronze_host
