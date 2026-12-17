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

/// Which of the user's layers a write or reset goes to. `App`: this app's own
/// file. `All`: the profile every app shares. `Auto`: this app's when it
/// already sets the key, else the Preferences panel's scope (panelScope).
/// `Both`, for resets: either. Without a file of its own (an app with no
/// id) the app's layer is the shared one, and every scope reaches it.
enum class SettingsScope { App, All, Auto, Both };

// ---------------------------------------------------------------------------
// Settings manager — layered priority system
//   engine defaults < app overrides (bro.json) < the user's all-apps profile
//   (shared, persisted) < the user's own for this app (persisted)
// ---------------------------------------------------------------------------

class Settings {
public:
    /// `persistPath`: this app's file. `sharedPath`: the all-apps profile,
    /// empty (or the same file) when the app has no file of its own.
    explicit Settings(const std::string& persistPath, const std::string& sharedPath = {});

    /// The app has a layer of its own over the shared profile.
    bool perApp() const { return perApp_; }
    /// Where a key's value comes from: "app" (this app's own), "all" (the
    /// shared profile), or "default" (bro.json or the engine).
    std::string scopeOf(const std::string& key) const;
    /// A key the shared profile can hold: the engine's own keys, but the
    /// window's size and fullscreen, the action bindings and an app's own
    /// keys, which are this app's whatever the scope.
    bool shareable(const std::string& key) const;
    /// The Preferences panel's scope for its writes (App or All).
    void setPanelScope(SettingsScope scope) { panelScope_ = scope == SettingsScope::App ? scope : SettingsScope::All; }
    SettingsScope panelScope() const { return panelScope_; }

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
    void setUser(const std::string& key, const std::string& value, SettingsScope scope = SettingsScope::App);
    void setUser(const std::string& key, double value, SettingsScope scope = SettingsScope::App);
    void setUser(const std::string& key, bool value, SettingsScope scope = SettingsScope::App);
    void setUser(const std::string& key, int value, SettingsScope scope = SettingsScope::App);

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
    /// key) in one layer (App or All), as text: what a reset of that prefix
    /// forgets, to put back.
    std::vector<std::pair<std::string, std::string>> userValues(const std::string& prefix,
                                                                SettingsScope scope = SettingsScope::App) const;

    // --- Reset ---
    /// Forget the user's values under a category or key in the layers
    /// `scope` names (Auto is App).
    void resetCategory(const std::string& category, SettingsScope scope = SettingsScope::App);
    void resetAll(SettingsScope scope = SettingsScope::App);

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

    // --- The app's own settings, described for Preferences ---
    /// bro.settings.declare: `spec` is the description as JSON (label, type,
    /// options, range, group, tab), shown in the app's Preferences panel.
    /// Declaring a key again replaces it; the order is the first declare's.
    void declare(const std::string& key, const std::string& spec);
    struct Declared { std::string key, spec; };
    const std::vector<Declared>& declared() const { return declared_; }
    /// Bumped by every declare or clear, for a panel to rebuild.
    uint64_t declaredGeneration() const { return declaredGeneration_; }
    /// Forget them (the app reloads and declares again).
    void clearDeclared();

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
    // The layer a write goes to is the shared one.
    bool writesShared(const std::string& key, SettingsScope scope) const;
    // Forget a category or key from one layer; the keys forgotten.
    std::vector<std::string> resetLayer(SettingsData& data, std::set<std::string>& presence,
                                        const std::string& category);
    void saveShared();

    // The layers, lowest first (defaults_ under them all, resolved_ the sum).
    SettingsData defaults_;
    SettingsData appOverrides_;
    SettingsData sharedOverrides_;
    SettingsData userOverrides_;
    SettingsData resolved_;

    // Track which fields have been explicitly set
    std::set<std::string> appPresence_;
    std::set<std::string> sharedPresence_;
    std::set<std::string> userPresence_;
    // Shared keys this app forgot since load: a save takes them out of the
    // file, which another app may have written meanwhile.
    std::set<std::string> sharedForgotten_;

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

    std::vector<Declared> declared_;
    uint64_t declaredGeneration_ = 0;

    std::string persistPath_;
    std::string sharedPath_;
    bool perApp_ = false;
    SettingsScope panelScope_ = SettingsScope::All;
    ChangeCallback changeCallback_;
};

} // namespace bro::engine
