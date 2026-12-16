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
#include <string>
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

}  // namespace

Value buildGamepadSnapshot(const engine::GamepadState& gp) {
    Value padVal = g_gamepadClass.make(nullptr, [](void*) {});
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
    ObjectBuilder actuator;
    actuator.set("type", ev::fromUtf8("dual-rumble"));
    Value effectsArr = hostArrayOf(2, [](size_t i) -> Value {
        return ev::fromUtf8(i == 0 ? "dual-rumble" : "trigger-rumble");
    });
    actuator.set("effects", effectsArr);

    actuator.def("playEffect", 2, [index](Value, std::span<const Value> a) -> Value {
        auto* engine = hostEngine();
        if (!engine) return ev::throwError("playEffect: no engine");

        bool triggerRumble = false;
        if (a.size() >= 1 && !ev::isObject(a[0]) && !ev::isUndefined(a[0])) {
            std::string t = ev::toUtf8(a[0]);
            triggerRumble = (t == "trigger-rumble");
            if (!triggerRumble && t != "dual-rumble") {
                return ev::throwTypeError(
                    "playEffect: only \"dual-rumble\" and \"trigger-rumble\" are supported");
            }
        }

        double duration = 0.0, strong = 0.0, weak = 0.0;
        double leftTrigger = 0.0, rightTrigger = 0.0;
        if (a.size() >= 2 && ev::isObject(a[1])) {
            const Value& params = a[1];  // the rooted slot, current across the reads
            Value v = ev::getProperty(params, "duration");
            if (!ev::isUndefined(v) && !ev::isObject(v)) duration = ev::toDouble(v);
            v = ev::getProperty(params, "strongMagnitude");
            if (!ev::isUndefined(v) && !ev::isObject(v)) strong = ev::toDouble(v);
            v = ev::getProperty(params, "weakMagnitude");
            if (!ev::isUndefined(v) && !ev::isObject(v)) weak = ev::toDouble(v);
            v = ev::getProperty(params, "leftTrigger");
            if (!ev::isUndefined(v) && !ev::isObject(v)) leftTrigger = ev::toDouble(v);
            v = ev::getProperty(params, "rightTrigger");
            if (!ev::isUndefined(v) && !ev::isObject(v)) rightTrigger = ev::toDouble(v);
        }

        engine::GameInput& input = engine->gameInput();
        bool ok = input.gamepadRumble(index, static_cast<float>(strong),
                                      static_cast<float>(weak),
                                      static_cast<int>(duration));
        if (triggerRumble) {
            ok = input.gamepadRumbleTriggers(index,
                                               static_cast<float>(leftTrigger),
                                               static_cast<float>(rightTrigger),
                                               static_cast<int>(duration)) && ok;
        }

        ev::Persistent p{ev::createPromise()};
        ev::Persistent result{ev::fromUtf8(ok ? "complete" : "preempted")};
        ev::resolvePromise(p.get(), result.get());
        return p.get();
    });

    actuator.def("reset", 0, [index](Value, std::span<const Value>) -> Value {
        if (auto* engine = hostEngine()) {
            engine->gameInput().gamepadRumble(index, 0.0f, 0.0f, 0);
            engine->gameInput().gamepadRumbleTriggers(index, 0.0f, 0.0f, 0);
        }
        ev::Persistent p{ev::createPromise()};
        ev::Persistent result{ev::fromUtf8("complete")};
        ev::resolvePromise(p.get(), result.get());
        return p.get();
    });

    obj.set("vibrationActuator", actuator.get());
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
    b.set("language", ev::fromUtf8("en-US"));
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

    g_gamepad_eventClass.install(
        "GamepadEvent", 1,
        [](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("Failed to construct 'GamepadEvent': 1 argument required");
            std::string type = ev::toUtf8(a[0]);
            Value inst = g_gamepad_eventClass.make(nullptr, [](void*) {});
            ObjectBuilder b(inst);
            b.set("type", ev::fromUtf8(type));
            if (a.size() >= 2 && ev::isObject(a[1])) {
                b.set("gamepad", ev::getProperty(a[1], "gamepad"));
            } else {
                b.set("gamepad", ev::null());
            }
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
