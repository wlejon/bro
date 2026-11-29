// native_scene_anim.cpp — Tween binding onto `bro.animation.Tween` + `globalThis.Tween`.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_bro_namespaces.h"
#include "scene/tween.h"
#include "scene/scene_graph.h"
#include "scene/scene_node.h"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

bool readTweenVec3(Value v, bromath::Vec3& out) {
    if (ev::isNumber(v)) {
        float f = static_cast<float>(ev::toDouble(v));
        out = {f, f, f};
        return true;
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    double xyz[3] = {0, 0, 0};
    for (uint32_t i = 0; i < 3; ++i) {
        Value e = ev::getElement(arr.get(), i);
        if (!ev::isUndefined(e)) xyz[i] = ev::toDouble(e);
    }
    out = {static_cast<float>(xyz[0]), static_cast<float>(xyz[1]), static_cast<float>(xyz[2])};
    return true;
}

bool readTweenQuat(Value vIn, bromath::Quat& out) {
    if (ev::isNumber(vIn)) {
        out = bromath::qfromEuler(0.0f, 0.0f, static_cast<float>(ev::toDouble(vIn)));
        return true;
    }
    if (ev::isObject(vIn)) {
        const ev::Persistent v(vIn);
        Value lenV = ev::getProperty(v.get(), "length");
        if (ev::isNumber(lenV)) {
            double q[4] = {0, 0, 0, 1};
            for (uint32_t i = 0; i < 4; ++i) {
                Value elem = ev::getElement(v.get(), i);
                if (!ev::isUndefined(elem)) q[i] = ev::toDouble(elem);
            }
            out = bromath::qnorm({static_cast<float>(q[0]), static_cast<float>(q[1]),
                                  static_cast<float>(q[2]), static_cast<float>(q[3])});
            return true;
        }
        Value axisVal = ev::getProperty(v.get(), "axis");
        bromath::Vec3 axis;
        if (readTweenVec3(axisVal, axis)) {
            Value angVal = ev::getProperty(v.get(), "angle");
            double angle = ev::isNumber(angVal) ? ev::toDouble(angVal) : 0.0;
            out = bromath::qaxisAngle(axis, static_cast<float>(angle));
            return true;
        }
    }
    return false;
}

bool readTweenColor(Value vIn, bromath::Vec3& out) {
    const ev::Persistent v(vIn);
    float r = 1, g = 1, b = 1, a = 1;
    if (parseColorValue(v.get(), r, g, b, a)) {
        out = {r, g, b};
        return true;
    }
    return readTweenVec3(v.get(), out);
}

void parseTweenProps(Value propsIn, uint32_t nodeId,
                     float duration, float delay, scene::Tween::Ease ease,
                     std::vector<scene::Tween::Anim>& out) {
    using Anim = scene::Tween::Anim;
    using Prop = scene::Tween::Prop;
    auto base = [&](Prop p) {
        Anim a;
        a.nodeId = nodeId;
        a.prop = p;
        a.duration = duration;
        a.delay = delay;
        a.ease = ease;
        return a;
    };

    const ev::Persistent props(propsIn);
    Value v = ev::getProperty(props.get(), "position");
    if (!ev::isUndefined(v)) {
        Anim a = base(Prop::Position);
        if (readTweenVec3(v, a.v3To)) out.push_back(std::move(a));
    }

    for (const char* key : {"rotation", "quaternion"}) {
        v = ev::getProperty(props.get(), key);
        if (!ev::isUndefined(v)) {
            Anim a = base(Prop::Quaternion);
            if (readTweenQuat(v, a.qTo)) out.push_back(std::move(a));
        }
    }

    v = ev::getProperty(props.get(), "scale");
    if (!ev::isUndefined(v)) {
        Anim a = base(Prop::Scale);
        if (readTweenVec3(v, a.v3To)) out.push_back(std::move(a));
    }

    v = ev::getProperty(props.get(), "opacity");
    if (ev::isNumber(v)) {
        Anim a = base(Prop::Opacity);
        a.fTo = static_cast<float>(ev::toDouble(v));
        out.push_back(std::move(a));
    }

    v = ev::getProperty(props.get(), "color");
    if (!ev::isUndefined(v)) {
        Anim a = base(Prop::Color);
        if (readTweenColor(v, a.v3To)) out.push_back(std::move(a));
    }
}

HostTweenCell* unwrapTween(Value self) {
    return static_cast<HostTweenCell*>(g_tweenClass.unwrap(self));
}

Value tweenTo(Value self, std::span<const Value> args) {
    if (args.size() < 3 || ev::isUndefined(args[2])) {
        return ev::throwTypeError("bro.animation.Tween.prototype.to: duration is required");
    }
    auto* c = unwrapTween(self);
    if (!c || !c->tween()) {
        return ev::throwError("to() on a destroyed tween");
    }

    const ev::Persistent selfP(self);
    const ev::Persistent targetP(args[0]);
    const ev::Persistent propsP(args[1]);
    const ev::Persistent optsP(args.size() > 3 ? args[3] : ev::undefined());

    uint32_t nodeId = 0;
    if (ev::isObject(targetP.get())) {
        Value idV = ev::getProperty(targetP.get(), "id");
        if (ev::isNumber(idV)) {
            int32_t rawId = satCast<int32_t>(ev::toDouble(idV));
            if (rawId > 0) nodeId = static_cast<uint32_t>(rawId);
        }
    }

    float dur = static_cast<float>(ev::toDouble(args[2]));
    if (!(dur >= 0.0f)) dur = 0.0f;

    float delay = 0.0f;
    auto ease = scene::Tween::Ease::Linear;
    ev::Persistent onUpdate(ev::undefined());
    if (ev::isObject(optsP.get())) {
        Value easingVal = ev::getProperty(optsP.get(), "easing");
        if (ev::isString(easingVal)) {
            std::string easingStr = ev::toUtf8(easingVal);
            if (!scene::Tween::easeFromString(easingStr, ease)) {
                return ev::throwTypeError("to: unknown easing '" + easingStr + "'");
            }
        }
        Value delayVal = ev::getProperty(optsP.get(), "delay");
        if (ev::isNumber(delayVal)) delay = static_cast<float>(ev::toDouble(delayVal));
        Value ouVal = ev::getProperty(optsP.get(), "onUpdate");
        if (ev::isFunction(ouVal)) onUpdate.set(ouVal);
    }

    std::vector<scene::Tween::Anim> anims;
    if (ev::isObject(propsP.get())) {
        parseTweenProps(propsP.get(), nodeId, dur, delay, ease, anims);
    }

    if (ev::isFunction(onUpdate.get())) {
        scene::Tween::Anim anim;
        anim.prop = scene::Tween::Prop::Custom;
        anim.duration = dur;
        anim.delay = delay;
        anim.ease = ease;
        auto fnRef = std::make_shared<ev::Persistent>(onUpdate.get());
        anim.onUpdate = [fnRef](float val) {
            if (fnRef && ev::isFunction(fnRef->get())) {
                const Value arg = ev::fromDouble(val);
                ev::call(fnRef->get(), ev::undefined(), std::span<const Value>(&arg, 1));
            }
        };
        anims.push_back(std::move(anim));
    } else if (anims.empty()) {
        scene::Tween::Anim anim;
        anim.prop = scene::Tween::Prop::Custom;
        anim.duration = dur;
        anim.delay = delay;
        anim.ease = ease;
        anims.push_back(std::move(anim));
    }

    c->tween()->addAnims(std::move(anims));
    return selfP.get();
}

Value tweenCall(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        return ev::throwTypeError("bro.animation.Tween.prototype.call: callback is required");
    }
    auto* c = unwrapTween(self);
    if (c && c->tween()) {
        auto fnRef = std::make_shared<ev::Persistent>(args[0]);
        c->tween()->addCall([fnRef]() {
            if (fnRef && ev::isFunction(fnRef->get())) {
                ev::call(fnRef->get(), ev::undefined(), {});
            }
        });
    }
    return self;
}

Value tweenLoop(Value self, std::span<const Value> args) {
    auto* c = unwrapTween(self);
    if (c && c->tween()) {
        int32_t count = (!args.empty() && !ev::isUndefined(args[0]))
                            ? satCast<int32_t>(ev::toDouble(args[0]))
                            : -1;
        c->tween()->setLoops(count);
    }
    return self;
}

Value tweenStart(Value self, std::span<const Value>) {
    auto* c = unwrapTween(self);
    if (!c || !c->tween()) {
        return ev::throwError("start() on a destroyed tween");
    }
    c->tween()->start();
    return self;
}

}  // namespace

Value makeTweenValue(scene::SceneGraph* g) {
    if (!g) return ev::undefined();
    auto* tw = g->createTween();
    if (!tw) return ev::undefined();
    auto cell = std::make_unique<HostTweenCell>();
    cell->token = g->livenessToken();
    cell->id = tw->id();
    return g_tweenClass.createInstance(std::move(cell));
}

void installAnimationApi(Value broRoot) {
    ev::Persistent ns(ensureBroSubNamespace(broRoot, "animation"));

    ev::Persistent tweenCtor(
        ev::bindClass<HostTweenCell>(true)
            .rawCtor(0, [](Value, std::span<const Value>) -> Value {
                return ev::throwTypeError(
                    "bro.animation.Tween is not constructible: instances come from the natives that return one");
            })
            .rawMethod("to", 4, tweenTo)
            .rawMethod("parallel", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTween(self); c && c->tween()) c->tween()->parallel();
                return self;
            })
            .rawMethod("call", 1, tweenCall)
            .rawMethod("loop", 1, tweenLoop)
            .rawMethod("start", 0, tweenStart)
            .rawMethod("stop", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTween(self); c && c->tween()) c->tween()->stop();
                return self;
            })
            .rawMethod("pause", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTween(self); c && c->tween()) c->tween()->pause();
                return self;
            })
            .rawMethod("resume", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTween(self); c && c->tween()) c->tween()->resume();
                return self;
            })
            .rawMethod("destroy", 0, [](Value self, std::span<const Value>) -> Value {
                if (auto* c = unwrapTween(self); c && c->graph()) c->graph()->destroyTween(c->id);
                return ev::undefined();
            })
            .rawProp("isRunning", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTween(self);
                return ev::fromBool(c && c->tween() && c->tween()->isRunning());
            })
            .rawProp("isPaused", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTween(self);
                return ev::fromBool(c && c->tween() && c->tween()->isPaused());
            })
            .rawProp("isFinished", [](Value self, std::span<const Value>) -> Value {
                auto* c = unwrapTween(self);
                return ev::fromBool(c && c->tween() && c->tween()->isFinished());
            })
            .rawProp("onFinished",
                [](Value, std::span<const Value>) -> Value { return ev::undefined(); },
                [](Value self, std::span<const Value> a) -> Value {
                    auto* c = unwrapTween(self);
                    if (!c || !c->tween()) return ev::undefined();
                    Value cb = a.empty() ? ev::undefined() : a[0];
                    if (ev::isFunction(cb)) {
                        auto fnRef = std::make_shared<ev::Persistent>(cb);
                        c->tween()->setOnFinished([fnRef]() {
                            if (fnRef && ev::isFunction(fnRef->get())) {
                                ev::call(fnRef->get(), ev::undefined(), {});
                            }
                        });
                    } else {
                        c->tween()->setOnFinished(nullptr);
                    }
                    return ev::undefined();
                })
            .install()
            .constructor());

    ns.set(ev::setProperty(ns.get(), "Tween", tweenCtor.get()));
    installClipPlayerClass(ns.get());
}

}  // namespace bro::bronze_host
