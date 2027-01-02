// `bro.settings` (docs/settings.md): the three-layer store's reads and writes,
// the action-binding surface, the polled action state, the display modes, and
// the change callback.
//
// TYPES CROSS AS TEXT, in both directions, because the store itself is text
// (a flat key -> string file) and the engine types the keys it owns while
// applying them. A read answers the resolved text typed by content —
// `true`/`false`, a number, JSON for an object the caller stored — which is the
// one rule that works for the engine's keys and an app's own alike. A write
// splits by JS type so the store's own stringification runs, the same one
// bro.json values go through.
//
// THE CHANGE CALLBACK is stored in a Persistent and called with (category, key)
// from the host task queue, posted by Engine's settings observer — the
// engine's own hook, which fires after it has applied the change.

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "engine/engine.h"
#include "engine/game_input.h"
#include "engine/settings.h"
#include "engine/system_panels.h"
#include "platform/window.h"
#include "util/model_dirs.h"

#include <cctype>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host {

namespace {

engine::Settings* store() {
    auto* eng = hostEngine();
    return eng ? eng->settings() : nullptr;
}

bool isNumericLiteral(std::string_view s) {
    if (s.empty()) return false;
    size_t i = 0;
    if (s[i] == '-') ++i;
    if (i >= s.size()) return false;
    bool haveInt = false;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        haveInt = true;
        ++i;
    }
    bool haveFrac = false;
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            haveFrac = true;
            ++i;
        }
        if (!haveInt && !haveFrac) return false;
    } else if (!haveInt) {
        return false;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    }
    return i == s.size();
}

ev::Value typedFromString(const std::string& text) {
    if (text.empty()) return ev::undefined();
    if (text == "true") return ev::fromBool(true);
    if (text == "false") return ev::fromBool(false);
    if (isNumericLiteral(text)) {
        return ev::fromDouble(std::strtod(text.c_str(), nullptr));
    }
    if (text[0] == '{' || text[0] == '[') {
        ev::CallResult r = ev::parseJson(text);
        if (!r.thrown) return r.value;
    }
    return ev::fromUtf8(text);
}

std::string stringifyJs(ev::Value v) {
    ev::Persistent vp(v);
    auto jsonG = ev::globalValue("JSON");
    if (!jsonG.found || !ev::isObject(jsonG.value)) return "{}";
    ev::Persistent jp(jsonG.value);
    ev::Value fn = ev::getProperty(jp.get(), "stringify");
    if (!ev::isFunction(fn)) return "{}";
    ev::Value arg = vp.get();
    ev::CallResult r = ev::call(fn, jp.get(), std::span<const ev::Value>(&arg, 1));
    if (r.thrown) ev::throwValue(r.value);
    return ev::isUndefined(r.value) ? std::string() : ev::toUtf8(r.value);
}

bool isJsArray(ev::Value v) {
    if (!ev::isObject(v)) return false;
    ev::Persistent vp(v);
    auto arrG = ev::globalValue("Array");
    if (!arrG.found || !ev::isObject(arrG.value)) return false;
    ev::Persistent ap(arrG.value);
    ev::Value fn = ev::getProperty(ap.get(), "isArray");
    if (!ev::isFunction(fn)) return false;
    ev::Value arg = vp.get();
    ev::CallResult r = ev::call(fn, ap.get(), std::span<const ev::Value>(&arg, 1));
    return !r.thrown && ev::toBool(r.value);
}

std::vector<std::string> readKeyList(ev::Value v, const char* what) {
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s.empty()) return {};
        return {s};
    }
    if (!isJsArray(v)) {
        ev::throwTypeError(std::string(what) + ": keys must be an array of binding strings");
    }
    ev::Persistent arr(v);
    ev::Value lenV = ev::getProperty(arr.get(), "length");
    const uint32_t len = ev::isNumber(lenV) ? static_cast<uint32_t>(ev::toDouble(lenV)) : 0;
    std::vector<std::string> out;
    out.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
        std::string s = ev::toUtf8(ev::getElement(arr.get(), i));
        if (!s.empty()) out.push_back(std::move(s));
    }
    return out;
}

ev::Value buildGraphics(const engine::GraphicsSettings& g) {
    ev::ObjectBuilder o;
    o.set("width", static_cast<double>(g.width));
    o.set("height", static_cast<double>(g.height));
    o.set("fullscreen", g.fullscreen);
    o.set("vsync", g.vsync);
    o.set("resizable", g.resizable);
    o.set("maxFps", static_cast<double>(g.maxFps));
    return o.build();
}

// The typed audio fields, then the output stage's keys (engine/audio_output.h)
// under their names past "audio." ("music.volume", "eq.bands", ...).
ev::Value buildAudio(const engine::SettingsData& data) {
    const engine::AudioSettings& a = data.audio;
    ev::ObjectBuilder o;
    o.set("masterVolume", static_cast<double>(a.masterVolume));
    o.set("muted", a.muted);
    o.set("outputLatencyOffsetMs", a.outputLatencyOffsetMs);
    for (const auto& [key, value] : data.custom) {
        if (key.compare(0, 6, "audio.") != 0) continue;
        ev::Persistent tv(typedFromString(value));
        o.set(key.substr(6), tv.get());
    }
    return o.build();
}

ev::Value buildInput(const engine::InputSettings& i) {
    ev::ObjectBuilder o;
    o.set("scrollSpeed", static_cast<double>(i.scrollSpeed));
    o.set("doubleClickThresholdMs", static_cast<double>(i.doubleClickThresholdMs));
    o.set("doubleClickDistancePx", static_cast<double>(i.doubleClickDistancePx));
    return o.build();
}

ev::Value buildAppearance(const engine::AppearanceSettings& a) {
    ev::ObjectBuilder o;
    o.set("colorScheme", a.colorScheme);
    return o.build();
}

ev::Value buildCustomCategory(const engine::SettingsData& data, const std::string& category) {
    const std::string prefix = category + ".";
    ev::ObjectBuilder o;
    for (const auto& [key, value] : data.custom) {
        if (key.compare(0, prefix.size(), prefix) != 0) continue;
        ev::Persistent tv(typedFromString(value));
        o.set(key.substr(prefix.size()), tv.get());
    }
    return o.build();
}

ev::Value buildActions(const std::vector<engine::ActionBinding>& actions) {
    ev::ArrayBuilder arr;
    for (const auto& a : actions) {
        ev::ArrayBuilder keys;
        for (const auto& k : a.keys) keys.push(k);
        ev::ObjectBuilder o;
        o.set("action", a.action);
        o.set("keys", keys.build());
        arr.push(o.build());
    }
    return arr.build();
}

// `models.dirs` names folders bro reads model weights from, and an app's own
// grants count them as readable from its next launch on: setting it is
// reading them, so each asks the host's gate first (host_access.h).
void requireSettingAccess(std::string_view key, const std::string& value) {
    if (key != "models.dirs") return;
    for (const std::string& dir : util::modelDirs(value)) requirePathAccess(dir, false);
}

// An action bound to a gamepad control needs controllers read (they are not
// at startup: GameInput::useGamepads).
void useGamepadsFor(const std::vector<std::string>& keys) {
    for (const auto& k : keys) {
        if (k.rfind("gamepad:", 0) == 0) {
            if (auto* eng = hostEngine()) eng->gameInput().useGamepads();
            return;
        }
    }
}

// { scope: 'app' | 'all' | 'auto' | 'both' } (settings.h SettingsScope);
// anything else is a TypeError.
engine::SettingsScope scopeFrom(ev::Value opts, engine::SettingsScope fallback, bool resets) {
    if (!ev::isObject(opts)) return fallback;
    const ev::Value v = ev::getProperty(opts, "scope");
    if (ev::isUndefined(v)) return fallback;
    const std::string s = ev::toUtf8(v);
    if (s == "app") return engine::SettingsScope::App;
    if (s == "all") return engine::SettingsScope::All;
    if (s == "auto" && !resets) return engine::SettingsScope::Auto;
    if (s == "both" && resets) return engine::SettingsScope::Both;
    ev::throwTypeError(resets ? "bro.settings: a reset's scope is 'app', 'all' or 'both'"
                              : "bro.settings: a write's scope is 'app', 'all' or 'auto'");
    return fallback;
}

bool isVideoOutputKey(const std::string& key) {
    for (const char* part : {"graphics.quality.", "graphics.picture.", "graphics.comfort.", "graphics.colorVision."})
        if (key.rfind(part, 0) == 0) return true;
    return false;
}

void writeSetting(bool isDefault, ev::Value keyV, ev::Value valV,
                  engine::SettingsScope scope = engine::SettingsScope::App) {
    ev::Persistent kp(keyV);
    ev::Persistent vp(valV);
    const std::string key = ev::toUtf8(kp.get());
    if (ev::isUndefined(vp.get())) {
        ev::throwTypeError("bro.settings: a value is required for " + key);
    }
    auto* s = store();
    if (ev::isBool(vp.get())) {
        if (!s) return;
        const bool b = ev::toBool(vp.get());
        if (isDefault) s->setDefault(key, b);
        else s->setUser(key, b, scope);
    } else if (ev::isNumber(vp.get())) {
        if (!s) return;
        const double d = ev::toDouble(vp.get());
        if (isDefault) s->setDefault(key, d);
        else s->setUser(key, d, scope);
    } else if (ev::isString(vp.get())) {
        const std::string str = ev::toUtf8(vp.get());
        requireSettingAccess(key, str);
        if (!s) return;
        if (isDefault) s->setDefault(key, str);
        else s->setUser(key, str, scope);
    } else {
        const std::string json = stringifyJs(vp.get());
        requireSettingAccess(key, json);
        if (!s) return;
        if (isDefault) s->setDefault(key, json);
        else s->setUser(key, json, scope);
    }
    // (A user's write is applied by the settings' change callback; an app's default has none.)
    if (isDefault && isVideoOutputKey(key))
        if (auto* eng = hostEngine()) eng->applyVideoSettings();
}

// ---- the bindings ----------------------------------------------------------

ev::Value settingsGetFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string key = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    auto* s = store();
    return typedFromString(s ? s->getString(key) : std::string());
}

ev::Value settingsGetAllFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    auto* s = store();
    if (!s) return ev::createObject();
    const std::string cat = (!args.empty() && !ev::isUndefined(args[0])) ? ev::toUtf8(args[0]) : std::string();
    const engine::SettingsData data = s->current();
    if (cat == "graphics") return buildGraphics(data.graphics);
    if (cat == "audio") return buildAudio(data);
    if (cat == "input") return buildInput(data.input);
    if (cat == "appearance") return buildAppearance(data.appearance);
    if (!cat.empty()) return buildCustomCategory(data, cat);

    ev::ObjectBuilder o;
    o.set("graphics", buildGraphics(data.graphics));
    o.set("audio", buildAudio(data));
    o.set("input", buildInput(data.input));
    o.set("appearance", buildAppearance(data.appearance));
    return o.build();
}

ev::Value settingsGetDefaultsFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    auto* s = store();
    if (!s) return ev::createObject();
    const std::string cat = (!args.empty() && !ev::isUndefined(args[0])) ? ev::toUtf8(args[0]) : std::string();
    if (cat == "graphics") return buildGraphics(s->graphicsDefaults());
    if (cat.empty()) {
        ev::ObjectBuilder o;
        o.set("graphics", buildGraphics(s->graphicsDefaults()));
        return o.build();
    }
    return ev::createObject();
}

// getUser(prefix?, {scope}): {key: value} of what the user set themselves
// under the prefix (a category, a part of one, or one key) in this app's own
// layer ('app', the default) or the all-apps profile ('all'), typed as get()
// types them.
ev::Value settingsGetUserFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    auto* s = store();
    ev::ObjectBuilder o;
    if (!s) return o.build();
    const std::string prefix = (!args.empty() && !ev::isUndefined(args[0])) ? ev::toUtf8(args[0]) : std::string();
    const auto scope = scopeFrom(args.size() > 1 ? args[1] : ev::undefined(), engine::SettingsScope::App, true);
    if (scope == engine::SettingsScope::Both) ev::throwTypeError("bro.settings.getUser: scope is 'app' or 'all'");
    for (const auto& [key, value] : s->userValues(prefix, scope)) {
        ev::Persistent tv(typedFromString(value));
        o.set(key, tv.get());
    }
    return o.build();
}

ev::Value settingsSetFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const auto scope = scopeFrom(args.size() > 2 ? args[2] : ev::undefined(), engine::SettingsScope::App, false);
    writeSetting(false,
                 args.empty() ? ev::undefined() : args[0],
                 args.size() > 1 ? args[1] : ev::undefined(), scope);
    return ev::undefined();
}

// scopeOf(key): where its value comes from, 'app', 'all' or 'default'.
ev::Value settingsScopeOfFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    auto* s = store();
    const std::string key = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    return ev::fromUtf8(s ? s->scopeOf(key) : std::string("default"));
}

bool settingsPerApp() { auto* s = store(); return s && s->perApp(); }

ev::Value settingsSetDefaultFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    writeSetting(true,
                 args.empty() ? ev::undefined() : args[0],
                 args.size() > 1 ? args[1] : ev::undefined());
    return ev::undefined();
}

// bro.settings.declare(key, spec): the app's own setting, described for the
// app's Preferences panel (system/lib/app-panel.js), its default set as
// setDefault would.
ev::Value settingsDeclareFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    ev::Persistent kp(args.empty() ? ev::undefined() : args[0]);
    ev::Persistent sp(args.size() > 1 ? args[1] : ev::undefined());
    const std::string key = ev::toUtf8(kp.get());
    if (key.empty()) ev::throwTypeError("bro.settings.declare: a key is required");
    if (!ev::isObject(sp.get())) ev::throwTypeError("bro.settings.declare: " + key + " needs a description object");
    ev::Value typeV = ev::getProperty(sp.get(), "type");
    const std::string type = ev::isUndefined(typeV) ? std::string() : ev::toUtf8(typeV);
    static constexpr std::string_view kTypes[] = {"toggle", "slider", "choice", "text", "color"};
    bool known = false;
    for (auto t : kTypes) known = known || type == t;
    if (!known)
        ev::throwTypeError("bro.settings.declare: " + key + "'s type is one of toggle, slider, choice, text, color, not '" +
                           type + "'");
    if (type == "choice") {
        ev::Value opts = ev::getProperty(sp.get(), "options");
        if (!isJsArray(opts)) ev::throwTypeError("bro.settings.declare: choice " + key + " needs options");
    }
    ev::Value def = ev::getProperty(sp.get(), "default");
    if (!ev::isUndefined(def)) writeSetting(true, kp.get(), def);
    const std::string spec = stringifyJs(sp.get());
    if (auto* s = store()) s->declare(key, spec);
    return ev::undefined();
}

ev::Value settingsResetFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    auto* s = store();
    if (!s) return ev::undefined();
    const std::string cat = (!args.empty() && !ev::isUndefined(args[0])) ? ev::toUtf8(args[0]) : std::string();
    const auto scope = scopeFrom(args.size() > 1 ? args[1] : ev::undefined(), engine::SettingsScope::App, true);
    if (!cat.empty()) s->resetCategory(cat, scope);
    else s->resetAll(scope);
    return ev::undefined();
}

ev::Value settingsDefineActionFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    ev::Persistent nameP(args.empty() ? ev::undefined() : args[0]);
    ev::Persistent keysP(args.size() > 1 ? args[1] : ev::undefined());
    ev::Persistent optsP(args.size() > 2 ? args[2] : ev::undefined());
    const std::string action = ev::toUtf8(nameP.get());
    std::vector<std::string> keys = readKeyList(keysP.get(), "bro.settings.defineAction");
    double deadzone = -1.0;
    if (!ev::isNull(optsP.get()) && ev::isObject(optsP.get())) {
        ev::Value dz = ev::getProperty(optsP.get(), "deadzone");
        if (ev::isNumber(dz)) deadzone = ev::toDouble(dz);
    }
    auto* s = store();
    if (!s) return ev::undefined();
    useGamepadsFor(keys);
    s->defineAction(action, keys);
    if (deadzone >= 0.0) s->setActionDeadzone(action, static_cast<float>(deadzone));
    return ev::undefined();
}

ev::Value settingsRebindActionFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    ev::Persistent nameP(args.empty() ? ev::undefined() : args[0]);
    ev::Persistent keysP(args.size() > 1 ? args[1] : ev::undefined());
    const std::string action = ev::toUtf8(nameP.get());
    std::vector<std::string> keys = readKeyList(keysP.get(), "bro.settings.rebindAction");
    useGamepadsFor(keys);
    if (auto* s = store()) s->rebindAction(action, keys);
    return ev::undefined();
}

ev::Value settingsResetActionFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string action = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    if (auto* s = store()) s->resetAction(action);
    return ev::undefined();
}

void settingsResetAllActions() {
    if (auto* s = store()) s->resetAllActions();
}

ev::Value settingsGetActionKeysFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string action = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    auto* s = store();
    ev::ArrayBuilder arr;
    if (s) {
        for (const auto& k : s->getKeysForAction(action)) arr.push(k);
    }
    return arr.build();
}

ev::Value settingsGetKeyActionFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string key = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    auto* s = store();
    const std::string a = s ? s->getActionForKey(key) : std::string();
    return a.empty() ? ev::null() : ev::fromUtf8(a);
}

ev::Value settingsGetActionStrengthFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string action = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    auto* eng = hostEngine();
    return ev::fromDouble(eng ? static_cast<double>(eng->gameInput().actionStrength(action)) : 0.0);
}

ev::Value settingsIsActionPressedFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string action = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    auto* eng = hostEngine();
    return ev::fromBool(eng && eng->gameInput().actionPressed(action));
}

ev::Value settingsGetActions() {
    auto* s = store();
    return buildActions(s ? s->getActions() : std::vector<engine::ActionBinding>{});
}

ev::Value settingsGetAppActions() {
    auto* s = store();
    return buildActions(s ? s->getAppActions() : std::vector<engine::ActionBinding>{});
}

ev::Value settingsGetDisplayModes() {
    auto* eng = hostEngine();
    auto* win = eng ? eng->window() : nullptr;
    ev::ArrayBuilder arr;
    if (win) {
        for (const auto& m : win->getDisplayModes()) {
            ev::ObjectBuilder o;
            o.set("width", static_cast<double>(m.width));
            o.set("height", static_cast<double>(m.height));
            o.set("refreshRate", m.refreshRate);
            arr.push(o.build());
        }
    }
    return arr.build();
}

// ---- the change callback ---------------------------------------------------

struct HostSettingsState {
    std::unique_ptr<ev::Persistent> onChange;
};

HostSettingsState& settingsState() {
    return hostContext().slot<HostSettingsState>(HostSlot::Settings);
}

HostSettingsState* settingsStateIfPresent() {
    return hostContext().slotIfPresent<HostSettingsState>(HostSlot::Settings);
}

ev::Value settingsOnChangeFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || !ev::isFunction(args[0])) {
        ev::throwTypeError("bro.settings.onChange: listener must be a function");
    }
    auto& st = settingsState();
    if (!st.onChange) st.onChange = std::make_unique<ev::Persistent>();
    st.onChange->set(args[0]);
    return ev::undefined();
}

ev::Value settingsOpenPreferencesFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string panel = args.empty() || ev::isUndefined(args[0]) ? std::string() : ev::toUtf8(args[0]);
    auto* eng = hostEngine();
    return ev::fromBool(eng && eng->systemPanels().openSettings(panel));
}

}  // namespace

void installSettingsApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value settingsObj = ev::getProperty(root.get(), "settings");
    if (!ev::isObject(settingsObj)) return;
    ev::bindNamespace(settingsObj, "bro.settings")
        .rawFn("get", 1, &settingsGetFn)
        .rawFn("getAll", 1, &settingsGetAllFn)
        .rawFn("getDefaults", 1, &settingsGetDefaultsFn)
        .rawFn("getUser", 1, &settingsGetUserFn)
        .rawFn("set", 2, &settingsSetFn)
        .rawFn("setDefault", 2, &settingsSetDefaultFn)
        .rawFn("reset", 1, &settingsResetFn)
        .rawFn("declare", 2, &settingsDeclareFn)
        .rawFn("scopeOf", 1, &settingsScopeOfFn)
        .prop<&settingsPerApp>("perApp")
        .rawFn("defineAction", 3, &settingsDefineActionFn)
        .rawFn("rebindAction", 2, &settingsRebindActionFn)
        .rawFn("resetAction", 1, &settingsResetActionFn)
        .fn<&settingsResetAllActions>("resetAllActions")
        .rawFn("getActionKeys", 1, &settingsGetActionKeysFn)
        .rawFn("getKeyAction", 1, &settingsGetKeyActionFn)
        .rawFn("getActionStrength", 1, &settingsGetActionStrengthFn)
        .rawFn("isActionPressed", 1, &settingsIsActionPressedFn)
        .fn<&settingsGetActions>("getActions")
        .fn<&settingsGetAppActions>("getAppActions")
        .fn<&settingsGetDisplayModes>("getDisplayModes")
        .rawFn("onChange", 1, &settingsOnChangeFn)
        .rawFn("openPreferences", 0, &settingsOpenPreferencesFn);
}

// The engine's observer fires INSIDE the setUser that made the change — which
// is inside the compiled program's own call to setNumber/setString/setBool.
// The listener is not run there: it is posted to the host task queue and
// delivered at the top of the next frame seam, the same place an image's
// load event is delivered (host_runtime.h, postHostTask), so compiled code
// re-enters only at a point the host owns.
void installSettingsObserver(engine::Engine& engine) {
    engine.setSettingsObserver([](const std::string& category, const std::string& key) {
        auto* st = settingsStateIfPresent();
        if (!st || !st->onChange) return;
        postHostTask([category, key]() {
            auto* cur = settingsStateIfPresent();
            if (!cur || !cur->onChange || !ev::isFunction(cur->onChange->get())) return;
            // Each argument in its own rooted slot before the call: fromUtf8
            // allocates, and the second allocation may move the first.
            ev::Persistent cat{ev::fromUtf8(category)};
            ev::Persistent k{ev::fromUtf8(key)};
            Value args[2] = {cat.get(), k.get()};
            ev::CallResult r = ev::call(cur->onChange->get(), ev::undefined(), args);
            if (r.thrown) reportBronzeError("bro.settings.onChange", r.value);
        });
    });
}

}  // namespace bro::bronze_host
