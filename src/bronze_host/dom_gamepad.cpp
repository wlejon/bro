// GamepadButton, Gamepad, GamepadEvent — bronze_host translation unit.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"

#include "bronze_host/host_builder.h"
#include "engine/engine.h"
#include "engine/game_input.h"
#include "engine/gamepad.h"
#include "embed/embed_events.h"

#include <cmath>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

HostClass g_gamepad_buttonClass;
HostClass g_gamepadClass;
HostClass g_gamepad_eventClass;

void decorateGamepadButtonProto(ObjectBuilder& b) {
    b.accessor("pressed",
               [](Value self, std::span<const Value>) {
        return ev::fromBool(false);
    },
               nullptr);
    b.accessor("touched",
               [](Value self, std::span<const Value>) {
        return ev::fromBool(false);
    },
               nullptr);
    b.accessor("value",
               [](Value self, std::span<const Value>) {
        return ev::fromDouble(0.0);
    },
               nullptr);
}

void decorateGamepadEventProto(ObjectBuilder& b) {
    b.accessor("gamepad",
               [](Value self, std::span<const Value>) {
        return ev::null();
    },
               nullptr);
}

// ---- GamepadHapticActuator ---------------------------------------------------

HostClass g_actuatorClass;  // its data: the pad's index

constexpr double kLongestEffectMs = 5000.0;  // the delay and the effect

// The effect a pad is playing: another, or reset(), settles its promise.
struct Playing {
    uint64_t number = 0;
    std::shared_ptr<ev::Persistent> promise;
};
std::map<int, Playing>& playing() {
    static auto* m = new std::map<int, Playing>();  // never destroyed: it holds JS values
    return *m;
}
uint64_t g_effects = 0;

void settleEffect(int index, const char* result) {
    const auto it = playing().find(index);
    if (it == playing().end()) return;
    const std::shared_ptr<ev::Persistent> promise = std::move(it->second.promise);
    playing().erase(it);
    const ev::Persistent value(ev::fromUtf8(result));
    ev::resolvePromise(promise->get(), value.get());
}

bool isPlaying(int index, uint64_t number) {
    const auto it = playing().find(index);
    return it != playing().end() && it->second.number == number;
}

struct Effect {
    bool triggers = false;
    double duration = 0, startDelay = 0, strong = 0, weak = 0, left = 0, right = 0;
};

bool startEffect(int index, const Effect& e) {
    auto* engine = hostEngine();
    if (!engine) return false;
    engine::GameInput& input = engine->gameInput();
    const int ms = static_cast<int>(e.duration);
    bool ok = input.gamepadRumble(index, static_cast<float>(e.strong), static_cast<float>(e.weak), ms);
    if (e.triggers) {
        ok = input.gamepadRumbleTriggers(index, static_cast<float>(e.left), static_cast<float>(e.right), ms) && ok;
    }
    return ok;
}

Value refuseEffect(const char* name, const char* why) {
    const ev::Persistent promise(ev::createPromise());
    const ev::Persistent error(name ? hostMakeDomError(name, why)
                                    : ev::catchThrow([why]() -> Value { return ev::throwTypeError(why); }).value);
    ev::rejectPromise(promise.get(), error.get());
    return promise.get();
}

Value playEffect(Value self, std::span<const Value> a) {
    const int* pad = static_cast<const int*>(g_actuatorClass.unwrap(self));
    if (!pad) return refuseEffect(nullptr, "playEffect: not a GamepadHapticActuator");
    const int index = *pad;
    const std::string type = !a.empty() && ev::isString(a[0]) ? ev::toUtf8(a[0]) : std::string();
    if (type != "dual-rumble" && type != "trigger-rumble")
        return refuseEffect(nullptr, "playEffect: only \"dual-rumble\" and \"trigger-rumble\" are supported");

    Effect e;
    e.triggers = type == "trigger-rumble";
    if (a.size() > 1 && ev::isObject(a[1])) {
        const auto read = [&a](const char* name, double& into) {
            const Value v = ev::getProperty(a[1], name);
            if (!ev::isUndefined(v)) into = ev::isObject(v) ? std::nan("") : ev::toDouble(v);
        };
        read("duration", e.duration);
        read("startDelay", e.startDelay);
        read("strongMagnitude", e.strong);
        read("weakMagnitude", e.weak);
        read("leftTrigger", e.left);
        read("rightTrigger", e.right);
    }
    for (const double magnitude : {e.strong, e.weak, e.left, e.right})
        if (!(magnitude >= 0.0 && magnitude <= 1.0)) return refuseEffect(nullptr, "playEffect: a magnitude is outside 0 to 1");
    if (!(e.duration >= 0.0 && e.startDelay >= 0.0 && e.duration + e.startDelay <= kLongestEffectMs))
        return refuseEffect(nullptr, "playEffect: startDelay and duration are more than 5000 ms together");

    settleEffect(index, "preempted");
    if (e.startDelay <= 0.0 && !startEffect(index, e))
        return refuseEffect("NotSupportedError", "playEffect: the gamepad cannot play it, or is gone");

    const uint64_t number = ++g_effects;
    auto promise = std::make_shared<ev::Persistent>(ev::createPromise());
    playing()[index] = {number, promise};
    if (e.startDelay > 0.0) {
        hostSetTimeout([index, number, e] { if (isPlaying(index, number)) startEffect(index, e); }, e.startDelay);
    }
    hostSetTimeout([index, number] { if (isPlaying(index, number)) settleEffect(index, "complete"); },
                   e.startDelay + e.duration);
    return promise->get();
}

Value resetActuator(Value self, std::span<const Value>) {
    const int* pad = static_cast<const int*>(g_actuatorClass.unwrap(self));
    if (!pad) return refuseEffect(nullptr, "reset: not a GamepadHapticActuator");
    const int index = *pad;
    if (auto* engine = hostEngine()) {
        engine->gameInput().gamepadRumble(index, 0.0f, 0.0f, 0);
        engine->gameInput().gamepadRumbleTriggers(index, 0.0f, 0.0f, 0);
    }
    settleEffect(index, "preempted");
    const ev::Persistent promise(ev::createPromise());
    const ev::Persistent result(ev::fromUtf8("complete"));
    ev::resolvePromise(promise.get(), result.get());
    return promise.get();
}

Value makeActuator(int index) {
    ObjectBuilder b(g_actuatorClass.createInstance(std::make_unique<int>(index)));
    b.set("type", ev::fromUtf8("dual-rumble"));
    const Value effects = hostArrayOf(2, [](size_t i) -> Value {
        return ev::fromUtf8(i == 0 ? "dual-rumble" : "trigger-rumble");
    });
    b.set("effects", effects);
    return b.get();
}

}  // namespace

Value buildGamepadSnapshot(const engine::GamepadState& gp) {
    Value padVal = g_gamepadClass.createInstance(std::make_unique<int>(gp.index));
    ObjectBuilder obj(padVal);
    obj.set("id", ev::fromUtf8(gp.id));
    obj.set("index", ev::fromDouble(gp.index));
    obj.set("connected", ev::fromBool(gp.connected));
    obj.set("mapping", ev::fromUtf8("standard"));
    obj.set("timestamp", ev::fromDouble(gp.timestampMs));

    Value buttonsArr = hostArrayOf(engine::kGamepadButtonCount, [&gp](size_t i) -> Value {
        float value = gp.buttons[i];
        bool pressed = value >= engine::kGamepadTriggerPressThreshold;
        bool touched = pressed || (value > 0.0f);
        Value btnVal = g_gamepad_buttonClass.make(nullptr, [](void*) {});
        ObjectBuilder b(btnVal);
        b.set("pressed", ev::fromBool(pressed));
        b.set("touched", ev::fromBool(touched));
        b.set("value", ev::fromDouble(value));
        return b.get();
    });
    obj.set("buttons", buttonsArr);

    Value axesArr = hostArrayOf(engine::kGamepadAxisCount, [&gp](size_t i) -> Value {
        return ev::fromDouble(gp.axes[i]);
    });
    obj.set("axes", axesArr);

    int index = gp.index;
    // bro's own: the face-button labels to show ("xbox", "playstation",
    // "nintendo"), the viewer's choice or what the pad's name suggests.
    if (auto* eng = hostEngine()) obj.set("labels", ev::fromUtf8(eng->gameInput().gamepadLabels(index)));
    // No pad's touch surface is read.
    const Value touches = makeEmptyArray();
    obj.set("touches", touches);
    const Value actuator = makeActuator(index);
    obj.set("vibrationActuator", actuator);
    return obj.get();
}

Value makeNavigatorValue() {
    ObjectBuilder b;
    b.set("userAgent", ev::fromUtf8("Bro/1.0"));
    // The host's own OS, in the words browsers use for it (Chromium says
    // "MacIntel" on Apple silicon too). It said "Win32" everywhere, so a page
    // choosing ⌘ over Ctrl, or a notch size, by platform chose wrong on macOS.
#if defined(_WIN32)
    b.set("platform", ev::fromUtf8("Win32"));
#elif defined(__APPLE__)
    b.set("platform", ev::fromUtf8("MacIntel"));
#elif defined(__aarch64__)
    b.set("platform", ev::fromUtf8("Linux aarch64"));
#else
    b.set("platform", ev::fromUtf8("Linux x86_64"));
#endif
    b.set("maxTouchPoints", ev::fromDouble(0));
    b.def("getGamepads", 0, [](Value, std::span<const Value>) {
        auto* engine = hostEngine();
        if (!engine) {
            return hostArrayOf(0, [](size_t) { return ev::null(); });
        }
        engine->gameInput().useGamepads();   // the first call starts reading controllers
        const auto& pads = engine->gameInput().gamepads();
        return hostArrayOf(pads.size(), [&pads](size_t i) -> Value {
            if (!pads[i].connected) return ev::null();
            return buildGamepadSnapshot(pads[i]);
        });
    });
    return b.get();
}

// ---------------------------------------------------------------------------
// install
// ---------------------------------------------------------------------------

void installGamepadButtonGlobals() {
    g_gamepad_buttonClass.install(
        "GamepadButton", 0,
        // Not constructible: the IDL declares no constructor, and
        // HostClass::install turns a null body into the TypeError the
        // web specifies for `new GamepadButton()`.
        nullptr,
        decorateGamepadButtonProto);

    g_gamepadClass.install(
        "Gamepad", 0,
        // Not constructible: the IDL declares no constructor, and
        // HostClass::install turns a null body into the TypeError the
        // web specifies for `new Gamepad()`.
        nullptr,
        nullptr);

    g_actuatorClass.install("GamepadHapticActuator", 0, nullptr, [](ObjectBuilder& b) {
        b.def("playEffect", 1, playEffect);
        b.def("reset", 0, resetActuator);
    });

    g_gamepad_eventClass.install(
        "GamepadEvent", 1,
        [](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("Failed to construct 'GamepadEvent': 1 argument required");
            const std::string type = hostDomString(a[0]);
            uint32_t flags = 0;
            ev::Persistent pad(ev::null());
            if (a.size() >= 2 && ev::isObject(a[1])) {
                using namespace ev::EventFlag;
                if (ev::toBool(ev::getProperty(a[1], "bubbles"))) flags |= Bubbles;
                if (ev::toBool(ev::getProperty(a[1], "cancelable"))) flags |= Cancelable;
                if (ev::toBool(ev::getProperty(a[1], "composed"))) flags |= Composed;
                pad.set(ev::getProperty(a[1], "gamepad"));
                if (ev::isUndefined(pad.get())) pad.set(ev::null());
                if (!ev::isNull(pad.get()) && !g_gamepadClass.isInstance(pad.get()))
                    return ev::throwTypeError("Failed to construct 'GamepadEvent': gamepad is not a Gamepad");
            }
            ObjectBuilder b(ev::makeEvent(g_gamepad_eventClass.prototype(), type, flags));
            b.set("gamepad", pad.get());
            return b.get();
        },
        decorateGamepadEventProto);

    ev::GlobalValue evt = ev::globalValue("Event");
    if (evt.found && ev::isFunction(evt.value)) {
        Value evtProto = ev::getProperty(evt.value, "prototype");
        if (ev::isObject(evtProto)) {
            ev::setPrototype(g_gamepad_eventClass.prototype(), evtProto);
        }
    }
}

const HostClass& gamepadEventHostClass() {
    return g_gamepad_eventClass;
}

}  // namespace bro::bronze_host
