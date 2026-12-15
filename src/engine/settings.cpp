#include "engine/settings.h"
#include "engine/engine.h"  // for GraphicsConfig, InputConfig
#include "util/json_in.h"
#include "util/json_out.h"
#include "util/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace bro::engine {

// ---------------------------------------------------------------------------
// JSON persistence helpers
// ---------------------------------------------------------------------------

static std::map<std::string, std::string> loadJson(const std::string& path) {
    std::map<std::string, std::string> result;
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return result;

    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    util::JsonValue root;
    if (!util::parseJson(content, root) || !root.isObject()) return result;
    for (const auto& [key, val] : root.object) {
        if (key.empty()) continue;
        if (val.isString()) {
            result[key] = val.string;
        } else if (val.type == util::JsonValue::Type::Bool) {
            result[key] = val.boolean ? "true" : "false";
        } else if (val.isNumber() && std::isfinite(val.number)) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%g", val.number);
            result[key] = buf;
        }
    }
    return result;
}

static void saveJson(const std::string& path,
                     const std::map<std::string, std::string>& data) {
    namespace fs = std::filesystem;
    util::JsonOut j;
    j.beginObject();
    for (const auto& [key, val] : data) {
        j.key(key).string(val);
    }
    j.endObject();
    const std::string text = j.str() + "\n";

    const fs::path dst(std::u8string(path.begin(), path.end()));
    std::error_code ec;
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    static std::atomic<uint64_t> s_seq{0};
    const fs::path tmp = dst.parent_path() /
                         fs::path(dst.filename().u8string() +
                                  std::u8string(u8".") +
                                  [&] {
                                      std::string s = std::to_string(pid) + "." +
                                                      std::to_string(s_seq.fetch_add(1, std::memory_order_relaxed)) +
                                                      ".tmp";
                                      return std::u8string(s.begin(), s.end());
                                  }());
    {
        std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            LOG_ERROR("Failed to save settings to %s", path.c_str());
            return;
        }
        file << text;
        if (!file.good()) {
            LOG_ERROR("Failed to write settings to %s", path.c_str());
            return;
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(tmp, ignored);
        LOG_ERROR("Failed to replace settings file %s: %s", path.c_str(), ec.message().c_str());
    }
}

// ---------------------------------------------------------------------------
// Construction / loading
// ---------------------------------------------------------------------------

Settings::Settings(const std::string& persistPath)
    : persistPath_(persistPath)
{
    // defaults_ already initialized by struct member initializers
    load();
    resolve();
}

void Settings::applyAppOverrides(const GraphicsConfig& gfx, const InputConfig& inp) {
    // Graphics fields from bro.json are treated as engine-layer defaults only,
    // so user selections in the settings UI always win and "Reset to Defaults"
    // returns to the app's preferred values.
    defaults_.graphics.width = gfx.width;
    defaults_.graphics.height = gfx.height;
    defaults_.graphics.vsync = gfx.vsync;
    defaults_.graphics.resizable = gfx.resizable;
    defaults_.graphics.maxFps = gfx.maxFps;

    InputSettings inpDef;
    if (inp.scrollSpeed != inpDef.scrollSpeed) {
        appOverrides_.input.scrollSpeed = inp.scrollSpeed;
        appPresence_.insert("input.scrollSpeed");
    }
    if (inp.doubleClickThresholdMs != inpDef.doubleClickThresholdMs) {
        appOverrides_.input.doubleClickThresholdMs = inp.doubleClickThresholdMs;
        appPresence_.insert("input.doubleClickThresholdMs");
    }
    if (inp.doubleClickDistancePx != inpDef.doubleClickDistancePx) {
        appOverrides_.input.doubleClickDistancePx = inp.doubleClickDistancePx;
        appPresence_.insert("input.doubleClickDistancePx");
    }

    resolve();
}

// ---------------------------------------------------------------------------
// Persistence
// ---------------------------------------------------------------------------

void Settings::load() {
    if (persistPath_.empty()) return;

    auto data = loadJson(persistPath_);
    for (auto& [key, value] : data) {
        applyToLayer(userOverrides_, userPresence_, key, value);
    }
}

void Settings::save() {
    if (persistPath_.empty()) return;

    std::map<std::string, std::string> data;
    for (auto& key : userPresence_) {
        data[key] = getString(key);
    }

    // Also save action bindings
    for (auto& binding : userOverrides_.input.actionBindings) {
        std::string k = "input.bindings." + binding.action;
        std::string v;
        for (size_t i = 0; i < binding.keys.size(); i++) {
            if (i > 0) v += ",";
            v += binding.keys[i];
        }
        data[k] = v;
    }

    saveJson(persistPath_, data);
}

// ---------------------------------------------------------------------------
// Set user overrides
// ---------------------------------------------------------------------------

void Settings::setUser(const std::string& key, const std::string& value) {
    applyToLayer(userOverrides_, userPresence_, key, value);
    resolve();
    save();

    // Extract category from dotted key
    auto dot = key.find('.');
    std::string category = (dot != std::string::npos) ? key.substr(0, dot) : key;
    std::string field = (dot != std::string::npos) ? key.substr(dot + 1) : key;

    if (changeCallback_) changeCallback_(category, field);
}

void Settings::setUser(const std::string& key, double value) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%g", value);
    setUser(key, std::string(buf));
}

void Settings::setUser(const std::string& key, bool value) {
    setUser(key, std::string(value ? "true" : "false"));
}

void Settings::setUser(const std::string& key, int value) {
    setUser(key, std::to_string(value));
}

// ---------------------------------------------------------------------------
// Set app defaults
// ---------------------------------------------------------------------------

void Settings::setDefault(const std::string& key, const std::string& value) {
    applyToLayer(appOverrides_, appPresence_, key, value);
    resolve();
}

void Settings::setDefault(const std::string& key, double value) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%g", value);
    setDefault(key, std::string(buf));
}

void Settings::setDefault(const std::string& key, bool value) {
    setDefault(key, std::string(value ? "true" : "false"));
}

void Settings::setDefault(const std::string& key, int value) {
    setDefault(key, std::to_string(value));
}

// ---------------------------------------------------------------------------
// Get resolved value as string
// ---------------------------------------------------------------------------

std::string Settings::getString(const std::string& key) const {
    auto& g = resolved_.graphics;
    auto& a = resolved_.audio;
    auto& i = resolved_.input;

    if (key == "graphics.width") return std::to_string(g.width);
    if (key == "graphics.height") return std::to_string(g.height);
    if (key == "graphics.fullscreen") return g.fullscreen ? "true" : "false";
    if (key == "graphics.vsync") return g.vsync ? "true" : "false";
    if (key == "graphics.resizable") return g.resizable ? "true" : "false";
    if (key == "graphics.maxFps") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", g.maxFps);
        return buf;
    }

    if (key == "audio.masterVolume") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", static_cast<double>(a.masterVolume));
        return buf;
    }
    if (key == "audio.musicVolume") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", static_cast<double>(a.musicVolume));
        return buf;
    }
    if (key == "audio.sfxVolume") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", static_cast<double>(a.sfxVolume));
        return buf;
    }
    if (key == "audio.muted") return a.muted ? "true" : "false";
    if (key == "audio.outputLatencyOffsetMs") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", a.outputLatencyOffsetMs);
        return buf;
    }

    if (key == "input.scrollSpeed") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", static_cast<double>(i.scrollSpeed));
        return buf;
    }
    if (key == "input.doubleClickThresholdMs") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", i.doubleClickThresholdMs);
        return buf;
    }
    if (key == "input.doubleClickDistancePx") {
        char buf[64]; snprintf(buf, sizeof(buf), "%g", static_cast<double>(i.doubleClickDistancePx));
        return buf;
    }

    if (key == "appearance.colorScheme") return resolved_.appearance.colorScheme;

    if (auto it = resolved_.custom.find(key); it != resolved_.custom.end()) return it->second;

    return "";
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

void Settings::resetCategory(const std::string& category) {
    std::string prefix = category + ".";
    std::vector<std::string> toRemove;
    for (auto& key : userPresence_) {
        if (key.substr(0, prefix.size()) == prefix) {
            toRemove.push_back(key);
        }
    }
    for (auto& key : toRemove) {
        userPresence_.erase(key);
    }

    if (category == "graphics") userOverrides_.graphics = GraphicsSettings{};
    else if (category == "audio") userOverrides_.audio = AudioSettings{};
    else if (category == "appearance") userOverrides_.appearance = AppearanceSettings{};
    else if (category == "input") {
        // Preserve action bindings when resetting input settings
        auto bindings = std::move(userOverrides_.input.actionBindings);
        userOverrides_.input = InputSettings{};
        userOverrides_.input.actionBindings = std::move(bindings);
    }
    for (auto& key : toRemove) userOverrides_.custom.erase(key);

    resolve();
    save();

    if (changeCallback_) changeCallback_(category, "*");
}

void Settings::resetAll() {
    userPresence_.clear();
    userOverrides_ = SettingsData{};
    resolve();
    save();

    if (changeCallback_) changeCallback_("*", "*");
}

// ---------------------------------------------------------------------------
// Action bindings
// ---------------------------------------------------------------------------

void Settings::defineEngineAction(const std::string& action,
                                  const std::vector<std::string>& defaultKeys) {
    declaredActions_.insert(action);
    // Add to defaults layer (lowest priority — apps and users can override)
    for (auto& b : defaults_.input.actionBindings) {
        if (b.action == action) {
            b.keys = defaultKeys;
            resolve();
            return;
        }
    }
    defaults_.input.actionBindings.push_back({action, defaultKeys});
    resolve();
}

void Settings::defineAction(const std::string& action,
                            const std::vector<std::string>& defaultKeys) {
    declaredActions_.insert(action);
    appDeclaredActions_.insert(action);
    // Add to app layer
    for (auto& b : appOverrides_.input.actionBindings) {
        if (b.action == action) {
            b.keys = defaultKeys;
            resolve();
            return;
        }
    }
    appOverrides_.input.actionBindings.push_back({action, defaultKeys});
    appPresence_.insert("input.bindings." + action);
    resolve();
}

void Settings::rebindAction(const std::string& action,
                            const std::vector<std::string>& keys) {
    // Add to user layer
    for (auto& b : userOverrides_.input.actionBindings) {
        if (b.action == action) {
            b.keys = keys;
            resolve();
            save();
            return;
        }
    }
    userOverrides_.input.actionBindings.push_back({action, keys});
    resolve();
    save();
}

void Settings::resetAction(const std::string& action) {
    auto& v = userOverrides_.input.actionBindings;
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (it->action == action) {
            v.erase(it);
            userPresence_.erase("input.bindings." + action);
            resolve();
            save();
            return;
        }
    }
}

void Settings::resetAllActions() {
    if (userOverrides_.input.actionBindings.empty()) return;
    for (auto& b : userOverrides_.input.actionBindings) {
        userPresence_.erase("input.bindings." + b.action);
    }
    userOverrides_.input.actionBindings.clear();
    resolve();
    save();
}

std::vector<ActionBinding> Settings::getAppActions() const {
    std::vector<ActionBinding> out;
    out.reserve(appDeclaredActions_.size());
    for (auto& b : resolved_.input.actionBindings) {
        if (appDeclaredActions_.count(b.action)) out.push_back(b);
    }
    return out;
}

std::vector<std::string> Settings::getKeysForAction(const std::string& action) const {
    for (auto& b : resolved_.input.actionBindings) {
        if (b.action == action) return b.keys;
    }
    return {};
}

std::string Settings::getActionForKey(const std::string& webKey) const {
    auto it = keyToAction_.find(webKey);
    return (it != keyToAction_.end()) ? it->second : "";
}

void Settings::setActionDeadzone(const std::string& action, float deadzone) {
    actionDeadzones_[action] = std::clamp(deadzone, 0.01f, 0.95f);
}

float Settings::getActionDeadzone(const std::string& action) const {
    auto it = actionDeadzones_.find(action);
    return (it != actionDeadzones_.end()) ? it->second : kDefaultActionDeadzone;
}

// ---------------------------------------------------------------------------
// Layer resolution
// ---------------------------------------------------------------------------

void Settings::resolve() {
    resolveGraphics();
    resolveAudio();
    resolveInput();
    resolveAppearance();
    resolveCustom();
    rebuildKeyToAction();
}

void Settings::resolveCustom() {
    auto& r = resolved_.custom;
    r = defaults_.custom;
    for (const auto& [k, v] : appOverrides_.custom) r[k] = v;
    for (const auto& [k, v] : userOverrides_.custom) r[k] = v;
}

void Settings::resolveAppearance() {
    auto& r = resolved_.appearance;
    r = defaults_.appearance;

    if (appPresence_.count("appearance.colorScheme"))
        r.colorScheme = appOverrides_.appearance.colorScheme;
    if (userPresence_.count("appearance.colorScheme"))
        r.colorScheme = userOverrides_.appearance.colorScheme;
}

void Settings::resolveGraphics() {
    auto& r = resolved_.graphics;
    r = defaults_.graphics; // start from defaults

    if (appPresence_.count("graphics.width")) r.width = appOverrides_.graphics.width;
    if (appPresence_.count("graphics.height")) r.height = appOverrides_.graphics.height;
    if (appPresence_.count("graphics.fullscreen")) r.fullscreen = appOverrides_.graphics.fullscreen;
    if (appPresence_.count("graphics.vsync")) r.vsync = appOverrides_.graphics.vsync;
    if (appPresence_.count("graphics.resizable")) r.resizable = appOverrides_.graphics.resizable;
    if (appPresence_.count("graphics.maxFps")) r.maxFps = appOverrides_.graphics.maxFps;

    if (userPresence_.count("graphics.width")) r.width = userOverrides_.graphics.width;
    if (userPresence_.count("graphics.height")) r.height = userOverrides_.graphics.height;
    if (userPresence_.count("graphics.fullscreen")) r.fullscreen = userOverrides_.graphics.fullscreen;
    if (userPresence_.count("graphics.vsync")) r.vsync = userOverrides_.graphics.vsync;
    if (userPresence_.count("graphics.resizable")) r.resizable = userOverrides_.graphics.resizable;
    if (userPresence_.count("graphics.maxFps")) r.maxFps = userOverrides_.graphics.maxFps;
}

void Settings::resolveAudio() {
    auto& r = resolved_.audio;
    r = defaults_.audio;

    if (appPresence_.count("audio.masterVolume")) r.masterVolume = appOverrides_.audio.masterVolume;
    if (appPresence_.count("audio.musicVolume")) r.musicVolume = appOverrides_.audio.musicVolume;
    if (appPresence_.count("audio.sfxVolume")) r.sfxVolume = appOverrides_.audio.sfxVolume;
    if (appPresence_.count("audio.muted")) r.muted = appOverrides_.audio.muted;
    if (appPresence_.count("audio.outputLatencyOffsetMs"))
        r.outputLatencyOffsetMs = appOverrides_.audio.outputLatencyOffsetMs;

    if (userPresence_.count("audio.masterVolume")) r.masterVolume = userOverrides_.audio.masterVolume;
    if (userPresence_.count("audio.musicVolume")) r.musicVolume = userOverrides_.audio.musicVolume;
    if (userPresence_.count("audio.sfxVolume")) r.sfxVolume = userOverrides_.audio.sfxVolume;
    if (userPresence_.count("audio.muted")) r.muted = userOverrides_.audio.muted;
    if (userPresence_.count("audio.outputLatencyOffsetMs"))
        r.outputLatencyOffsetMs = userOverrides_.audio.outputLatencyOffsetMs;
}

void Settings::resolveInput() {
    auto& r = resolved_.input;
    r = defaults_.input;

    if (appPresence_.count("input.scrollSpeed")) r.scrollSpeed = appOverrides_.input.scrollSpeed;
    if (appPresence_.count("input.doubleClickThresholdMs")) r.doubleClickThresholdMs = appOverrides_.input.doubleClickThresholdMs;
    if (appPresence_.count("input.doubleClickDistancePx")) r.doubleClickDistancePx = appOverrides_.input.doubleClickDistancePx;

    if (userPresence_.count("input.scrollSpeed")) r.scrollSpeed = userOverrides_.input.scrollSpeed;
    if (userPresence_.count("input.doubleClickThresholdMs")) r.doubleClickThresholdMs = userOverrides_.input.doubleClickThresholdMs;
    if (userPresence_.count("input.doubleClickDistancePx")) r.doubleClickDistancePx = userOverrides_.input.doubleClickDistancePx;

    // Merge action bindings: engine defaults < app overrides < user overrides
    r.actionBindings = defaults_.input.actionBindings;

    // App layer overrides defaults, adds new actions
    for (auto& appBinding : appOverrides_.input.actionBindings) {
        bool found = false;
        for (auto& resolvedBinding : r.actionBindings) {
            if (resolvedBinding.action == appBinding.action) {
                resolvedBinding.keys = appBinding.keys;
                found = true;
                break;
            }
        }
        if (!found) {
            r.actionBindings.push_back(appBinding);
        }
    }

    // User layer overrides everything — but only for actions the current
    // session has actually declared. User bindings for actions no app has
    // registered this session stay persisted on disk; they just don't
    // leak into this app's key->action map.
    for (auto& userBinding : userOverrides_.input.actionBindings) {
        if (!declaredActions_.count(userBinding.action)) continue;
        bool found = false;
        for (auto& resolvedBinding : r.actionBindings) {
            if (resolvedBinding.action == userBinding.action) {
                resolvedBinding.keys = userBinding.keys;
                found = true;
                break;
            }
        }
        if (!found) {
            r.actionBindings.push_back(userBinding);
        }
    }
}

void Settings::rebuildKeyToAction() {
    keyToAction_.clear();
    for (auto& binding : resolved_.input.actionBindings) {
        for (auto& key : binding.keys) {
            keyToAction_[key] = binding.action;
        }
    }
}

// ---------------------------------------------------------------------------
// Apply a key=value string to a settings layer
// ---------------------------------------------------------------------------

void Settings::applyToLayer(SettingsData& data, std::set<std::string>& presence,
                            const std::string& key, const std::string& value) {
    auto parseInt = [&](int& out) -> bool {
        try {
            size_t end = 0;
            int v = std::stoi(value, &end);
            if (end == 0) return false;
            out = v;
            return true;
        } catch (...) {
            LOG_WARN("settings: ignoring invalid integer '%s' for '%s'", value.c_str(), key.c_str());
            return false;
        }
    };
    auto parseDouble = [&](double& out) -> bool {
        try {
            size_t end = 0;
            double v = std::stod(value, &end);
            if (end == 0 || !std::isfinite(v)) return false;
            out = v;
            return true;
        } catch (...) {
            LOG_WARN("settings: ignoring invalid number '%s' for '%s'", value.c_str(), key.c_str());
            return false;
        }
    };
    auto parseFloat = [&](float& out) -> bool {
        double v = 0.0;
        if (!parseDouble(v)) return false;
        out = static_cast<float>(v);
        return true;
    };

    presence.insert(key);

    // Graphics
    if (key == "graphics.width") { if (!parseInt(data.graphics.width)) presence.erase(key); return; }
    if (key == "graphics.height") { if (!parseInt(data.graphics.height)) presence.erase(key); return; }
    if (key == "graphics.fullscreen") { data.graphics.fullscreen = (value == "true"); return; }
    if (key == "graphics.vsync") { data.graphics.vsync = (value == "true"); return; }
    if (key == "graphics.resizable") { data.graphics.resizable = (value == "true"); return; }
    if (key == "graphics.maxFps") { if (!parseDouble(data.graphics.maxFps)) presence.erase(key); return; }

    // Audio
    if (key == "audio.masterVolume") { if (!parseFloat(data.audio.masterVolume)) presence.erase(key); return; }
    if (key == "audio.musicVolume") { if (!parseFloat(data.audio.musicVolume)) presence.erase(key); return; }
    if (key == "audio.sfxVolume") { if (!parseFloat(data.audio.sfxVolume)) presence.erase(key); return; }
    if (key == "audio.muted") { data.audio.muted = (value == "true"); return; }
    if (key == "audio.outputLatencyOffsetMs") { if (!parseDouble(data.audio.outputLatencyOffsetMs)) presence.erase(key); return; }

    // Input
    if (key == "input.scrollSpeed") { if (!parseFloat(data.input.scrollSpeed)) presence.erase(key); return; }
    if (key == "input.doubleClickThresholdMs") { if (!parseDouble(data.input.doubleClickThresholdMs)) presence.erase(key); return; }
    if (key == "input.doubleClickDistancePx") { if (!parseFloat(data.input.doubleClickDistancePx)) presence.erase(key); return; }

    // Appearance
    if (key == "appearance.colorScheme") {
        // Constrain to the known values so a corrupt settings file can't feed
        // an arbitrary string into @media evaluation.
        if (value == "system" || value == "light" || value == "dark") {
            data.appearance.colorScheme = value;
        } else {
            presence.erase(key);
            LOG_WARN("appearance.colorScheme: invalid value '%s' (expected system|light|dark)",
                     value.c_str());
        }
        return;
    }

    // Action bindings: input.bindings.<action> = "Key1,Key2"
    const std::string bindingsPrefix = "input.bindings.";
    if (key.substr(0, bindingsPrefix.size()) == bindingsPrefix) {
        std::string action = key.substr(bindingsPrefix.size());
        std::vector<std::string> keys;
        std::istringstream ss(value);
        std::string k;
        while (std::getline(ss, k, ',')) {
            if (!k.empty()) keys.push_back(k);
        }

        for (auto& b : data.input.actionBindings) {
            if (b.action == action) {
                b.keys = keys;
                return;
            }
        }
        data.input.actionBindings.push_back({action, keys});
        return;
    }

    // Anything else is the app's own key. It has no typed field, so the
    // text is kept as given and resolves through the same three layers.
    // Presence stays set: that is what save() enumerates.
    data.custom[key] = value;
}

} // namespace bro::engine
