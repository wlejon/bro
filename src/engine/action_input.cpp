// GameInput's action bindings (game_input.h) — the device-independent half of the
// bro.settings action system. One binding string vocabulary:
//
//   "w", "ArrowUp", " "     web KeyboardEvent.key values      (keyboard)
//   "mouse:left"            left/middle/right/x1/x2           (mouse buttons)
//   "gamepad:south"         W3C standard-layout button names  (gamepad buttons;
//                           the analog triggers press past 0.1)
//   "gamepad:leftx+"        stick axis + direction            (axis bindings;
//                           pressed past the action's deadzone, released with
//                           hysteresis at deadzone * kActionAxisReleaseFactor)
//
// This file owns: the shared "action" CustomEvent dispatch, mouse-button
// action edges, axis-direction edge detection, and the polled
// actionStrength()/actionPressed() surface behind
// bro.settings.getActionStrength()/isActionPressed().
//
// Per-device edge production stays with the device code (keyboard in
// input_keyboard.cpp, gamepad buttons in gamepad.cpp) — they all funnel into
// dispatchActionEventForKey() here.

#include "engine/game_input.h"
#include "engine/engine.h"
#include "engine/settings.h"

#include "dom/event_dispatch.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"

#include <algorithm>
#include <cstring>

namespace bro::engine {

// ---------------------------------------------------------------------------
// Binding-string parsing
// ---------------------------------------------------------------------------

// "mouse:<name>" -> DOM MouseEvent.button index, -1 if not a mouse binding.
static int mouseBindingButton(const std::string& key) {
    if (key.rfind("mouse:", 0) != 0) return -1;
    const std::string name = key.substr(6);
    if (name == "left")   return 0;
    if (name == "middle") return 1;
    if (name == "right")  return 2;
    if (name == "x1")     return 3;   // back
    if (name == "x2")     return 4;   // forward
    return -1;
}

// MouseEvent.buttons bit for a DOM button index. Mirrors domButtonMask in
// input_common.cpp (DOM swaps right (2) and middle (4) relative to 1<<n).
static int actionDomButtonMask(int domButton) {
    switch (domButton) {
        case 0: return 1;   // left
        case 1: return 4;   // middle
        case 2: return 2;   // right
        case 3: return 8;   // back
        case 4: return 16;  // forward
        default: return 0;
    }
}

// "gamepad:<axis><+|->" -> axis index + direction (0 = negative, 1 =
// positive). Returns false for anything else (including button names).
static bool parseAxisBinding(const std::string& key, int& axisOut, int& dirOut) {
    if (key.rfind("gamepad:", 0) != 0) return false;
    std::string name = key.substr(8);
    if (name.size() < 2) return false;
    char sign = name.back();
    if (sign != '+' && sign != '-') return false;
    int axis = gamepadAxisIndex(name.substr(0, name.size() - 1));
    if (axis < 0) return false;
    axisOut = axis;
    dirOut = (sign == '+') ? 1 : 0;
    return true;
}

// Deadzone-rescaled magnitude of an axis deflection along one direction.
static float rescaleAxisMagnitude(float axisValue, int dir, float deadzone) {
    float m = (dir == 1) ? std::max(axisValue, 0.0f) : std::max(-axisValue, 0.0f);
    return std::clamp((m - deadzone) / (1.0f - deadzone), 0.0f, 1.0f);
}

// DOM button index -> "mouse:<name>" tail.
static const char* mouseButtonBindingName(int domButton) {
    switch (domButton) {
        case 0: return "left";
        case 1: return "middle";
        case 2: return "right";
        case 3: return "x1";
        case 4: return "x2";
        default: return nullptr;
    }
}

static std::string escapeJson(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Shared "action" event dispatch
// ---------------------------------------------------------------------------

void GameInput::dispatchActionEventForKey(const std::string& key, const char* phase,
                                       float strength, int gamepadIndex) {
    Settings* settings = engine_.settings();
    dom::Document* doc = engine_.document();
    if (!settings || !doc || !doc->body()) return;
    std::string action = settings->getActionForKey(key);
    if (action.empty()) return;
    // A toggled action (input.actions.toggle): a press turns it on and the
    // next press off; releases do nothing.
    if (engine_.inputAssist().toggleActions.count(action)) {
        if (std::strcmp(phase ? phase : "", "down") != 0) return;
        bool& on = toggled_[action];
        on = !on;
        phase = on ? "down" : "up";
        strength = on ? 1.0f : 0.0f;
    }

    dom::CustomEvent evt("action", /*bubbles=*/true, /*cancelable=*/true);
    evt.setIsTrusted(true);

    std::string detail = "{";
    detail += "\"action\":\"" + escapeJson(action) + "\"";
    detail += ",\"phase\":\"" + escapeJson(phase ? phase : "") + "\"";
    detail += ",\"key\":\"" + escapeJson(key) + "\"";
    detail += ",\"strength\":" + std::to_string(strength);
    if (gamepadIndex >= 0) {
        detail += ",\"gamepad\":" + std::to_string(gamepadIndex);
    }
    detail += "}";
    evt.setDetail(detail);

    dom::dispatchDomEvent(doc->body(), evt);
}

// ---------------------------------------------------------------------------
// Mouse-button action edges
// ---------------------------------------------------------------------------

void GameInput::dispatchMouseButtonAction(int domButton, bool down) {
    const char* name = mouseButtonBindingName(domButton);
    if (!name) return;
    const int mask = actionDomButtonMask(domButton);
    if (down) {
        if (actionMouseDownMask_ & mask) return;  // duplicate down
        std::string key = std::string("mouse:") + name;
        Settings* settings = engine_.settings();
        if (!settings || settings->getActionForKey(key).empty()) return;
        actionMouseDownMask_ |= mask;
        dispatchActionEventForKey(key, "down", 1.0f);
    } else {
        if (!(actionMouseDownMask_ & mask)) return;  // never saw the down
        actionMouseDownMask_ &= ~mask;
        dispatchActionEventForKey(std::string("mouse:") + name, "up", 0.0f);
    }
}

// ---------------------------------------------------------------------------
// Gamepad axis-direction action edges (hysteresis latch per pad + direction)
// ---------------------------------------------------------------------------

void GameInput::evaluateAxisActions(size_t gpIndex, int w3cAxis) {
    if (gpIndex >= gamepads_.size() || !gamepads_[gpIndex].connected) return;
    Settings* settings = engine_.settings();
    if (!settings) return;
    const char* axisName = gamepadAxisName(w3cAxis);
    if (!axisName) return;

    const float v = gamepads_[gpIndex].axes[w3cAxis];
    for (int dir = 0; dir < 2; dir++) {
        if (gpIndex >= gamepads_.size() || !gamepads_[gpIndex].connected) return;
        std::string key = std::string("gamepad:") + axisName + (dir ? "+" : "-");
        std::string action = settings->getActionForKey(key);
        if (action.empty()) {
            gamepads_[gpIndex].axisActionPressed[w3cAxis][dir] = false;
            continue;
        }
        const float m = (dir == 1) ? std::max(v, 0.0f) : std::max(-v, 0.0f);
        const float dz = settings->getActionDeadzone(action);
        const bool was = gamepads_[gpIndex].axisActionPressed[w3cAxis][dir];
        // Hysteresis: press at >= deadzone, release only below
        // deadzone * kActionAxisReleaseFactor so threshold jitter can't
        // spam down/up pairs.
        const bool now = was ? (m >= dz * kActionAxisReleaseFactor) : (m >= dz);
        if (now == was) continue;
        gamepads_[gpIndex].axisActionPressed[w3cAxis][dir] = now;
        const float strength = now ? rescaleAxisMagnitude(v, dir, dz) : 0.0f;
        const int padIdx = gamepads_[gpIndex].index;
        dispatchActionEventForKey(key, now ? "down" : "up", strength, padIdx);
    }
}

// ---------------------------------------------------------------------------
// Polled action state
// ---------------------------------------------------------------------------

float GameInput::actionStrength(const std::string& action) const {
    const Settings* settings = engine_.settings();
    const int pressedButtons = engine_.pressedMouseButtons();
    if (!settings) return 0.0f;
    if (engine_.inputAssist().toggleActions.count(action)) {
        auto it = toggled_.find(action);
        return it != toggled_.end() && it->second ? 1.0f : 0.0f;
    }
    float best = 0.0f;
    for (const auto& key : settings->getKeysForAction(action)) {
        // Mouse button: 0/1.
        int domButton = mouseBindingButton(key);
        if (domButton >= 0) {
            if (pressedButtons & actionDomButtonMask(domButton)) best = 1.0f;
            continue;
        }
        // Gamepad axis direction: deadzone-rescaled deflection, max over pads.
        int axis = 0, dir = 0;
        if (parseAxisBinding(key, axis, dir)) {
            const float dz = settings->getActionDeadzone(action);
            for (const auto& gp : gamepads_) {
                if (!gp.connected) continue;
                best = std::max(best, rescaleAxisMagnitude(gp.axes[axis], dir, dz));
            }
            continue;
        }
        // Gamepad button: analog value (0/1 digital, analog triggers).
        if (key.rfind("gamepad:", 0) == 0) {
            int button = gamepadButtonIndex(key.substr(8));
            if (button >= 0) {
                for (const auto& gp : gamepads_) {
                    if (!gp.connected) continue;
                    best = std::max(best, gp.buttons[button]);
                }
            }
            continue;
        }
        // Keyboard: held -> 1.
        for (const auto& [keycode, webKey] : heldKeys_) {
            if (webKey == key) { best = 1.0f; break; }
        }
    }
    return best;
}

bool GameInput::actionPressed(const std::string& action) const {
    const Settings* settings = engine_.settings();
    const int pressedButtons = engine_.pressedMouseButtons();
    if (!settings) return false;
    if (engine_.inputAssist().toggleActions.count(action)) {
        auto it = toggled_.find(action);
        return it != toggled_.end() && it->second;
    }
    for (const auto& key : settings->getKeysForAction(action)) {
        int domButton = mouseBindingButton(key);
        if (domButton >= 0) {
            if (pressedButtons & actionDomButtonMask(domButton)) return true;
            continue;
        }
        int axis = 0, dir = 0;
        if (parseAxisBinding(key, axis, dir)) {
            // Use the hysteresis latch so polling agrees with the event edges.
            for (const auto& gp : gamepads_) {
                if (gp.connected && gp.axisActionPressed[axis][dir]) return true;
            }
            continue;
        }
        if (key.rfind("gamepad:", 0) == 0) {
            int button = gamepadButtonIndex(key.substr(8));
            if (button >= 0) {
                for (const auto& gp : gamepads_) {
                    if (gp.connected &&
                        gp.buttons[button] >= kGamepadTriggerPressThreshold)
                        return true;
                }
            }
            continue;
        }
        for (const auto& [keycode, webKey] : heldKeys_) {
            if (webKey == key) return true;
        }
    }
    return false;
}

} // namespace bro::engine
