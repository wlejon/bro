// Game controllers on macOS through the GameController framework: every pad
// it presents with the standard layout (GCExtendedGamepad). Their state is
// read once a frame and compared; a change ends a wait. Rumble is a pad's
// haptic engines, one for each motor.
#include "platform/cocoa/cocoa_backend.h"
#include "platform/event_loop.h"
#include "platform/gamepads.h"
#include "util/log.h"

#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>

#include <algorithm>
#include <array>
#include <vector>

namespace bro::platform::cocoa {

namespace {

constexpr size_t kButtons = static_cast<size_t>(GamepadButton::DpadRight) + 1;
constexpr size_t kAxes = static_cast<size_t>(GamepadAxis::RightTrigger) + 1;

struct State {
    std::array<bool, kButtons> buttons{};
    std::array<float, kAxes> axes{};
};

// One motor: a haptic engine at a place of the pad.
struct Motor {
    GCHapticsLocality place;
    CHHapticEngine* engine = nil;
    id<CHHapticPatternPlayer> player = nil;

    bool run(GCController* pad, float strength, int durationMs) {
        [player stopAtTime:0 error:nil];
        player = nil;
        if (strength <= 0.0f || durationMs <= 0) return true;
        NSError* error = nil;
        if (!engine) {
            engine = [pad.haptics createEngineWithLocality:place];
            // Stopped by macOS (the application went to the back): made again
            // for the next one.
            engine.playsHapticsOnly = YES;
            engine.autoShutdownEnabled = YES;
        }
        if (![engine startAndReturnError:&error]) {
            LOG_INFO("Gamepad rumble: %s", utf8(error.localizedDescription).c_str());
            engine = nil;
            return false;
        }
        CHHapticEvent* event = [[CHHapticEvent alloc]
            initWithEventType:CHHapticEventTypeHapticContinuous
                   parameters:@[ [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity
                                                                               value:std::min(strength, 1.0f)] ]
                 relativeTime:0
                     duration:durationMs / 1000.0];
        CHHapticPattern* pattern = [[CHHapticPattern alloc] initWithEvents:@[ event ] parameters:@[] error:&error];
        player = pattern ? [engine createPlayerWithPattern:pattern error:&error] : nil;
        return [player startAtTime:0 error:&error];
    }
};

struct Pad {
    uint32_t id;
    GCController* controller;
    State state;
    std::vector<Motor> motors;
    bool gone = false;
    bool announced = false;

    Motor* motor(GCHapticsLocality place) {
        if (![controller.haptics.supportedLocalities containsObject:place]) return nullptr;
        for (Motor& m : motors)
            if ([m.place isEqualToString:place]) return &m;
        motors.push_back({place});
        return &motors.back();
    }
};

std::vector<Pad> g_pads;
bool g_started = false;
uint32_t g_nextId = 1;

Pad* padOf(uint32_t id) {
    for (Pad& p : g_pads)
        if (p.id == id && !p.gone) return &p;
    return nullptr;
}

State read(GCExtendedGamepad* g) {
    State s;
    auto button = [&](GamepadButton b, GCControllerButtonInput* input) { s.buttons[static_cast<size_t>(b)] = input.pressed; };
    auto axis = [&](GamepadAxis a, float v) { s.axes[static_cast<size_t>(a)] = v; };
    button(GamepadButton::South, g.buttonA);
    button(GamepadButton::East, g.buttonB);
    button(GamepadButton::West, g.buttonX);
    button(GamepadButton::North, g.buttonY);
    button(GamepadButton::Back, g.buttonOptions);
    button(GamepadButton::Guide, g.buttonHome);
    button(GamepadButton::Start, g.buttonMenu);
    button(GamepadButton::LeftStick, g.leftThumbstickButton);
    button(GamepadButton::RightStick, g.rightThumbstickButton);
    button(GamepadButton::LeftShoulder, g.leftShoulder);
    button(GamepadButton::RightShoulder, g.rightShoulder);
    button(GamepadButton::DpadUp, g.dpad.up);
    button(GamepadButton::DpadDown, g.dpad.down);
    button(GamepadButton::DpadLeft, g.dpad.left);
    button(GamepadButton::DpadRight, g.dpad.right);
    // The framework's sticks are +y up; the web's are +y down.
    axis(GamepadAxis::LeftX, g.leftThumbstick.xAxis.value);
    axis(GamepadAxis::LeftY, -g.leftThumbstick.yAxis.value);
    axis(GamepadAxis::RightX, g.rightThumbstick.xAxis.value);
    axis(GamepadAxis::RightY, -g.rightThumbstick.yAxis.value);
    axis(GamepadAxis::LeftTrigger, g.leftTrigger.value);
    axis(GamepadAxis::RightTrigger, g.rightTrigger.value);
    return s;
}

void connected(GCController* controller) {
    if (!controller.extendedGamepad) return;
    for (const Pad& p : g_pads)
        if (p.controller == controller && !p.gone) return;
    Pad pad{};
    pad.id = g_nextId++;
    pad.controller = controller;
    controller.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad*, GCControllerElement*) { wakeWait(); };
    g_pads.push_back(std::move(pad));
    wakeWait();
}

void disconnected(GCController* controller) {
    for (Pad& p : g_pads)
        if (p.controller == controller) p.gone = true;
    wakeWait();
}

class CocoaGamepads final : public Gamepads {
public:
    void start() override {
        if (g_started) return;
        g_started = true;
        // Both, and the pads' own handlers, on the main thread.
        NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
        [center addObserverForName:GCControllerDidConnectNotification
                            object:nil
                             queue:NSOperationQueue.mainQueue
                        usingBlock:^(NSNotification* n) { connected(n.object); }];
        [center addObserverForName:GCControllerDidDisconnectNotification
                            object:nil
                             queue:NSOperationQueue.mainQueue
                        usingBlock:^(NSNotification* n) { disconnected(n.object); }];
        for (GCController* controller in GCController.controllers) connected(controller);
    }
    bool open(uint32_t id, std::string* error) override {
        if (padOf(id)) return true;
        if (error) *error = "the controller is gone";
        return false;
    }
    void close(uint32_t id) override {
        if (Pad* p = padOf(id)) p->motors.clear();
    }
    std::string name(uint32_t id) override {
        const Pad* p = padOf(id);
        return p ? utf8(p->controller.vendorName) : "";
    }
    bool rumble(uint32_t id, float strong, float weak, int durationMs) override {
        return run(id, GCHapticsLocalityLeftHandle, strong, GCHapticsLocalityRightHandle, weak, durationMs);
    }
    bool rumbleTriggers(uint32_t id, float left, float right, int durationMs) override {
        return run(id, GCHapticsLocalityLeftTrigger, left, GCHapticsLocalityRightTrigger, right, durationMs);
    }

private:
    static bool run(uint32_t id, GCHapticsLocality a, float strengthA, GCHapticsLocality b, float strengthB, int durationMs) {
        Pad* p = padOf(id);
        if (!p) return false;
        @autoreleasepool {
            // Each in turn: finding the second may move the first.
            bool ran = false;
            if (Motor* m = p->motor(a)) ran = m->run(p->controller, strengthA, durationMs);
            if (Motor* m = p->motor(b)) ran = m->run(p->controller, strengthB, durationMs) || ran;
            return ran;
        }
    }
};

}  // namespace

Gamepads& gamepads() {
    static CocoaGamepads g;
    return g;
}

void pollGamepads(EventLoop& loop) {
    if (g_pads.empty()) return;
    @autoreleasepool {
        // By index: a handler may start a rumble, but only connecting a pad,
        // which waits for the next pump, changes the list.
        for (size_t i = 0; i < g_pads.size(); ++i) {
            Pad& pad = g_pads[i];
            if (!pad.announced) {
                pad.announced = true;
                if (loop.onGamepadAdded) loop.onGamepadAdded(pad.id);
            }
            if (pad.gone) {
                if (loop.onGamepadRemoved) loop.onGamepadRemoved(pad.id);
                continue;
            }
            const State was = pad.state;
            const State now = pad.state = read(pad.controller.extendedGamepad);
            for (size_t b = 0; b < kButtons; ++b)
                if (was.buttons[b] != now.buttons[b] && loop.onGamepadButton)
                    loop.onGamepadButton(pad.id, static_cast<int>(b), now.buttons[b]);
            for (size_t a = 0; a < kAxes; ++a)
                if (was.axes[a] != now.axes[a] && loop.onGamepadAxis)
                    loop.onGamepadAxis(pad.id, static_cast<int>(a), now.axes[a]);
        }
        std::erase_if(g_pads, [](const Pad& p) { return p.gone; });
    }
}

}  // namespace bro::platform::cocoa
