#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::engine {

// Forward declarations for applyAppOverrides
struct GraphicsConfig;
struct InputConfig;

// ---------------------------------------------------------------------------
// Settings data structs
// ---------------------------------------------------------------------------

struct GraphicsSettings {
    int width = 1920;
    int height = 1080;
    bool fullscreen = false;
    bool vsync = true;
    bool resizable = true;
    double maxFps = 0.0;  // present-rate cap independent of vsync (0 = uncapped)
};

// The output stage's keys (sound groups, equalizers, hearing, ...) are
// `audio.*` keys without typed fields, defined with their engine defaults by
// engine/audio_output.h.
struct AudioSettings {
    float masterVolume = 1.0f;
    bool muted = false;
    double outputLatencyOffsetMs = 0.0;
};

struct AppearanceSettings {
    // Preferred color scheme for CSS `@media (prefers-color-scheme: ...)`.
    // "system" follows the OS theme; "light"/"dark" force a scheme.
    std::string colorScheme = "system";
};

struct ActionBinding {
    std::string action;
    std::vector<std::string> keys;
};

/// Default deadzone for gamepad-axis action bindings ("gamepad:leftx+" etc.):
/// the magnitude an axis must reach along the bound direction to count as
/// pressed. Matches the analog-trigger press threshold convention (0.1).
inline constexpr float kDefaultActionDeadzone = 0.1f;

struct InputSettings {
    float scrollSpeed = 48.0f;
    double doubleClickThresholdMs = 500.0;
    float doubleClickDistancePx = 5.0f;
    std::vector<ActionBinding> actionBindings;
};

struct SettingsData {
    GraphicsSettings graphics;
    AudioSettings audio;
    InputSettings input;
    AppearanceSettings appearance;
    // Keys the engine has no typed field for — an app's own
    // `game.difficulty` — kept as the text they were set with, per layer, so
    // they resolve and persist exactly like the typed ones (settings.md
    // promises that). The JS side types them by content on the way out.
    std::map<std::string, std::string> custom;
};

// ---------------------------------------------------------------------------
// Settings manager — three-layer priority system
//   engine defaults < app overrides (bro.json) < user overrides (persisted)
// ---------------------------------------------------------------------------

class Settings {
public:
    explicit Settings(const std::string& persistPath);

    /// Apply app-level overrides from bro.json config. Called once at init.
    void applyAppOverrides(const GraphicsConfig& gfx, const InputConfig& inp);

    // --- Resolved (final) values ---
    const SettingsData& current() const { return resolved_; }
    const GraphicsSettings& graphics() const { return resolved_.graphics; }
    const GraphicsSettings& graphicsDefaults() const { return defaults_.graphics; }
    const AudioSettings& audio() const { return resolved_.audio; }
    const InputSettings& input() const { return resolved_.input; }
    const AppearanceSettings& appearance() const { return resolved_.appearance; }

    // --- User overrides (persisted) ---
    void setUser(const std::string& key, const std::string& value);
    void setUser(const std::string& key, double value);
    void setUser(const std::string& key, bool value);
    void setUser(const std::string& key, int value);

    // --- App defaults (non-persisted) ---
    void setDefault(const std::string& key, const std::string& value);
    void setDefault(const std::string& key, double value);
    void setDefault(const std::string& key, bool value);
    void setDefault(const std::string& key, int value);

    /// Engine-layer defaults for keys without typed fields (the lowest
    /// layer: apps and users override them, a reset returns to them).
    void defineEngineDefaults(const std::vector<std::pair<std::string, std::string>>& defaults);

    /// Get a setting value as string (for JS API).
    std::string getString(const std::string& key) const;
    /// The values the user has set themselves under `prefix` ("audio", or one
    /// key), as text: what a reset of that prefix forgets, to put back.
    std::vector<std::pair<std::string, std::string>> userValues(const std::string& prefix) const;

    // --- Reset ---
    void resetCategory(const std::string& category);
    void resetAll();

    // --- Action bindings ---
    void defineEngineAction(const std::string& action, const std::vector<std::string>& defaultKeys);
    void defineAction(const std::string& action, const std::vector<std::string>& defaultKeys);
    void rebindAction(const std::string& action, const std::vector<std::string>& keys);
    /// Remove the user-level rebind for a single action, reverting to
    /// app/engine defaults. Other action overrides are left intact.
    void resetAction(const std::string& action);
    /// Remove all user-level rebinds for actions at once.
    void resetAllActions();
    std::vector<std::string> getKeysForAction(const std::string& action) const;
    std::string getActionForKey(const std::string& webKey) const;
    /// Per-action deadzone for gamepad-axis bindings (app-declared alongside
    /// defineAction, not persisted). Clamped to [0.01, 0.95] so the
    /// deadzone-rescale (m - dz) / (1 - dz) stays well-defined.
    void setActionDeadzone(const std::string& action, float deadzone);
    float getActionDeadzone(const std::string& action) const;
    /// All resolved bindings (engine + app declared). Used internally.
    const std::vector<ActionBinding>& getActions() const { return resolved_.input.actionBindings; }
    /// Only bindings declared by the current app via defineAction. This is
    /// what the System → Input panel surfaces — engine-wide shortcuts like
    /// perf overlay toggles aren't an app concern.
    std::vector<ActionBinding> getAppActions() const;

    // --- Persistence ---
    void save();
    void load();

    // --- Change notification ---
    using ChangeCallback = std::function<void(const std::string& category,
                                              const std::string& key)>;
    void setChangeCallback(ChangeCallback cb) { changeCallback_ = std::move(cb); }

private:
    void resolve();
    void resolveGraphics();
    void resolveAudio();
    void resolveInput();
    void resolveAppearance();
    void resolveCustom();
    static std::string valueString(const SettingsData& d, const std::string& key);
    void rebuildKeyToAction();

    // Apply a key=value into a SettingsData + mark presence
    void applyToLayer(SettingsData& data, std::set<std::string>& presence,
                      const std::string& key, const std::string& value);

    // Three layers
    SettingsData defaults_;
    SettingsData appOverrides_;
    SettingsData userOverrides_;
    SettingsData resolved_;

    // Track which fields have been explicitly set
    std::set<std::string> appPresence_;
    std::set<std::string> userPresence_;

    // Action binding reverse lookup: web key -> action name
    std::unordered_map<std::string, std::string> keyToAction_;

    // Per-action axis deadzones (see setActionDeadzone). App-declared each
    // session, never persisted.
    std::unordered_map<std::string, float> actionDeadzones_;

    // Actions declared by the running app/engine this session. User-layer
    // bindings for any other action persist on disk (so settings are shared
    // across apps) but do NOT participate in key->action resolution — an
    // app's keys shouldn't be stolen by a sibling app's saved binding for
    // an action this app never asked for.
    std::set<std::string> declaredActions_;

    // Subset of declaredActions_ registered by the current app via
    // defineAction (engine-wide actions declared via defineEngineAction
    // are excluded — they're not listed on the app's Input panel).
    std::set<std::string> appDeclaredActions_;

    std::string persistPath_;
    ChangeCallback changeCallback_;
};

} // namespace bro::engine
