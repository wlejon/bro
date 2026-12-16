#pragma once
// Game input: the controllers (W3C Gamepad slots, real devices by platform
// instance id and the headless seam's virtual pads) and the action bindings
// of bro.settings ("jump" -> key / mouse button / gamepad button / axis
// direction), polled by name and dispatched as `action` events on the body.
// The engine's input paths report keys, mouse buttons and controller changes
// here; scripts read it through Engine::gameInput().

#include "engine/gamepad.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::engine {

class Engine;

class GameInput {
public:
    explicit GameInput(Engine& engine);

    // ---- controllers -------------------------------------------------------
    const std::vector<GamepadState>& gamepads() const { return gamepads_; }
    // Start reading real controllers, once: the first navigator.getGamepads(),
    // gamepad listener or "gamepad:" binding calls it. Not at startup, where
    // finding them would cost every app ~200 ms, and not on bro-server.
    void useGamepads();
    void handleGamepadAdded(uint32_t instanceId);
    void handleGamepadRemoved(uint32_t instanceId);
    void handleGamepadButton(uint32_t instanceId, int button, bool down);  // platform::GamepadButton
    void handleGamepadAxis(uint32_t instanceId, int axis, float value);    // platform::GamepadAxis
    // The headless seam: pads with no OS device behind them.
    int  gamepadConnectVirtual(const std::string& id);
    bool gamepadDisconnectVirtual(int index);
    bool gamepadSetVirtualButton(int index, int w3cButton, bool pressed, float value);
    bool gamepadSetVirtualAxis(int index, int w3cAxis, float value);
    // vibrationActuator: recorded on every pad, sent to a real one.
    bool gamepadRumble(int index, float strongMagnitude, float weakMagnitude, int durationMs);
    bool gamepadRumbleTriggers(int index, float leftMagnitude, float rightMagnitude, int durationMs);
    // Close every real device (shutdown).
    void closeAllGamepads();
    // The viewer's input settings changed (input_assist.h): the sticks are
    // shaped again, and actions no longer toggled let go.
    void inputAssistChanged();
    // The face-button labels to show for a pad: "xbox" (A B X Y),
    // "playstation" (shapes) or "nintendo" (B A Y X), the viewer's choice or,
    // on "auto", what the pad's name suggests ("xbox" when it suggests none).
    std::string gamepadLabels(int index) const;

    // ---- actions -----------------------------------------------------------
    // The bound inputs' strongest value (0..1) / whether any is held.
    float actionStrength(const std::string& action) const;
    bool actionPressed(const std::string& action) const;
    // A key is held / released, in any of the engine's windows: what the
    // polled queries read.
    void noteKeyHeld(int keycode, const std::string& webKey) { heldKeys_[keycode] = webKey; }
    void noteKeyReleased(int keycode) { heldKeys_.erase(keycode); }
    // Fire the `action` event bound to `key` ("Space", "mouse:left",
    // "gamepad:south", ...), if one is.
    void dispatchActionEventForKey(const std::string& key, const char* phase,
                                   float strength, int gamepadIndex = -1);
    // A DOM mouse button changed (0 left, 1 middle, 2 right, ...).
    void dispatchMouseButtonAction(int domButton, bool down);

private:
    GamepadState* gamepadByInstance(uint32_t instanceId);
    GamepadState* connectedGamepadAt(int index);
    GamepadState& allocateGamepadSlot();
    void gamepadButtonChanged(GamepadState& gp, int w3cIndex, float value);
    void gamepadAxisChanged(GamepadState& gp, int w3cAxis, float value);
    void evaluateAxisActions(GamepadState& gp, int w3cAxis);
    // The logical stick (0 left, 1 right) shaped from its pad stick.
    void shapeGamepadStick(GamepadState& gp, int stick);
    void dispatchGamepadConnectionEvent(const GamepadState& gp, bool connected);

    Engine& engine_;
    std::vector<GamepadState> gamepads_;
    bool gamepadsStarted_ = false;
    std::unordered_map<int, std::string> heldKeys_;  // keycode -> web key, while down
    int actionMouseDownMask_ = 0;
    // Toggled actions (input.actions.toggle) a press has turned on.
    std::unordered_map<std::string, bool> toggled_;
};

} // namespace bro::engine
