#pragma once

// Gamepad state shared between the engine input layer and the JS bindings.
// Real devices are opened through platform::gamepads(), by instance id.

#include <cstdint>
#include <string>

namespace bro::engine {

// W3C "standard" gamepad layout — 17 buttons, 4 axes.
//   buttons: 0 south  1 east  2 west  3 north  4 leftshoulder  5 rightshoulder
//            6 lefttrigger  7 righttrigger  8 back  9 start  10 leftstick
//            11 rightstick  12 dpup  13 dpdown  14 dpleft  15 dpright  16 guide
//   axes:    0 leftx  1 lefty  2 rightx  3 righty  (all -1..1)
inline constexpr int kGamepadButtonCount = 17;
inline constexpr int kGamepadAxisCount = 4;

/// One controller slot. Slots are stable for a device's lifetime (that's the
/// W3C Gamepad.index contract); a disconnected slot stays in the list with
/// connected=false and is reused by the next device that arrives.
struct GamepadState {
    int index = 0;                  // W3C Gamepad.index (slot position)
    uint32_t instanceId = 0;        // platform device instance id (0 = virtual pad)
    bool opened = false;            // open in platform::gamepads(); false for virtual pads
    std::string id;                 // W3C Gamepad.id (device name)
    bool connected = false;
    bool virtualPad = false;        // injected via the headless seam, no OS device
    float buttons[kGamepadButtonCount] = {};  // analog value 0..1 per button
    float axes[kGamepadAxisCount] = {};       // -1..1, as the viewer's settings shape them
    float rawAxes[kGamepadAxisCount] = {};    // -1..1, as the pad reports them
    // Per axis-direction action latch for "gamepad:<axis>+/-" bindings
    // ([axis][0] = negative direction, [axis][1] = positive). Set when the
    // deflection crosses the action's deadzone, cleared when it falls back
    // below deadzone * kActionAxisReleaseFactor (hysteresis — see
    // evaluateAxisActions in action_input.cpp).
    bool axisActionPressed[kGamepadAxisCount][2] = {};
    double timestampMs = 0.0;       // last state change (engine wall clock)
    // Last rumble request. The device only sees it for real pads; recorded for all
    // so the headless seam can observe what an app asked for.
    float rumbleStrong = 0.0f;
    float rumbleWeak = 0.0f;
    int rumbleDurationMs = 0;
    // Last trigger-rumble request (vibrationActuator "trigger-rumble").
    float rumbleLeftTrigger = 0.0f;
    float rumbleRightTrigger = 0.0f;
    int rumbleTriggerDurationMs = 0;
};

/// A button reads as pressed once its analog value crosses this (matters for
/// the trigger buttons 6/7, which are axes on the wire).
inline constexpr float kGamepadTriggerPressThreshold = 0.1f;

/// Hysteresis for axis-direction action bindings: pressed at deflection >=
/// deadzone, released only when it falls below deadzone * this factor (a 25%
/// release margin), so jitter right at the threshold can't spam down/up.
inline constexpr float kActionAxisReleaseFactor = 0.75f;

/// Canonical button name for a W3C standard-layout index ("south", "start",
/// "dpup", ...). These are the common mapping-string field names and are the
/// names used in `bro.settings` bindings ("gamepad:south"). nullptr if out of
/// range.
const char* gamepadButtonName(int w3cIndex);

/// Inverse of gamepadButtonName. -1 if unknown.
int gamepadButtonIndex(const std::string& name);

/// Canonical axis name for a W3C axis index ("leftx".."righty"); nullptr if
/// out of range.
const char* gamepadAxisName(int w3cIndex);

/// Inverse of gamepadAxisName. -1 if unknown.
int gamepadAxisIndex(const std::string& name);

} // namespace bro::engine
