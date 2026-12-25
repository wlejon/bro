// Desktop integration, focus/blur events, screen capture, tray, hotkeys,
// single-instance for `bro.window`, and headless's `__host.window` test hooks.
// Split from native_window.cpp to keep files focused.

#include "bronze_host/native_window.h"
#include "bronze_host/native_window_internal.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_event_classes.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"
#include "engine/viewer_style.h"
#include "platform/desktop_bell.h"
#include "platform/desktop_hotkeys.h"
#include "platform/desktop_notifications.h"
#include "platform/desktop_progress.h"
#include "platform/desktop_single_instance.h"
#include "platform/desktop_tray.h"
#include "platform/window.h"
#include "util/asset_path.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host {

namespace {

struct WindowDesktopState {
    std::unique_ptr<ev::Persistent> broWinObj;
    std::unique_ptr<ev::Persistent> onFocusHandler;
    std::unique_ptr<ev::Persistent> onBlurHandler;
    std::vector<std::unique_ptr<ev::Persistent>> focusListeners;
    std::vector<std::unique_ptr<ev::Persistent>> blurListeners;

    std::map<std::string, std::unique_ptr<ev::Persistent>> trayItemCallbacks;
    std::map<uint32_t, std::unique_ptr<ev::Persistent>> hotkeyCallbacks;
    std::unique_ptr<ev::Persistent> singleInstanceCallback;
    bool simulatedHookMasked = false;
};

WindowDesktopState& desktopState() {
    return hostContext().slot<WindowDesktopState>(HostSlot::WindowDesktop);
}

WindowDesktopState* desktopStateIfPresent() {
    return hostContext().slotIfPresent<WindowDesktopState>(HostSlot::WindowDesktop);
}

PerCompartment& captureDesktopSlot() {
    static PerCompartment s_slot;
    return s_slot;
}

// A notification's icon: a file, or a name in the desktop's icon theme.
// A file is found as any asset is, from the app's folder.
std::string readableIcon(const std::string& icon) {
    if (icon.empty()) return icon;
    const std::string file = util::resolveAssetPath(icon);
    std::error_code ec;
    const bool namesFile =
        icon.find_first_of("/\\") != std::string::npos ||
        std::filesystem::exists(std::filesystem::path(std::u8string(file.begin(), file.end())), ec);
    if (!namesFile) return icon;
    requirePathAccess(file, false);
    return file;
}

std::string jsonEscapeString(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
    return out;
}

ev::Value makeErrorWithCode(const std::string& msg, const char* code) {
    ev::Persistent msgP(ev::fromUtf8(msg));
    ev::Persistent errVal(ev::createObject());
    auto ctor = ev::globalValue("Error");
    if (ctor.found && ev::isFunction(ctor.value)) {
        ev::Persistent cP(ctor.value);
        ev::Value arg = msgP.get();
        ev::CallResult r = ev::construct(cP.get(), std::span<const ev::Value>(&arg, 1));
        if (!r.thrown) errVal.set(r.value);
    }
    ev::Persistent codeP(ev::fromUtf8(code));
    ev::setProperty(errVal.get(), "code", codeP.get());
    return errVal.get();
}

ev::Value rejectWithError(const std::string& msg, const char* code) {
    ev::Persistent errP(makeErrorWithCode(msg, code));
    auto promG = ev::globalValue("Promise");
    if (promG.found && ev::isObject(promG.value)) {
        ev::Persistent promP(promG.value);
        ev::Value rejFn = ev::getProperty(promP.get(), "reject");
        if (ev::isFunction(rejFn)) {
            ev::Value arg = errP.get();
            ev::CallResult r = ev::call(rejFn, promP.get(), std::span<const ev::Value>(&arg, 1));
            if (!r.thrown) return r.value;
        }
    }
    ev::throwValue(errP.get());
}

void addListenerTo(std::vector<std::unique_ptr<ev::Persistent>>& list, ev::Value fn) {
    const uint64_t bits = ev::toBits(fn);
    for (const auto& p : list) {
        if (p && ev::toBits(p->get()) == bits) return;
    }
    list.push_back(std::make_unique<ev::Persistent>(fn));
}

void removeListenerFrom(std::vector<std::unique_ptr<ev::Persistent>>& list, ev::Value fn) {
    const uint64_t bits = ev::toBits(fn);
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] && ev::toBits(list[i]->get()) == bits) {
            list.erase(list.begin() + static_cast<ptrdiff_t>(i));
            return;
        }
    }
}

// ---- focus & blur ----------------------------------------------------------

ev::Value onFocusGet() {
    auto* st = desktopStateIfPresent();
    return (st && st->onFocusHandler && ev::isFunction(st->onFocusHandler->get()))
        ? st->onFocusHandler->get() : ev::null();
}

void onFocusSet(ev::Value cb) {
    auto& st = desktopState();
    if (!st.onFocusHandler) st.onFocusHandler = std::make_unique<ev::Persistent>();
    st.onFocusHandler->set(ev::isFunction(cb) ? cb : ev::null());
}

ev::Value onBlurGet() {
    auto* st = desktopStateIfPresent();
    return (st && st->onBlurHandler && ev::isFunction(st->onBlurHandler->get()))
        ? st->onBlurHandler->get() : ev::null();
}

void onBlurSet(ev::Value cb) {
    auto& st = desktopState();
    if (!st.onBlurHandler) st.onBlurHandler = std::make_unique<ev::Persistent>();
    st.onBlurHandler->set(ev::isFunction(cb) ? cb : ev::null());
}

ev::Value winAddEventListenerFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[1])) return ev::undefined();
    ev::Persistent fnP(args[1]);
    const std::string type = ev::toUtf8(args[0]);
    auto& st = desktopState();
    if (type == "focus") addListenerTo(st.focusListeners, fnP.get());
    else if (type == "blur") addListenerTo(st.blurListeners, fnP.get());
    return ev::undefined();
}

ev::Value winRemoveEventListenerFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.size() < 2) return ev::undefined();
    auto* st = desktopStateIfPresent();
    if (!st) return ev::undefined();
    ev::Persistent fnP(args[1]);
    const std::string type = ev::toUtf8(args[0]);
    if (type == "focus") removeListenerFrom(st->focusListeners, fnP.get());
    else if (type == "blur") removeListenerFrom(st->blurListeners, fnP.get());
    return ev::undefined();
}

// ---- flash / beep / progress / notify --------------------------------------

ev::Value flashFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const bool on = (args.empty() || ev::isUndefined(args[0])) ? true : ev::toBool(args[0]);
    // The viewer may refuse apps flashing for attention (attention.flash);
    // turning a flash off always goes through.
    if (on) {
        auto* eng = hostEngine();
        if (eng && eng->settings() && !engine::attentionFlashAllowed(*eng->settings())) return ev::fromBool(false);
    }
    if (auto* child = windowChildHost()) {
        return ev::fromBool(child->window ? child->window->flash(on) : true);
    }
    if (auto* w = windowCurrentPlatform()) {
        return ev::fromBool(w->flash(on));
    }
    return ev::fromBool(true);
}

bool beepFn() {
    if (auto* eng = hostEngine(); eng && eng->settings() && !engine::beepAllowed(*eng->settings())) return false;
    return platform::desktop::beep();
}

int32_t parseProgressState(ev::Value v) {
    if (ev::isString(v)) {
        std::string s = ev::toUtf8(v);
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (s == "normal") return 1;
        if (s == "error") return 2;
        if (s == "indeterminate") return 3;
        if (s == "paused") return 4;
        if (s == "none") return 0;
        ev::throwTypeError("bro.window.setProgress: no state '" + s +
                           "'; there are 'none', 'normal', 'error', 'indeterminate' and 'paused'");
    }
    if (ev::isNumber(v)) {
        const double d = ev::toDouble(v);
        if (!std::isfinite(d)) return 0;
        const int32_t s = static_cast<int32_t>(std::floor(d));
        return std::max(0, std::min(4, s));
    }
    return 0;
}

ev::Value setProgressFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const int32_t s = args.empty() ? 0 : parseProgressState(args[0]);
    int32_t v = 0;
    if (args.size() > 1) {
        const double d = ev::toDouble(args[1]);
        if (std::isfinite(d)) {
            v = std::max(0, std::min(100, static_cast<int32_t>(std::floor(d))));
        }
    }
    auto* w = windowCurrentPlatform();
    return ev::fromBool(
        platform::desktop::setTaskbarProgress(w, static_cast<platform::desktop::ProgressState>(s), v));
}

bool closeNotificationFn(double id) {
    return id > 0 && platform::desktop::closeNotification(static_cast<uint32_t>(id));
}

ev::Value notifyFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.window.notify: title is required");
    }
    ev::Persistent titleP(args[0]);
    ev::Persistent bodyP(args.size() > 1 ? args[1] : ev::undefined());
    ev::Persistent optsP(args.size() > 2 ? args[2] : ev::undefined());

    const std::string title = ev::toUtf8(titleP.get());
    const std::string body = !ev::isUndefined(bodyP.get()) ? ev::toUtf8(bodyP.get()) : std::string();

    platform::desktop::NotificationOptions opts;
    if (!ev::isNull(optsP.get()) && ev::isObject(optsP.get())) {
        ev::Value iconV = ev::getProperty(optsP.get(), "icon");
        if (ev::toBool(iconV)) opts.icon = ev::toUtf8(iconV);
        ev::Value toV = ev::getProperty(optsP.get(), "timeout");
        if (ev::isNumber(toV)) opts.timeoutMs = static_cast<int32_t>(std::floor(ev::toDouble(toV)));
        ev::Value silV = ev::getProperty(optsP.get(), "silent");
        opts.silent = ev::toBool(silV);
        ev::Value repV = ev::getProperty(optsP.get(), "replacesId");
        if (ev::isNumber(repV)) opts.replacesId = static_cast<uint32_t>(ev::toDouble(repV));
        ev::Value payV = ev::getProperty(optsP.get(), "payload");
        if (!ev::isUndefined(payV)) opts.payload = ev::toUtf8(payV);

        ev::Value actV = ev::getProperty(optsP.get(), "actions");
        if (!ev::isNull(actV) && ev::isObject(actV)) {
            ev::Persistent actP(actV);
            ev::Value lenV = ev::getProperty(actP.get(), "length");
            if (ev::isNumber(lenV)) {
                const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
                for (uint32_t i = 0; i < len; ++i) {
                    ev::Value itemV = ev::getElement(actP.get(), i);
                    if (ev::isNull(itemV) || !ev::isObject(itemV)) continue;
                    ev::Persistent itemP(itemV);
                    ev::Value aV = ev::getProperty(itemP.get(), "action");
                    if (ev::isUndefined(aV)) continue;
                    const std::string aId = ev::toUtf8(aV);
                    if (aId.empty()) continue;
                    ev::Value tV = ev::getProperty(itemP.get(), "title");
                    const std::string aTitle = ev::isUndefined(tV) ? aId : ev::toUtf8(tV);
                    opts.actions.push_back({aId, aTitle});
                }
            }
        }
    }

    opts.icon = readableIcon(opts.icon);
    // The viewer's attention.notifications and quiet: none shows (0), or
    // shows without its sound.
    if (auto* eng = hostEngine(); eng && eng->settings()) {
        if (!engine::notificationsAllowed(*eng->settings())) return ev::fromDouble(0);
        if (engine::notificationsSilent(*eng->settings())) opts.silent = true;
    }
    const engine::AppRuntimeInfo& app = engine::currentApp();
    opts.appId = app.id;
    opts.appName = app.manifest.name.empty() ? app.id : app.manifest.name;
    auto* w = windowCurrentPlatform();
    return ev::fromDouble(
        static_cast<double>(platform::desktop::showNotification(w, title, body, opts)));
}

// ---- tray ------------------------------------------------------------------

// One level of the menu, and the items' handlers into `callbacks` by id. An
// item with no id of its own goes by its place ("2", "2.0").
std::vector<platform::desktop::TrayMenuItem> readTrayMenu(
    ev::Value menu, const std::string& place, std::map<std::string, std::unique_ptr<ev::Persistent>>& callbacks) {
    std::vector<platform::desktop::TrayMenuItem> out;
    ev::Persistent menuP(menu);
    ev::Value lenV = ev::getProperty(menuP.get(), "length");
    const uint32_t len = ev::isNumber(lenV) ? static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV))) : 0;
    for (uint32_t i = 0; i < len; ++i) {
        ev::Persistent itemP(ev::getElement(menuP.get(), i));
        platform::desktop::TrayMenuItem item;
        if (!ev::isObject(itemP.get())) {
            if (!ev::isString(itemP.get()) || ev::toUtf8(itemP.get()) != "separator")
                ev::throwTypeError("bro.window.setTray: a menu item is an object, or 'separator'");
            item.separator = true;
            out.push_back(std::move(item));
            continue;
        }
        const std::string at = place + std::to_string(i);
        ev::Value idV = ev::getProperty(itemP.get(), "id");
        item.id = ev::isUndefined(idV) ? at : ev::toUtf8(idV);
        ev::Value labelV = ev::getProperty(itemP.get(), "label");
        if (ev::isUndefined(labelV)) ev::throwTypeError("bro.window.setTray: menu item " + item.id + " needs a label");
        item.label = ev::toUtf8(labelV);
        item.checked = ev::toBool(ev::getProperty(itemP.get(), "checked"));
        ev::Value enabledV = ev::getProperty(itemP.get(), "enabled");
        item.enabled = ev::isUndefined(enabledV) || ev::toBool(enabledV);
        ev::Value clickV = ev::getProperty(itemP.get(), "click");
        if (ev::isFunction(clickV)) callbacks[item.id] = std::make_unique<ev::Persistent>(clickV);
        ev::Value itemsV = ev::getProperty(itemP.get(), "items");
        if (ev::isObject(itemsV)) item.items = readTrayMenu(itemsV, at + ".", callbacks);
        out.push_back(std::move(item));
    }
    return out;
}

void trayClicked(const std::string& id) {
    auto* st = desktopStateIfPresent();
    if (!st) return;
    auto it = st->trayItemCallbacks.find(id);
    if (it == st->trayItemCallbacks.end()) return;
    ev::Persistent cbP(it->second->get());
    ev::ObjectBuilder evObj;
    evObj.set("id", id);
    ev::Persistent arg(evObj.build());
    ev::Value a = arg.get();
    ev::CallResult r = ev::call(cbP.get(), ev::undefined(), std::span<const ev::Value>(&a, 1));
    if (r.thrown) reportBronzeError("bro.window.setTray", r.value);
}

ev::Value setTrayFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || ev::isNull(args[0]) || !ev::isObject(args[0])) {
        ev::throwTypeError("bro.window.setTray: options object required");
    }
    ev::Persistent optsP(args[0]);
    platform::desktop::TrayConfig config;
    ev::Value iconV = ev::getProperty(optsP.get(), "icon");
    if (ev::toBool(iconV)) config.icon = readableAssetPath(ev::toUtf8(iconV));
    ev::Value tipV = ev::getProperty(optsP.get(), "tooltip");
    if (ev::toBool(tipV)) config.tooltip = ev::toUtf8(tipV);
    const engine::AppRuntimeInfo& app = engine::currentApp();
    config.appId = app.id;
    config.appName = app.manifest.name.empty() ? app.id : app.manifest.name;
    if (!app.manifest.icon.empty()) {
        const std::filesystem::path own = std::filesystem::path(app.dir) / app.manifest.icon;
        std::error_code ec;
        if (std::filesystem::is_regular_file(own, ec)) config.appIcon = own.string();
    }

    std::map<std::string, std::unique_ptr<ev::Persistent>> callbacks;
    ev::Value menuV = ev::getProperty(optsP.get(), "menu");
    if (ev::isObject(menuV)) config.menu = readTrayMenu(menuV, "", callbacks);
    ev::Value clickV = ev::getProperty(optsP.get(), "click");
    config.clickable = ev::isFunction(clickV);
    if (config.clickable) callbacks[""] = std::make_unique<ev::Persistent>(clickV);

    if (!platform::desktop::setTray(config, trayClicked)) return ev::fromBool(false);
    desktopState().trayItemCallbacks = std::move(callbacks);
    static bool hooked = false;
    if (auto* eng = hostEngine(); eng && !hooked) {
        hooked = true;
        // An icon left behind stays in the tray after the app has gone.
        eng->addShutdownHook([] {
            platform::desktop::removeTray();
            hooked = false;
        });
    }
    return ev::fromBool(true);
}

bool removeTrayFn() {
    if (auto* st = desktopStateIfPresent()) st->trayItemCallbacks.clear();
    return platform::desktop::removeTray();
}

bool hasTrayFn() { return platform::desktop::hasTray(); }
bool isTrayAvailableFn() { return platform::desktop::isTrayAvailable(); }

// ---- captureScreen ---------------------------------------------------------

ev::Value captureScreenFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    ev::Value arg0 = args.empty() ? ev::undefined() : args[0];
    if (!ev::isNull(arg0) && ev::isObject(arg0)) {
        ev::Value fn = captureDesktopSlot().get();
        if (!ev::isFunction(fn)) {
            return rejectWithError("bro.window.captureScreen: desktop capture is not available in this realm",
                                   "ENOTSUP");
        }
        ev::Persistent fnP(fn);
        ev::Persistent optsP(arg0);
        ev::Value callArg = optsP.get();
        ev::CallResult r = ev::call(fnP.get(), ev::undefined(), std::span<const ev::Value>(&callArg, 1));
        if (r.thrown) ev::throwValue(r.value);
        return r.value;
    }

    const std::string path =
        (ev::isUndefined(arg0) || ev::isNull(arg0)) ? std::string() : ev::toUtf8(arg0);
    auto* eng = hostEngine();
    if (!eng) return ev::null();
    if (!path.empty()) requirePathAccess(path, true);
    const std::string target = !path.empty() ? path : engine::Engine::defaultScreenCapturePath();
    std::string why;
    if (!eng->captureScreen(target, &why)) {
        LOG_WARN("bro.window.captureScreen('%s') failed: %s", target.c_str(), why.c_str());
        return ev::null();
    }
    return ev::fromUtf8(target);
}

// ---- global hotkeys --------------------------------------------------------

ev::Value registerGlobalHotkeyFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || !ev::isString(args[0])) {
        ev::throwTypeError("bro.window.registerGlobalHotkey: accelerator string required");
    }
    const std::string accel = ev::toUtf8(args[0]);
    if (accel.empty()) {
        ev::throwTypeError("bro.window.registerGlobalHotkey: accelerator string required");
    }
    if (args.size() < 2 || !ev::isFunction(args[1])) {
        ev::throwTypeError("bro.window.registerGlobalHotkey: callback function required");
    }
    ev::Persistent cbP(args[1]);
    bool grab = false;
    if (args.size() > 2 && !ev::isNull(args[2]) && ev::isObject(args[2])) {
        ev::Value gV = ev::getProperty(args[2], "grab");
        grab = ev::toBool(gV);
    }

#if !defined(_WIN32) && !defined(__APPLE__)
    // A Wayland client gets no key another window has.
    if (auto* eng = hostEngine(); eng && eng->displayMode() == engine::DisplayMode::Windowed) return ev::fromDouble(0);
#endif

    platform::desktop::HotkeyOptions opts;
    opts.grab = grab;
    const uint32_t id = platform::desktop::registerGlobalHotkey(
        windowCurrentPlatform(), accel, [accel](uint32_t hid) {
            auto* st = desktopStateIfPresent();
            if (!st) return;
            auto it = st->hotkeyCallbacks.find(hid);
            if (it == st->hotkeyCallbacks.end() || !it->second || !ev::isFunction(it->second->get())) return;
            ev::Persistent cbLocal(it->second->get());
            ev::ObjectBuilder evObj;
            evObj.set("id", static_cast<double>(hid));
            evObj.set("accelerator", accel);
            ev::Persistent arg(evObj.build());
            ev::Value a = arg.get();
            ev::CallResult r = ev::call(cbLocal.get(), ev::undefined(), std::span<const ev::Value>(&a, 1));
            if (r.thrown) reportBronzeError("bro.window.registerGlobalHotkey", r.value);
        }, opts);
    if (id > 0) {
        desktopState().hotkeyCallbacks[id] = std::make_unique<ev::Persistent>(cbP.get());
    }
    return ev::fromDouble(static_cast<double>(id));
}

bool unregisterGlobalHotkeyFn(double idVal) {
    const uint32_t id = static_cast<uint32_t>(idVal);
    if (auto* st = desktopStateIfPresent()) {
        st->hotkeyCallbacks.erase(id);
    }
    return platform::desktop::unregisterGlobalHotkey(id);
}

void unregisterAllGlobalHotkeysFn() {
    if (auto* st = desktopStateIfPresent()) st->hotkeyCallbacks.clear();
    platform::desktop::unregisterAllGlobalHotkeys();
}

// ---- single instance -------------------------------------------------------

ev::Value requestSingleInstanceFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || ev::isNull(args[0]) || !ev::isObject(args[0])) {
        ev::throwTypeError("bro.window.requestSingleInstance: options object required");
    }
    ev::Persistent optsP(args[0]);
    ev::Value nameV = ev::getProperty(optsP.get(), "name");
    const std::string name = ev::toBool(nameV) ? ev::toUtf8(nameV) : "default";

    ev::Value onInstV = ev::getProperty(optsP.get(), "onInstance");
    auto& st = desktopState();
    if (!st.singleInstanceCallback) st.singleInstanceCallback = std::make_unique<ev::Persistent>();
    st.singleInstanceCallback->set(ev::isFunction(onInstV) ? onInstV : ev::null());

    std::string argsJson = "[";
    ev::Value argsV = ev::getProperty(optsP.get(), "args");
    if (!ev::isNull(argsV) && ev::isObject(argsV)) {
        ev::Persistent arrP(argsV);
        ev::Value lenV = ev::getProperty(arrP.get(), "length");
        if (ev::isNumber(lenV)) {
            const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
            for (uint32_t i = 0; i < len; ++i) {
                if (i) argsJson += ',';
                argsJson += jsonEscapeString(ev::toUtf8(ev::getElement(arrP.get(), i)));
            }
        }
    }
    argsJson += ']';

    if (engine::currentApp().singleInstance) return ev::fromBool(true);
    std::vector<std::string> currentArgs{argsJson};
    const bool ok = platform::desktop::requestSingleInstance(
        name.empty() ? "bro_app" : name, currentArgs,
        [](const std::vector<std::string>& handed) {
            dispatchWindowSingleInstance(handed.empty() ? std::string("[]") : handed[0]);
        });
    return ev::fromBool(ok);
}

void shutdownSingleInstanceFn() {
    if (auto* st = desktopStateIfPresent(); st && st->singleInstanceCallback) {
        st->singleInstanceCallback->set(ev::null());
    }
    platform::desktop::shutdownSingleInstance();
}

// ---- headless test hooks (__host.window) -----------------------------------

void simulateFocusFn(bool gained) {
    if (auto* eng = hostEngine()) {
        eng->setWindowFocused(gained);   // as the window system's focus event
    } else {
        dispatchWindowFocus(gained);
    }
}

void resetBeepCountFn() { platform::desktop::resetHeadlessBeepCount(); }
int32_t getBeepCountFn() { return static_cast<int32_t>(platform::desktop::getHeadlessBeepCount()); }
int32_t getProgressStateFn() { return static_cast<int32_t>(platform::desktop::getHeadlessProgressState()); }
int32_t getProgressValueFn() { return platform::desktop::getHeadlessProgressValue(); }
void clearNotificationsFn() { platform::desktop::clearRecordedNotifications(); }
int32_t getNotificationCountFn() { return static_cast<int32_t>(platform::desktop::getRecordedNotifications().size()); }

std::string getLastNotificationTitleFn() {
    auto list = platform::desktop::getRecordedNotifications();
    return list.empty() ? std::string() : list.back().title;
}

std::string getLastNotificationBodyFn() {
    auto list = platform::desktop::getRecordedNotifications();
    return list.empty() ? std::string() : list.back().body;
}

void simulateTrayClickFn(std::string_view itemId) {
    platform::desktop::simulateTrayClick(std::string(itemId));
    platform::desktop::pumpTrayEvents();
}

bool simulateGlobalHotkeyFn(std::string_view accelerator) {
    return platform::desktop::simulateGlobalHotkey(std::string(accelerator));
}

bool simulateSingleInstanceFn(std::string_view /*name*/, std::string_view argsJson) {
    return dispatchWindowSingleInstance(argsJson.empty() ? std::string("[]") : std::string(argsJson));
}

int32_t simulateHotkeyKeyFn(std::string_view key, std::string_view mods,
                            int32_t code, bool down, bool repeat) {
    auto k = platform::desktop::hotkeyKeyFromNames(std::string(key), std::string(mods),
                                                   static_cast<uint32_t>(code), down, repeat);
    auto r = platform::desktop::routeHotkeyKey(k);
    return (r.consumed ? 1 : 0) | (r.fired ? 2 : 0) | (r.grabbed ? 4 : 0);
}

int32_t simulateShellHookKeyFn(std::string_view key, std::string_view mods,
                               int32_t code, bool down, bool repeat, bool shellForeground) {
    namespace pd = platform::desktop;
    auto k = pd::hotkeyKeyFromNames(std::string(key), std::string(mods),
                                    static_cast<uint32_t>(code), down, repeat);
    auto r = pd::routeHotkeyKey(k);
    auto& st = desktopState();
    auto a = pd::shellHookAction(k, r, shellForeground, st.simulatedHookMasked);
    if (a.mask) st.simulatedHookMasked = true;
    if (!(k.mods & (pd::hotkey_mod::Alt | pd::hotkey_mod::Meta))) st.simulatedHookMasked = false;
    return (r.consumed ? 1 : 0) | (r.fired ? 2 : 0) | (r.grabbed ? 4 : 0) | (a.suppress ? 8 : 0) |
           (a.mask ? 16 : 0) | (a.replayRelease ? 32 : 0) | (a.forward ? 64 : 0);
}

void resetHotkeyKeysFn() {
    platform::desktop::resetHotkeyKeyState();
    if (auto* st = desktopStateIfPresent()) st->simulatedHookMasked = false;
}

}  // namespace

void dispatchWindowFocus(bool gained) {
    auto* st = desktopStateIfPresent();
    if (!st) return;
    const char* type = gained ? "focus" : "blur";
    ev::ObjectBuilder evObj(makeHostEvent("FocusEvent", type, ev::undefined()));
    evObj.set("target", st->broWinObj ? st->broWinObj->get() : ev::undefined());
    ev::Persistent evP(evObj.build());

    ev::Persistent* handler = gained ? st->onFocusHandler.get() : st->onBlurHandler.get();
    if (handler && ev::isFunction(handler->get())) {
        ev::Persistent cb(handler->get());
        ev::Value a = evP.get();
        ev::CallResult r = ev::call(cb.get(), ev::undefined(), std::span<const ev::Value>(&a, 1));
        if (r.thrown) reportBronzeError("bro.window.focus", r.value);
    }

    const auto& list = gained ? st->focusListeners : st->blurListeners;
    std::vector<std::unique_ptr<ev::Persistent>> snap;
    snap.reserve(list.size());
    for (const auto& p : list) {
        if (p && ev::isFunction(p->get())) snap.push_back(std::make_unique<ev::Persistent>(p->get()));
    }
    for (const auto& cb : snap) {
        ev::Value a = evP.get();
        ev::CallResult r = ev::call(cb->get(), ev::undefined(), std::span<const ev::Value>(&a, 1));
        if (r.thrown) reportBronzeError("bro.window.focus", r.value);
    }
}

bool dispatchWindowSingleInstance(const std::string& argsJson) {
    auto* st = desktopStateIfPresent();
    if (!st || !st->singleInstanceCallback || !ev::isFunction(st->singleInstanceCallback->get())) {
        return false;
    }
    ev::Persistent cbP(st->singleInstanceCallback->get());
    ev::CallResult parsed = ev::parseJson(argsJson.empty() ? std::string("[]") : argsJson);
    ev::Persistent argsP(!parsed.thrown ? parsed.value : ev::makeArray());
    ev::Value a = argsP.get();
    ev::CallResult r = ev::call(cbP.get(), ev::undefined(), std::span<const ev::Value>(&a, 1));
    if (r.thrown) reportBronzeError("bro.window.singleInstance", r.value);
    return true;
}

void installWindowDesktopApi(ev::Value winObj) {
    ev::Persistent winP(winObj);

    auto& st = desktopState();
    if (!st.broWinObj) st.broWinObj = std::make_unique<ev::Persistent>();
    st.broWinObj->set(winP.get());

    // Capture _captureDesktop installed by installBroWindowScreenCapture and hide the private hook.
    ev::Value capFn = ev::getProperty(winP.get(), "_captureDesktop");
    if (!ev::isUndefined(capFn)) {
        captureDesktopSlot().set(capFn);
        ev::deleteProperty(winP.get(), "_captureDesktop");
    }

    ev::bindNamespace(winP.get(), "bro.window")
        .prop<&onFocusGet, &onFocusSet>("onfocus")
        .prop<&onBlurGet, &onBlurSet>("onblur")
        .rawFn("addEventListener", 2, &winAddEventListenerFn)
        .rawFn("removeEventListener", 2, &winRemoveEventListenerFn)
        .rawFn("flash", 1, &flashFn)
        .rawFn("requestAttention", 1, &flashFn)
        .fn<&beepFn>("beep")
        .rawFn("setProgress", 2, &setProgressFn)
        .rawFn("notify", 3, &notifyFn)
        .fn<&closeNotificationFn>("closeNotification")
        .rawFn("setTray", 1, &setTrayFn)
        .fn<&removeTrayFn>("removeTray")
        .fn<&hasTrayFn>("hasTray")
        .fn<&isTrayAvailableFn>("isTrayAvailable")
        .rawFn("captureScreen", 1, &captureScreenFn)
        .rawFn("registerGlobalHotkey", 3, &registerGlobalHotkeyFn)
        .fn<&unregisterGlobalHotkeyFn>("unregisterGlobalHotkey")
        .fn<&unregisterAllGlobalHotkeysFn>("unregisterAllGlobalHotkeys")
        .rawFn("requestSingleInstance", 1, &requestSingleInstanceFn)
        .fn<&shutdownSingleInstanceFn>("shutdownSingleInstance");
}

// Headless's `__host.window` (host_headless_test_hooks.cpp): what the tests
// under tests/window drive and read in place of a real desktop.
void installWindowTestHooks(ev::Value hostWindowObj) {
    ev::bindNamespace(hostWindowObj, "__host.window")
        .fn<&simulateFocusFn>("simulateFocus")
        .fn<&resetBeepCountFn>("resetBeepCount")
        .fn<&getBeepCountFn>("getBeepCount")
        .fn<&getProgressStateFn>("getProgressState")
        .fn<&getProgressValueFn>("getProgressValue")
        .fn<&clearNotificationsFn>("clearNotifications")
        .fn<&getNotificationCountFn>("getNotificationCount")
        .fn<&getLastNotificationTitleFn>("getLastNotificationTitle")
        .fn<&getLastNotificationBodyFn>("getLastNotificationBody")
        .fn<&simulateTrayClickFn>("simulateTrayClick")
        .fn<&simulateGlobalHotkeyFn>("simulateGlobalHotkey")
        .fn<&simulateSingleInstanceFn>("simulateSingleInstance")
        .fn<&simulateHotkeyKeyFn>("simulateHotkeyKey")
        .fn<&simulateShellHookKeyFn>("simulateShellHookKey")
        .fn<&resetHotkeyKeysFn>("resetHotkeyKeys");
}

}  // namespace bro::bronze_host
