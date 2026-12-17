#include "engine/settings.h"
#include "engine/engine.h"  // for GraphicsConfig, InputConfig
#include "util/json_in.h"
#include "util/json_out.h"
#include "util/log.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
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

// A number as settings text: the shortest form that reads back the same, so
// a large one (a time in ms since the epoch) keeps every digit.
static std::string numberText(double v) {
    char buf[32];
    auto r = std::to_chars(buf, buf + sizeof(buf), v);
    return std::string(buf, r.ptr);
}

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
            result[key] = numberText(val.number);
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

// The keys that are each app's own whatever the scope: its window's size,
// fullscreen and kept placement, and its action bindings.
static bool appOnlyKey(const std::string& key) {
    return key == "graphics.width" || key == "graphics.height" || key == "graphics.fullscreen" ||
           key == "window.placement" || key.rfind("input.bindings.", 0) == 0;
}

// ---------------------------------------------------------------------------
// Construction / loading
// ---------------------------------------------------------------------------

Settings::Settings(const std::string& persistPath, const std::string& sharedPath)
    : persistPath_(persistPath)
    , sharedPath_(sharedPath)
    , perApp_(!sharedPath.empty() && sharedPath != persistPath)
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
    if (perApp_) {
        // (An app with no file of its own keeps everything in the profile:
        // its window and bindings stay out of this app, and its own keys
        // apply only where the engine defines them, resolveCustom.)
        for (auto& [key, value] : loadJson(sharedPath_))
            if (!appOnlyKey(key)) applyToLayer(sharedOverrides_, sharedPresence_, key, value);
    }
    if (persistPath_.empty()) return;

    auto data = loadJson(persistPath_);
    for (auto& [key, value] : data) {
        applyToLayer(userOverrides_, userPresence_, key, value);
    }
}

namespace {

std::string bindingText(const ActionBinding& binding) {
    std::string v;
    for (size_t i = 0; i < binding.keys.size(); i++) {
        if (i > 0) v += ",";
        v += binding.keys[i];
    }
    return v;
}

} // namespace

void Settings::save() {
    if (persistPath_.empty()) return;

    std::map<std::string, std::string> data;
    for (auto& key : userPresence_) {
        data[key] = valueString(userOverrides_, key);
    }

    // Also save action bindings
    for (auto& binding : userOverrides_.input.actionBindings)
        data["input.bindings." + binding.action] = bindingText(binding);

    saveJson(persistPath_, data);
}

void Settings::saveShared() {
    if (!perApp_) return;
    // Another app may have written the profile since this one loaded it:
    // its values stay, but for the keys this app set or forgot.
    std::map<std::string, std::string> data = loadJson(sharedPath_);
    for (const auto& key : sharedForgotten_) data.erase(key);
    for (const auto& key : sharedPresence_) data[key] = valueString(sharedOverrides_, key);
    saveJson(sharedPath_, data);
}

bool Settings::shareable(const std::string& key) const {
    if (appOnlyKey(key)) return false;
    static const char* kTyped[] = {"graphics.vsync", "graphics.resizable", "graphics.maxFps", "audio.masterVolume",
                                   "audio.muted", "audio.outputLatencyOffsetMs", "input.scrollSpeed",
                                   "input.doubleClickThresholdMs", "input.doubleClickDistancePx",
                                   "appearance.colorScheme"};
    for (const char* k : kTyped)
        if (key == k) return true;
    return defaults_.custom.count(key) != 0;
}

bool Settings::writesShared(const std::string& key, SettingsScope scope) const {
    if (!perApp_ || !shareable(key)) return false;
    if (scope == SettingsScope::Auto) return !userPresence_.count(key) && panelScope_ == SettingsScope::All;
    return scope == SettingsScope::All;
}

std::string Settings::scopeOf(const std::string& key) const {
    if (userPresence_.count(key)) return perApp_ ? "app" : "all";
    if (sharedPresence_.count(key)) return "all";
    return "default";
}

// ---------------------------------------------------------------------------
// Set user overrides
// ---------------------------------------------------------------------------

void Settings::setUser(const std::string& key, const std::string& value, SettingsScope scope) {
    if (writesShared(key, scope)) {
        applyToLayer(sharedOverrides_, sharedPresence_, key, value);
        sharedForgotten_.erase(key);
        resolve();
        saveShared();
    } else {
        applyToLayer(userOverrides_, userPresence_, key, value);
        resolve();
        save();
    }

    // Extract category from dotted key
    auto dot = key.find('.');
    std::string category = (dot != std::string::npos) ? key.substr(0, dot) : key;
    std::string field = (dot != std::string::npos) ? key.substr(dot + 1) : key;

    if (changeCallback_) changeCallback_(category, field);
}

void Settings::setUser(const std::string& key, double value, SettingsScope scope) {
    setUser(key, numberText(value), scope);
}

void Settings::setUser(const std::string& key, bool value, SettingsScope scope) {
    setUser(key, std::string(value ? "true" : "false"), scope);
}

void Settings::setUser(const std::string& key, int value, SettingsScope scope) {
    setUser(key, std::to_string(value), scope);
}

// ---------------------------------------------------------------------------
// Set app defaults
// ---------------------------------------------------------------------------

void Settings::setDefault(const std::string& key, const std::string& value) {
    applyToLayer(appOverrides_, appPresence_, key, value);
    resolve();
}

void Settings::setDefault(const std::string& key, double value) {
    setDefault(key, numberText(value));
}

void Settings::setDefault(const std::string& key, bool value) {
    setDefault(key, std::string(value ? "true" : "false"));
}

void Settings::setDefault(const std::string& key, int value) {
    setDefault(key, std::to_string(value));
}

void Settings::defineEngineDefaults(const std::vector<std::pair<std::string, std::string>>& defaults) {
    for (const auto& [key, value] : defaults) defaults_.custom[key] = value;
    resolve();
}

// ---------------------------------------------------------------------------
// Get resolved value as string
// ---------------------------------------------------------------------------

std::string Settings::getString(const std::string& key) const {
    return valueString(resolved_, key);
}

std::vector<std::pair<std::string, std::string>> Settings::userValues(const std::string& prefix,
                                                                      SettingsScope scope) const {
    const bool shared = perApp_ && scope == SettingsScope::All;
    const auto& presence = shared ? sharedPresence_ : userPresence_;
    const auto& data = shared ? sharedOverrides_ : userOverrides_;
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& key : presence) {
        const bool under = key == prefix || prefix.empty() ||
                           (key.size() > prefix.size() && key.compare(0, prefix.size(), prefix) == 0 &&
                            key[prefix.size()] == '.');
        if (under) out.emplace_back(key, valueString(data, key));
    }
    return out;
}

std::string Settings::valueString(const SettingsData& d, const std::string& key) {
    auto& g = d.graphics;
    auto& a = d.audio;
    auto& i = d.input;

    if (key == "graphics.width") return std::to_string(g.width);
    if (key == "graphics.height") return std::to_string(g.height);
    if (key == "graphics.fullscreen") return g.fullscreen ? "true" : "false";
    if (key == "graphics.vsync") return g.vsync ? "true" : "false";
    if (key == "graphics.resizable") return g.resizable ? "true" : "false";
    if (key == "graphics.maxFps") {
        return numberText(g.maxFps);
    }

    if (key == "audio.masterVolume") {
        return numberText(static_cast<double>(a.masterVolume));
    }
    if (key == "audio.muted") return a.muted ? "true" : "false";
    if (key == "audio.outputLatencyOffsetMs") {
        return numberText(a.outputLatencyOffsetMs);
    }

    if (key == "input.scrollSpeed") {
        return numberText(static_cast<double>(i.scrollSpeed));
    }
    if (key == "input.doubleClickThresholdMs") {
        return numberText(i.doubleClickThresholdMs);
    }
    if (key == "input.doubleClickDistancePx") {
        return numberText(static_cast<double>(i.doubleClickDistancePx));
    }

    if (key == "appearance.colorScheme") return d.appearance.colorScheme;

    if (auto it = d.custom.find(key); it != d.custom.end()) return it->second;

    return "";
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------

std::vector<std::string> Settings::resetLayer(SettingsData& data, std::set<std::string>& presence,
                                              const std::string& category) {
    std::string prefix = category + ".";
    std::vector<std::string> toRemove;
    // Every key under the category, or the one key it names ("audio.eq.on").
    for (auto& key : presence) {
        if (key == category || key.substr(0, prefix.size()) == prefix) {
            toRemove.push_back(key);
        }
    }
    for (auto& key : toRemove) {
        presence.erase(key);
    }

    if (category == "graphics") data.graphics = GraphicsSettings{};
    else if (category == "audio") data.audio = AudioSettings{};
    else if (category == "appearance") data.appearance = AppearanceSettings{};
    else if (category == "input") {
        // Preserve action bindings when resetting input settings
        auto bindings = std::move(data.input.actionBindings);
        data.input = InputSettings{};
        data.input.actionBindings = std::move(bindings);
    }
    for (auto& key : toRemove) data.custom.erase(key);
    return toRemove;
}

void Settings::resetCategory(const std::string& category, SettingsScope scope) {
    const bool app = !perApp_ || scope != SettingsScope::All;
    const bool shared = perApp_ && (scope == SettingsScope::All || scope == SettingsScope::Both);
    if (app) resetLayer(userOverrides_, userPresence_, category);
    if (shared)
        for (auto& key : resetLayer(sharedOverrides_, sharedPresence_, category)) sharedForgotten_.insert(key);
    resolve();
    if (app) save();
    if (shared) saveShared();

    // A reset of one key ("window.onTop") reaches its category's appliers too.
    if (changeCallback_) {
        const size_t dot = category.find('.');
        if (dot == std::string::npos) changeCallback_(category, "*");
        else changeCallback_(category.substr(0, dot), category.substr(dot + 1));
    }
}

void Settings::resetAll(SettingsScope scope) {
    const bool app = !perApp_ || scope != SettingsScope::All;
    const bool shared = perApp_ && (scope == SettingsScope::All || scope == SettingsScope::Both);
    if (app) {
        userPresence_.clear();
        userOverrides_ = SettingsData{};
        save();
    }
    if (shared) {
        sharedForgotten_.insert(sharedPresence_.begin(), sharedPresence_.end());
        sharedPresence_.clear();
        sharedOverrides_ = SettingsData{};
        saveShared();
    }
    resolve();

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

void Settings::declare(const std::string& key, const std::string& spec) {
    ++declaredGeneration_;
    for (auto& d : declared_)
        if (d.key == key) {
            d.spec = spec;
            return;
        }
    declared_.push_back({key, spec});
}

void Settings::clearDeclared() {
    if (declared_.empty()) return;
    declared_.clear();
    ++declaredGeneration_;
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

namespace {

struct LayerView {
    const SettingsData& data;
    const std::set<std::string>& presence;
};

} // namespace

// (Each resolve below walks the layers over the defaults, lowest first:
// bro.json's, the shared profile, this app's own.)

void Settings::resolveCustom() {
    auto& r = resolved_.custom;
    r = defaults_.custom;
    for (const auto& [k, v] : appOverrides_.custom) r[k] = v;
    // (The profile's keys only where the engine defines them: an app with no
    // file of its own keeps its own keys there too.)
    for (const auto& [k, v] : sharedOverrides_.custom)
        if (defaults_.custom.count(k)) r[k] = v;
    for (const auto& [k, v] : userOverrides_.custom) r[k] = v;
}

void Settings::resolveAppearance() {
    auto& r = resolved_.appearance;
    r = defaults_.appearance;
    const LayerView layers[] = {{appOverrides_, appPresence_}, {sharedOverrides_, sharedPresence_},
                                {userOverrides_, userPresence_}};
    for (const auto& l : layers)
        if (l.presence.count("appearance.colorScheme")) r.colorScheme = l.data.appearance.colorScheme;
}

void Settings::resolveGraphics() {
    auto& r = resolved_.graphics;
    r = defaults_.graphics; // start from defaults
    const LayerView layers[] = {{appOverrides_, appPresence_}, {sharedOverrides_, sharedPresence_},
                                {userOverrides_, userPresence_}};
    for (const auto& l : layers) {
        const auto& g = l.data.graphics;
        if (l.presence.count("graphics.width")) r.width = g.width;
        if (l.presence.count("graphics.height")) r.height = g.height;
        if (l.presence.count("graphics.fullscreen")) r.fullscreen = g.fullscreen;
        if (l.presence.count("graphics.vsync")) r.vsync = g.vsync;
        if (l.presence.count("graphics.resizable")) r.resizable = g.resizable;
        if (l.presence.count("graphics.maxFps")) r.maxFps = g.maxFps;
    }
}

void Settings::resolveAudio() {
    auto& r = resolved_.audio;
    r = defaults_.audio;
    const LayerView layers[] = {{appOverrides_, appPresence_}, {sharedOverrides_, sharedPresence_},
                                {userOverrides_, userPresence_}};
    for (const auto& l : layers) {
        const auto& a = l.data.audio;
        if (l.presence.count("audio.masterVolume")) r.masterVolume = a.masterVolume;
        if (l.presence.count("audio.muted")) r.muted = a.muted;
        if (l.presence.count("audio.outputLatencyOffsetMs")) r.outputLatencyOffsetMs = a.outputLatencyOffsetMs;
    }
}

void Settings::resolveInput() {
    auto& r = resolved_.input;
    r = defaults_.input;
    const LayerView layers[] = {{appOverrides_, appPresence_}, {sharedOverrides_, sharedPresence_},
                                {userOverrides_, userPresence_}};
    for (const auto& l : layers) {
        const auto& in = l.data.input;
        if (l.presence.count("input.scrollSpeed")) r.scrollSpeed = in.scrollSpeed;
        if (l.presence.count("input.doubleClickThresholdMs")) r.doubleClickThresholdMs = in.doubleClickThresholdMs;
        if (l.presence.count("input.doubleClickDistancePx")) r.doubleClickDistancePx = in.doubleClickDistancePx;
    }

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
        // Read as a number, so an integer written in exponent form ("1e+06",
        // as older settings files have it) is the integer, then truncated as
        // stoi would and held to int's range.
        try {
            size_t end = 0;
            const double v = std::stod(value, &end);
            if (end == 0 || !std::isfinite(v) || v < -2147483648.0 || v >= 2147483648.0) {
                LOG_WARN("settings: ignoring invalid integer '%s' for '%s'", value.c_str(), key.c_str());
                return false;
            }
            out = static_cast<int>(std::trunc(v));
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
        // Converting a double outside float's range is undefined ("1e39").
        if (std::fabs(v) > static_cast<double>((std::numeric_limits<float>::max)())) {
            LOG_WARN("settings: ignoring out-of-range number '%s' for '%s'", value.c_str(), key.c_str());
            return false;
        }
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
