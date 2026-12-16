#pragma once

// The viewer's input settings over every app (docs/settings.md "Input
// assistance"): the input.keyboard.*, input.mouse.*, input.scroll.*,
// input.gamepad.* and input.actions.* keys. They sit between the devices and
// the page, so an app sees the keys, buttons, motion and sticks as the viewer
// shaped them without knowing.
//
// The keyboard part holds back, drops and makes events: slow keys (a key
// counts once held long enough), bounce keys (a press soon after the same
// key's release is ignored), sticky keys (a modifier pressed alone holds for
// the next key; twice locks it), and the engine's own key repeat. The text a
// key types goes with its key, held back, dropped or repeated alongside it.

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace bro::engine {

class Settings;

struct InputAssistConfig {
    // Keyboard.
    bool repeat = true;            // false: a held key never repeats
    double repeatDelayMs = 0;      // 0: the system's (unless repeatRate is set)
    double repeatRateHz = 0;       // 0: the system's (unless repeatDelayMs is set)
    double slowKeysMs = 0;
    double bounceKeysMs = 0;
    bool stickyKeys = false;
    // Mouse and wheel.
    bool swapButtons = false;
    float sensitivity = 1.0f;      // scales movementX/Y (relative motion)
    bool invertY = false;          // movementY
    bool invertScroll = false;
    // Gamepad.
    float stickDeadzone = 0.0f;    // radial, 0 - 0.5 (0: as the pad reports)
    float stickCurve = 1.0f;       // exponent on the deflection past the deadzone
    bool invertLeftY = false, invertRightY = false;
    bool swapSticks = false;
    bool swapConfirm = false;      // south and east trade places
    float vibration = 1.0f;
    std::string labels = "auto";   // auto, xbox, playstation, nintendo
    // Actions held by a press and let go by the next.
    std::set<std::string> toggleActions;

    bool keyboardActive() const {
        return !repeat || repeatDelayMs > 0 || repeatRateHz > 0 || slowKeysMs > 0 ||
               bounceKeysMs > 0 || stickyKeys;
    }
    bool engineRepeat() const { return repeat && (repeatDelayMs > 0 || repeatRateHz > 0); }
};

/// Put the keys' defaults in the settings' engine layer.
void defineInputAssistDefaults(Settings& settings);
InputAssistConfig readInputAssist(const Settings& settings);

/// A stick's deflection shaped by the deadzone and curve (radial: the
/// direction is kept, the length remapped).
void shapeStick(float& x, float& y, float deadzone, float curve);

class KeyboardAssist {
public:
    struct Sink {
        std::function<void(int keycode, int scancode, int mod, bool repeat)> down, up;
        std::function<void(const std::string& text)> text;
        /// The character a key types with these modifiers ("" for none).
        std::function<std::string(int scancode, int mod)> typed;
    };
    explicit KeyboardAssist(Sink sink) : sink_(std::move(sink)) {}

    void configure(const InputAssistConfig& cfg);
    const InputAssistConfig& config() const { return cfg_; }

    void keyDown(int keycode, int scancode, int mod, bool repeat, double nowMs);
    void keyUp(int keycode, int scancode, int mod, double nowMs);
    void text(const std::string& text);
    /// Slow keys come due and repeats fire.
    void tick(double nowMs);

    /// Modifiers sticky keys holds (latched or locked), as kmod bits.
    int latchedMods() const;
    int lockedMods() const;
    /// A click used the latched modifiers: the one-shot ones let go.
    void consumeLatch();
    void reset();

private:
    struct Held {
        int keycode = 0, scancode = 0, mod = 0;
        double downAt = 0, lastRepeatAt = 0;
        bool delivered = false, repeated = false;
        std::string text;
    };
    enum class TextMode { Pass, Drop, Buffer, Shifted };

    void deliverDown(Held& h, double nowMs);
    void modifierUp(int scancode);
    int groupOf(int scancode) const;   // 0 none, else the group's kmod bit

    Sink sink_;
    InputAssistConfig cfg_;
    std::map<int, Held> held_;
    std::map<int, double> lastRelease_;
    std::set<int> bounced_;
    int textOwner_ = 0;
    TextMode textMode_ = TextMode::Pass;
    int repeatKey_ = 0;                // the scancode the engine repeats
    // Sticky keys: per group (shift, ctrl, alt, gui), 0 off, 1 latched, 2 locked.
    std::map<int, int> sticky_;
    std::set<int> modsDown_;
    bool chordWhileMod_ = false;
};

} // namespace bro::engine
