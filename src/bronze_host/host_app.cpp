// bro.app: the running app's identity, launch context and per-app directories
// (docs/app-api.js, docs/apps.md), over engine/app_runtime.h.
//
//   bro.app.id / name / version / description / icon / dir / exePath
//   bro.app.argv / cwd                      what this launch was given
//   bro.app.configDir / dataDir / cacheDir  created on first read
//   bro.app.logFile                         where stdout/stderr go ("" for none)
//   bro.app.singleInstance                  this process owns the instance channel
//   bro.app.manifest                        the declared desktop keys
//   bro.app.permissions                     { declared, granted, denied, undecided }
//   bro.app.requestPermission(name)         ask for a declared capability now
//   bro.app.spawn(args, {newInstance})      start another process of this app
//   bro.app.open(id, args, {newInstance})   start another app, found by id
//   bro.app.find(id)                        where open(id) would find it
//   bro.app.schedule(id, when, {args,wake}) the OS starts the app then (engine/app_schedule.h)
//   bro.app.unschedule(id) / scheduled() / scheduledLaunch
//   bro.app.releaseInstance / claimInstance / revealPath   host_app_instance.cpp
//   bro.app.update                          host_app_update.cpp
//   instance events                         oninstance, addEventListener / removeEventListener
//
// Everything here is the same for a page compiled at boot and one run from
// its ahead-of-time module.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_context.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_event_classes.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_window.h"
#include "engine/app_manifest.h"
#include "engine/app_runtime.h"
#include "engine/app_schedule.h"
#include "engine/app_update.h"

#include <deque>
#include <memory>
#include "engine/capabilities.h"
#include "engine/config_loader.h"
#include "engine/engine.h"
#include "platform/desktop_notifications.h"
#include "platform/window.h"  // platform::Window::raise()
#include "engine/app_exe.h"
#include "util/log.h"
#include "util/process_spawn.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace bro::bronze_host {

namespace {

namespace fs = std::filesystem;

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string native(const std::string& p) {
    if (p.empty()) return p;
    std::u8string u = u8path(p).make_preferred().u8string();
    return std::string(u.begin(), u.end());
}

std::string ensureDir(const std::string& dir) {
    if (dir.empty()) return dir;
    std::error_code ec;
    fs::create_directories(u8path(dir), ec);
    if (ec) LOG_WARN("bro.app: cannot create %s: %s", dir.c_str(), ec.message().c_str());
    return native(dir);
}

std::string exePath() {
#ifdef _WIN32
    std::wstring buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
    buf.resize(n);
    int len = WideCharToMultiByte(CP_UTF8, 0, buf.data(), int(buf.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf.data(), int(buf.size()), out.data(), len, nullptr, nullptr);
    return out;
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
    std::error_code ec;
    fs::path p = fs::canonical(buf, ec);
    return ec ? std::string(buf) : p.string();
#else
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : p.string();
#endif
}

Value strings(const std::vector<std::string>& items) {
    return hostArrayOf(items.size(), [&items](size_t i) -> Value { return ev::fromUtf8(items[i]); });
}

std::vector<std::string> readStrings(Value v) {
    std::vector<std::string> out;
    if (!ev::isObject(v)) return out;
    ev::Persistent root(v);
    Value lenV = ev::getProperty(root.get(), "length");
    if (ev::isUndefined(lenV) || ev::isObject(lenV)) return out;
    double n = ev::toDouble(lenV);
    if (!(n > 0) || n > 65536) return out;
    for (uint32_t i = 0; i < uint32_t(n); ++i) {
        Value e = ev::getElement(root.get(), i);
        out.push_back(ev::isUndefined(e) || ev::isNull(e) ? std::string() : ev::toUtf8(e));
    }
    return out;
}

std::string jsonString(const std::string& s) {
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
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    out += b;
                } else {
                    out += char(c);
                }
        }
    }
    return out + "\"";
}

// ---- spawn -------------------------------------------------------------------

using util::spawnDetached;

// ---- open: another app by id ---------------------------------------------------

std::string u8str(const fs::path& p) {
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The folder app `id` beside this one: a directory of the project this app
// belongs to (BRO_PROJECT_ROOT, else the nearest project above the app, else
// the folder holding the app) whose bro.json declares that id, or which is
// named for it.
std::string findSiblingApp(const std::string& id, const engine::AppRuntimeInfo& self) {
    std::string root;
    if (const char* env = std::getenv("BRO_PROJECT_ROOT"); env && *env) root = env;
    if (root.empty() && !self.dir.empty()) root = engine::findAncestorProjectRoot(self.dir);
    if (root.empty() && !self.dir.empty()) root = u8str(u8path(self.dir).parent_path());
    if (root.empty()) return {};
    std::error_code ec;
    fs::directory_iterator it(u8path(root), fs::directory_options::skip_permission_denied, ec);
    if (ec) return {};
    std::string byName;
    for (const fs::directory_entry& e : it) {
        if (!e.is_directory(ec)) continue;
        const fs::path dir = e.path();
        const fs::path manifest = dir / "bro.json";
        if (fs::is_regular_file(manifest, ec)) {
            engine::AppDescriptor d;
            if (engine::parseAppManifest(u8str(manifest), d) && engine::appIdFor(d, u8str(dir)) == id)
                return u8str(dir);
        } else if (byName.empty() && u8str(dir.filename()) == id && fs::is_regular_file(dir / "index.html", ec)) {
            byName = u8str(dir);
        }
    }
    return byName;
}

struct AppTarget {
    std::string dir;
    std::string from;  // "installed" | "project" | "self"
};

// A sibling in this app's project, else where `bro <id>` finds the app (the
// install roots, docs/apps.md). The project's copy first: it is the one built
// and changed with this app, where an installed copy of the same id may be
// any older version. An installed app's project is its install root, so it
// finds the other installed apps as siblings.
AppTarget resolveAppId(const std::string& id) {
    const engine::AppRuntimeInfo& self = compartmentApp();
    if (!engine::isValidAppId(id)) return {};
    if (std::string dir = findSiblingApp(id, self); !dir.empty()) return {native(dir), "project"};
    if (std::string dir = engine::findInstalledApp(id); !dir.empty()) return {native(dir), "installed"};
    if (id == self.id && !self.dir.empty()) return {native(self.dir), "self"};
    return {};
}

// The stock bro beside the engine: bro-headless, an app's own executable and
// a host that embeds the engine open apps with the `bro` they ship with,
// which is what runs a folder app on its own. Beside the engine library
// rather than this executable: an app's executable lives with the app.
std::string stockBro() {
    const std::string self = exePath();
    if (self.empty()) return self;
    fs::path p = u8path(self);
    std::string stem = u8str(p.stem());
    if (stem == "bro") return self;
    const std::string bro = engine::stockBroPath();
    std::error_code ec;
    return fs::is_regular_file(u8path(bro), ec) ? native(bro) : self;
}

// How to start installed app `dir` (id `id`): its own executable when it has
// one built against this engine, else the stock bro with the folder.
std::vector<std::string> launchCommand(const std::string& id, const std::string& dir, bool newInstance,
                                       const std::vector<std::string>& extra) {
    std::vector<std::string> cmd;
    if (std::string exe = engine::currentAppExecutable(id, dir); !exe.empty()) {
        cmd.push_back(native(exe));
        if (newInstance) cmd.push_back("--new-instance");
    } else {
        cmd.push_back(stockBro());
        if (newInstance) cmd.push_back("--new-instance");
        cmd.push_back(dir);
    }
    cmd.insert(cmd.end(), extra.begin(), extra.end());
    return cmd;
}

struct AppOpen {
    std::string id;
    std::string dir;
    std::string from;
    std::vector<std::string> command;
    std::string cwd;
    bool spawned = false;
};
std::vector<AppOpen>& appOpens() {
    static std::vector<AppOpen> opens;
    return opens;
}

Value appOpenValue(const AppOpen& o) {
    ObjectBuilder b;
    b.set("id", ev::fromUtf8(o.id));
    b.set("dir", ev::fromUtf8(o.dir));
    b.set("from", ev::fromUtf8(o.from));
    {
        ev::Persistent cmd(strings(o.command));
        b.set("command", cmd.get());
    }
    {
        // The app's own arguments: what it reads as bro.app.argv.
        std::vector<std::string> args;
        size_t first = 2;
        if (o.command.size() > 1 && o.command[1] == "--new-instance") first = 3;
        if (o.command.size() > first) args.assign(o.command.begin() + first, o.command.end());
        ev::Persistent a(strings(args));
        b.set("args", a.get());
    }
    b.set("cwd", ev::fromUtf8(o.cwd));
    b.set("spawned", ev::fromBool(o.spawned));
    return b.get();
}

Value scheduledValue(const engine::ScheduledLaunch& s) {
    ObjectBuilder b;
    b.set("id", ev::fromUtf8(s.id));
    b.set("when", ev::fromDouble(static_cast<double>(s.whenMs)));
    {
        ev::Persistent v(strings(s.args));
        b.set("args", v.get());
    }
    b.set("wake", ev::fromBool(s.wake));
    {
        ev::Persistent v(strings(s.command));
        b.set("command", v.get());
    }
    b.set("backend", ev::fromUtf8(engine::scheduleBackend()));
    return b.get();
}

Value makeErrorValue(const std::string& message) {
    ev::Persistent text(ev::fromUtf8(message));
    auto ctor = ev::globalValue("Error");
    if (ctor.found && ev::isFunction(ctor.value)) {
        ev::Persistent c(ctor.value);
        const Value arg = text.get();
        auto r = ev::construct(c.get(), std::span<const Value>(&arg, 1));
        if (!r.thrown) return r.value;
    }
    return text.get();
}

struct HeldInstance {
    std::vector<std::string> argv;
    std::string cwd;
};

struct HostAppState {
    std::unique_ptr<ev::Persistent> appObject;
    std::unique_ptr<ev::Persistent> onInstanceHandler;
    std::vector<std::unique_ptr<ev::Persistent>> instanceListeners;
    std::deque<HeldInstance> heldInstances;
};

HostAppState& appState() {
    return hostContext().slot<HostAppState>(HostSlot::App);
}

HostAppState* appStateIfPresent() {
    return hostContext().slotIfPresent<HostAppState>(HostSlot::App);
}

bool instanceListening() {
    HostAppState* st = appStateIfPresent();
    if (!st) return false;
    return (st->onInstanceHandler && ev::isFunction(st->onInstanceHandler->get())) ||
           !st->instanceListeners.empty();
}

void deliverInstanceEvent(const HeldInstance& h) {
    HostAppState& st = appState();
    ev::ObjectBuilder evObj(makeHostEvent("Event", "instance", ev::undefined()));
    evObj.set("target", st.appObject ? st.appObject->get() : ev::undefined());
    ev::Persistent argvP(strings(h.argv));
    evObj.set("argv", argvP.get());
    evObj.set("cwd", h.cwd);
    ev::Persistent evP(evObj.build());

    if (st.onInstanceHandler && ev::isFunction(st.onInstanceHandler->get())) {
        ev::Persistent cb(st.onInstanceHandler->get());
        Value arg = evP.get();
        ev::CallResult r = ev::call(cb.get(), ev::undefined(), std::span<const Value>(&arg, 1));
        if (r.thrown) reportBronzeError("bro.app.oninstance", r.value);
    }

    std::vector<std::unique_ptr<ev::Persistent>> snap;
    snap.reserve(st.instanceListeners.size());
    for (const auto& p : st.instanceListeners) {
        if (p && ev::isFunction(p->get())) {
            snap.push_back(std::make_unique<ev::Persistent>(p->get()));
        }
    }
    for (const auto& cb : snap) {
        Value arg = evP.get();
        ev::CallResult r = ev::call(cb->get(), ev::undefined(), std::span<const Value>(&arg, 1));
        if (r.thrown) reportBronzeError("bro.app.oninstance", r.value);
    }
}

void flushHeldInstances() {
    HostAppState* st = appStateIfPresent();
    if (!st || st->heldInstances.empty() || !instanceListening()) return;
    auto qm = ev::globalValue("queueMicrotask");
    if (!qm.found || !ev::isFunction(qm.value)) {
        while (!st->heldInstances.empty() && instanceListening()) {
            HeldInstance next = std::move(st->heldInstances.front());
            st->heldInstances.pop_front();
            deliverInstanceEvent(next);
        }
        return;
    }
    ev::Persistent qmP(qm.value);
    ev::Persistent flushFn(ev::makeFunction([](Value, std::span<const Value>) -> Value {
        HostAppState* s = appStateIfPresent();
        while (s && !s->heldInstances.empty() && instanceListening()) {
            HeldInstance next = std::move(s->heldInstances.front());
            s->heldInstances.pop_front();
            deliverInstanceEvent(next);
        }
        return ev::undefined();
    }, 0, "flushInstanceEvents"));
    Value arg = flushFn.get();
    ev::call(qmP.get(), ev::undefined(), std::span<const Value>(&arg, 1));
}

void onInstance(const std::vector<std::string>& argv, const std::string& cwd) {
    HeldInstance h{argv, cwd};
    if (instanceListening()) {
        deliverInstanceEvent(h);
    } else {
        appState().heldInstances.push_back(std::move(h));
    }
    // The older bro.window.requestSingleInstance({onInstance}) hears it too.
    std::string json = "[";
    for (size_t i = 0; i < argv.size(); ++i) json += (i ? "," : "") + jsonString(argv[i]);
    json += "]";
    dispatchWindowSingleInstance(json);
    // A launch that handed off asked to see the app: bring it forward.
    if (auto* eng = hostEngine()) {
        if (auto* w = eng->window()) w->raise();
    }
}

// A click on another app's notification (platform/desktop_notifications.h):
// that app started as a click that ended its run starts it, `bro
// --notification <args> <dir>`, with bro.app.open's launcher, so a running
// single-instance app is handed the click. Headless records it (openedApps(),
// from 'notification') and starts nothing.
bool launchForNotification(const std::string& appDir, const std::string& args) {
    AppOpen rec;
    rec.dir = appDir;
    rec.from = "notification";
    rec.command = {stockBro(), "--notification", args, appDir};
    rec.cwd = engine::currentWorkingDirectory();
    auto* eng = hostEngine();
    if (!(eng && eng->displayMode() == engine::DisplayMode::Headless)) {
        std::string err;
        if (!spawnDetached(rec.command, rec.cwd, err)) {
            LOG_WARN("notification click for %s: %s", appDir.c_str(), err.c_str());
            return false;
        }
        rec.spawned = true;
    }
    appOpens().push_back(rec);
    return true;
}

}  // namespace

std::vector<std::string> appStartCommand(const engine::AppRuntimeInfo& app, const std::vector<std::string>& flags) {
    std::vector<std::string> cmd;
    if (std::string launcher = engine::appLauncherPath(); !launcher.empty()) {
        cmd = {native(launcher)};
    } else {
        cmd = launchCommand(app.id, native(app.dir), false, {});
        // A bundled app (scripts/bundle-app.sh): its executable is bro under
        // the app's name, and knows its folder.
        if (cmd[0] == exePath() && u8path(cmd[0]).stem() != "bro") cmd.resize(1);
    }
    cmd.insert(cmd.begin() + 1, flags.begin(), flags.end());
    return cmd;
}

Value makeBroAppValue() {
    platform::desktop::setNotificationLaunchHandler(launchForNotification);
    const engine::AppRuntimeInfo& app = compartmentApp();
    const engine::AppDescriptor& m = app.manifest;
    ObjectBuilder o;
    o.set("id", ev::fromUtf8(app.id));
    o.set("name", ev::fromUtf8(m.name.empty() ? app.id : m.name));
    o.set("version", ev::fromUtf8(m.version));
    o.set("description", ev::fromUtf8(m.description));
    {
        std::string icon;
        if (!m.icon.empty() && !app.dir.empty()) {
            std::error_code ec;
            fs::path p = u8path(app.dir) / u8path(m.icon);
            if (fs::exists(p, ec)) {
                std::u8string u = p.lexically_normal().make_preferred().u8string();
                icon.assign(u.begin(), u.end());
            }
        }
        o.set("icon", ev::fromUtf8(icon));
    }
    o.set("dir", ev::fromUtf8(native(app.dir)));
    o.set("exePath", ev::fromUtf8(exePath()));
    o.set("executable", ev::fromUtf8(app.executable.empty() ? std::string() : native(app.executable)));
    {
        ev::Persistent argv(strings(app.argv));
        o.set("argv", argv.get());
    }
    o.set("cwd", ev::fromUtf8(native(app.cwd)));
    o.accessor("configDir", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(ensureDir(compartmentApp().dirs.config));
    }, nullptr);
    o.accessor("dataDir", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(ensureDir(compartmentApp().dirs.data));
    }, nullptr);
    o.accessor("sharedDir", [](Value, std::span<const Value>) -> Value {
        const auto& dirs = compartmentApp().dirs;
        return ev::fromUtf8(ensureDir(dirs.shared.empty() ? dirs.data : dirs.shared));
    }, nullptr);
    o.accessor("cacheDir", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(ensureDir(compartmentApp().dirs.cache));
    }, nullptr);
    o.accessor("logFile", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(native(compartmentApp().logFile));
    }, nullptr);
    o.accessor("singleInstance", [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(compartmentApp().singleInstance);
    }, nullptr);
    // How long this launch took, in ms from just before main(): the page
    // loaded (its scripts ran) and its first frame shown (-1 until then;
    // headless counts its first layout after load). The log's "first frame".
    o.accessor("startup", [](Value, std::span<const Value>) -> Value {
        ObjectBuilder s;
        s.set("loadedMs", ev::fromDouble(engine::documentLoadedMs()));
        s.set("firstFrameMs", ev::fromDouble(engine::firstFrameMs()));
        // How the graphics came up: the window, the GPU, and both (headless
        // does the two at once), with when they began and when the GPU was up.
        const engine::GraphicsStartup g = engine::graphicsStartup();
        ObjectBuilder gfx;
        gfx.set("windowMs", ev::fromDouble(g.windowMs));
        gfx.set("gpuMs", ev::fromDouble(g.gpuMs));
        gfx.set("totalMs", ev::fromDouble(g.totalMs));
        gfx.set("startAtMs", ev::fromDouble(g.startAtMs));
        gfx.set("readyAtMs", ev::fromDouble(g.readyAtMs));
        s.set("graphics", gfx.get());
        // How the page's first script came up beside the GPU: the host
        // globals installed and the script compiled while the device came
        // up, and how much of that work the device hid (overlapMs: the part
        // of it done before readyAtMs).
        const engine::PageStartup p = engine::pageStartup();
        ObjectBuilder page;
        page.set("globalsAtMs", ev::fromDouble(p.globalsAtMs));
        page.set("globalsMs", ev::fromDouble(p.globalsMs));
        page.set("compileStartMs", ev::fromDouble(p.compileStartMs));
        page.set("compileEndMs", ev::fromDouble(p.compileEndMs));
        page.set("compileMs", ev::fromDouble(p.compileStartMs >= 0.0 && p.compileEndMs >= 0.0
                                                   ? p.compileEndMs - p.compileStartMs
                                                   : -1.0));
        page.set("waitMs", ev::fromDouble(p.waitMs));
        page.set("codeCache", ev::fromUtf8(p.codeCache));
        double overlap = -1.0;
        if (g.readyAtMs >= 0.0 && (p.globalsAtMs >= 0.0 || p.compileStartMs >= 0.0)) {
            // The globals, then the compile, back to back on the page side.
            const double from = std::max(p.globalsAtMs >= 0.0 ? p.globalsAtMs : p.compileStartMs, g.startAtMs);
            const double to = std::min(p.compileEndMs >= 0.0 ? p.compileEndMs
                                                            : p.globalsAtMs + p.globalsMs,
                                       g.readyAtMs);
            overlap = std::max(0.0, to - from);
        }
        page.set("overlapMs", ev::fromDouble(overlap));
        s.set("page", page.get());
        return s.get();
    }, nullptr);

    {
        ObjectBuilder man;
        man.set("singleInstance", ev::fromBool(m.singleInstance));
        man.set("display", ev::fromBool(m.display));
        {
            ev::Persistent v(strings(m.categories));
            man.set("categories", v.get());
        }
        {
            ev::Persistent v(strings(m.keywords));
            man.set("keywords", v.get());
        }
        {
            ev::Persistent v(hostArrayOf(m.fileTypes.size(), [&m](size_t i) -> Value {
                ObjectBuilder t;
                t.set("name", ev::fromUtf8(m.fileTypes[i].name));
                { ev::Persistent x(strings(m.fileTypes[i].mimeTypes)); t.set("mimeTypes", x.get()); }
                { ev::Persistent x(strings(m.fileTypes[i].extensions)); t.set("extensions", x.get()); }
                return t.get();
            }));
            man.set("fileTypes", v.get());
        }
        {
            ev::Persistent v(hostArrayOf(m.actions.size(), [&m](size_t i) -> Value {
                ObjectBuilder a;
                a.set("id", ev::fromUtf8(m.actions[i].id));
                a.set("name", ev::fromUtf8(m.actions[i].name));
                { ev::Persistent x(strings(m.actions[i].args)); a.set("args", x.get()); }
                a.set("icon", ev::fromUtf8(m.actions[i].icon));
                return a.get();
            }));
            man.set("actions", v.get());
        }
        o.set("manifest", man.get());
    }

    // permissions -> { declared, granted, denied, undecided }: read afresh,
    // since an answer to a prompt changes it while the app runs
    // (engine/app_permissions.h).
    o.accessor("permissions", [](Value, std::span<const Value>) -> Value {
        const engine::PermissionsReport r = engine::appPermissions().report();
        ObjectBuilder perms;
        { ev::Persistent v(strings(r.declared)); perms.set("declared", v.get()); }
        { ev::Persistent v(strings(r.granted)); perms.set("granted", v.get()); }
        { ev::Persistent v(strings(r.denied)); perms.set("denied", v.get()); }
        { ev::Persistent v(strings(r.undecided)); perms.set("undecided", v.get()); }
        return perms.get();
    }, nullptr);

    // requestPermission(name) -> Promise<boolean>: ask for a declared
    // capability now, rather than at its first use. Asked on the main thread
    // with bro's own dialog; an undeclared or shell capability answers false
    // without asking, as one already decided answers its decision.
    o.def("requestPermission", 1, [](Value, std::span<const Value> a) -> Value {
        ev::Persistent promise(ev::createPromise());
        const std::string cap = hasArg(a, 0) && ev::isString(a[0]) ? ev::toUtf8(a[0]) : std::string();
        if (!engine::findCapability(cap)) {
            ev::Persistent err(makeErrorValue("bro.app.requestPermission: \"" + cap +
                                              "\" is not a capability (they are: " +
                                              engine::capabilityNameList() + ")"));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        const bool granted = engine::appPermissions().request(cap);
        ev::resolvePromise(promise.get(), ev::fromBool(granted));
        return promise.get();
    });

    // spawn(args = [], {newInstance}) -> bool: another process of this app,
    // detached, from this app's working directory. With newInstance, it skips
    // the single-instance hand-off and opens a window of its own. Starting a
    // process is the `spawn` capability's, whatever the process is.
    o.def("spawn", 2, [](Value, std::span<const Value> a) -> Value {
        const engine::AppRuntimeInfo app = compartmentApp();
        const Rooted argsRoot(hasArg(a, 0) ? a[0] : ev::undefined());
        const Rooted optsRoot(hasArg(a, 1) ? a[1] : ev::undefined());
        if (std::string refused = engine::appPermissions().use("spawn", "bro.app.spawn"); !refused.empty())
            return ev::throwError(refused);
        auto* eng = hostEngine();
        if (eng && eng->displayMode() == engine::DisplayMode::Headless) return ev::fromBool(false);
        std::vector<std::string> argv{exePath()};
        bool newInstance = false;
        if (ev::isObject(optsRoot.get())) newInstance = ev::toBool(ev::getProperty(optsRoot.get(), "newInstance"));
        if (newInstance) argv.push_back("--new-instance");
        // An app's own executable has its folder built in; bro takes it.
        if (app.executable.empty()) argv.push_back(app.dir);
        std::vector<std::string> extra = !ev::isUndefined(argsRoot.get()) ? readStrings(argsRoot.get()) : std::vector<std::string>{};
        // The app's own arguments follow the directory (docs/apps.md: bro
        // takes only its own few flags out of them).
        argv.insert(argv.end(), extra.begin(), extra.end());
        std::string err;
        if (!spawnDetached(argv, app.cwd, err)) {
            LOG_WARN("bro.app.spawn: %s", err.c_str());
            return ev::fromBool(false);
        }
        return ev::fromBool(true);
    });

    // find(id) -> { id, dir, from } | null: where open(id) would find the app.
    o.def("find", 1, [](Value, std::span<const Value> a) -> Value {
        if (!hasArg(a, 0) || !ev::isString(a[0])) return ev::null();
        const std::string id = ev::toUtf8(a[0]);
        AppTarget t = resolveAppId(id);
        if (t.dir.empty()) return ev::null();
        ObjectBuilder b;
        b.set("id", ev::fromUtf8(id));
        b.set("dir", ev::fromUtf8(t.dir));
        b.set("from", ev::fromUtf8(t.from));
        return b.get();
    });

    // open(id, args = [], {newInstance}) -> Promise<{ id, dir, from, command,
    // args, cwd, spawned }>: another folder app, found as `bro <id>` finds it
    // (installed), else beside this one in its project, started with the
    // stock bro: `bro <dir> args...`. A single-instance app that is running
    // gets an `instance` event instead of a second window (bro does the
    // hand-off). Headless records the call (openedApps()) and starts nothing.
    o.def("open", 3, [](Value, std::span<const Value> a) -> Value {
        const Rooted idRoot(hasArg(a, 0) ? a[0] : ev::undefined());
        const Rooted argsRoot(hasArg(a, 1) ? a[1] : ev::undefined());
        const Rooted optsRoot(hasArg(a, 2) ? a[2] : ev::undefined());
        ev::Persistent promise(ev::createPromise());
        if (!ev::isString(idRoot.get())) {
            ev::Persistent err(makeErrorValue("bro.app.open: an app id is required"));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        const std::string id = ev::toUtf8(idRoot.get());
        // The other app runs under its own grants, but with arguments this
        // one chose, which can steer what that app does with them: starting
        // it is a process start like any other, the `spawn` capability's.
        if (std::string refused = engine::appPermissions().use("spawn", "bro.app.open(" + id + ")"); !refused.empty()) {
            ev::Persistent err(makeErrorValue(refused));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        std::vector<std::string> extra = !ev::isUndefined(argsRoot.get()) ? readStrings(argsRoot.get()) : std::vector<std::string>{};
        bool newInstance = false;
        if (ev::isObject(optsRoot.get())) newInstance = ev::toBool(ev::getProperty(optsRoot.get(), "newInstance"));

        AppTarget t = resolveAppId(id);
        if (t.dir.empty()) {
            ev::Persistent err(makeErrorValue(
                engine::isValidAppId(id) ? "bro.app.open: no app '" + id + "' is installed or in this app's project"
                                         : "bro.app.open: '" + id + "' is not an app id"));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        AppOpen rec;
        rec.id = id;
        rec.dir = t.dir;
        rec.from = t.from;
        rec.command = launchCommand(id, t.dir, newInstance, extra);
        rec.cwd = engine::currentWorkingDirectory();

        auto* eng = hostEngine();
        const bool headless = eng && eng->displayMode() == engine::DisplayMode::Headless;
        if (!headless) {
            std::string err;
            if (!spawnDetached(rec.command, rec.cwd, err)) {
                LOG_WARN("bro.app.open %s: %s", id.c_str(), err.c_str());
                ev::Persistent e(makeErrorValue("bro.app.open: " + err));
                ev::rejectPromise(promise.get(), e.get());
                return promise.get();
            }
            rec.spawned = true;
        }
        appOpens().push_back(rec);
        ev::Persistent result(appOpenValue(rec));
        ev::resolvePromise(promise.get(), result.get());
        return promise.get();
    });

    // Reload a single ES module file in place in the current realm (hot-swap).
    o.def("reloadModule", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::throwError("bro.app.reloadModule: no active engine");
        if (!hasArg(a, 0) || !ev::isString(a[0])) {
            return ev::throwTypeError("bro.app.reloadModule(path): a module path string is required");
        }
        return reloadModuleInPlace(*eng, ev::toUtf8(a[0]));
    });

    // ---- scheduled launches (engine/app_schedule.h) ----------------------

    // schedule(id, when, {args, wake}) -> Promise<{ id, when, args, wake,
    // command, backend }>: the OS starts this app at `when` (a Date, ms since
    // the epoch, or a date string), running or not, after a reboot too.
    // `schedule` is the capability; the launch reaches the app as a launch
    // with `args` (an `instance` event when a single instance is running).
    o.def("schedule", 3, [](Value, std::span<const Value> a) -> Value {
        const Rooted idRoot(hasArg(a, 0) ? a[0] : ev::undefined());
        const Rooted whenRoot(hasArg(a, 1) ? a[1] : ev::undefined());
        const Rooted optsRoot(hasArg(a, 2) ? a[2] : ev::undefined());
        ev::Persistent promise(ev::createPromise());
        auto reject = [&](const std::string& msg, const char* code) -> Value {
            ev::Persistent err(makeErrorValue("bro.app.schedule: " + msg));
            ev::Persistent c(ev::fromUtf8(code));
            if (ev::isObject(err.get())) ev::setProperty(err.get(), "code", c.get());
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        };
        if (inChildCompartment()) return reject("only the app's top-level page schedules launches", "EPERM");
        const std::string id = ev::isString(idRoot.get()) ? ev::toUtf8(idRoot.get()) : std::string();
        if (!engine::isValidScheduleId(id))
            return reject("the id must be 1-64 letters, digits, '.', '-' or '_'", "EINVAL");
        double when = std::nan("");
        if (!ev::isUndefined(whenRoot.get())) {
            if (ev::isNumber(whenRoot.get())) {
                when = ev::toDouble(whenRoot.get());
            } else {
                // A Date (anything with getTime), or a string a Date reads.
                ev::Persistent date(whenRoot.get());
                if (ev::isString(whenRoot.get())) {
                    auto ctor = ev::globalValue("Date");
                    if (ctor.found) {
                        ev::Persistent c(ctor.value);
                        const Value arg = whenRoot.get();
                        auto r = ev::construct(c.get(), std::span<const Value>(&arg, 1));
                        if (!r.thrown) date.set(r.value);
                    }
                }
                if (ev::isObject(date.get())) {
                    ev::Persistent getTime(ev::getProperty(date.get(), "getTime"));
                    if (ev::isFunction(getTime.get())) {
                        auto r = ev::call(getTime.get(), date.get(), {});
                        if (!r.thrown && ev::isNumber(r.value)) when = ev::toDouble(r.value);
                    }
                }
            }
        }
        if (!std::isfinite(when)) return reject("`when` must be a Date, a time in ms or a date string", "EINVAL");
        const double now = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::system_clock::now().time_since_epoch())
                                                   .count());
        if (when < now - 1000) return reject("`when` is in the past", "EINVAL");
        std::vector<std::string> args;
        bool wake = false;
        if (ev::isObject(optsRoot.get())) {
            ev::Persistent av(ev::getProperty(optsRoot.get(), "args"));
            if (!ev::isUndefined(av.get())) args = readStrings(av.get());
            wake = ev::toBool(ev::getProperty(optsRoot.get(), "wake"));
        }
        if (std::string refused = engine::appPermissions().use("schedule", "bro.app.schedule(" + id + ")");
            !refused.empty())
            return reject(refused, "EACCES");

        const engine::AppRuntimeInfo app = compartmentApp();
        std::vector<std::string> launcher;
        auto* eng = hostEngine();
        if (eng && eng->displayMode() == engine::DisplayMode::Headless) {
            // A headless run's real launches (BRO_SCHEDULE_OS=1) are headless too.
            launcher = {native(exePath()), native(app.dir), "--"};
        } else {
            launcher = launchCommand(app.id, native(app.dir), false, {});
        }
        engine::ScheduledLaunch s;
        std::string why;
        if (!engine::scheduleAppLaunch(app, id, static_cast<int64_t>(when), args, wake, launcher, s, why))
            return reject(why, "EIO");
        ev::Persistent v(scheduledValue(s));
        ev::resolvePromise(promise.get(), v.get());
        return promise.get();
    });

    // unschedule(id) -> boolean: whether a launch `id` of this app was pending.
    o.def("unschedule", 1, [](Value, std::span<const Value> a) -> Value {
        if (inChildCompartment()) return ev::fromBool(false);
        const std::string id = hasArg(a, 0) && ev::isString(a[0]) ? ev::toUtf8(a[0]) : std::string();
        return ev::fromBool(engine::unscheduleAppLaunch(compartmentApp(), id));
    });

    // scheduled() -> [{ id, when, args, wake, command, backend }], soonest first.
    o.def("scheduled", 0, [](Value, std::span<const Value>) -> Value {
        if (inChildCompartment()) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        const std::vector<engine::ScheduledLaunch> list = engine::scheduledAppLaunches(compartmentApp());
        return hostArrayOf(list.size(), [&list](size_t i) { return scheduledValue(list[i]); });
    });

    // scheduledLaunch -> { id, when, args } when a schedule started this run, else null.
    o.accessor("scheduledLaunch", [](Value, std::span<const Value>) -> Value {
        const auto& l = engine::launchedBySchedule();
        if (!l) return ev::null();
        return scheduledValue(*l);
    }, nullptr);

    if (!inChildCompartment()) {
        HostAppState& st = appState();
        if (!st.appObject) st.appObject = std::make_unique<ev::Persistent>();
        st.appObject->set(o.get());
        engine::setAppInstanceHandler(onInstance);
    }

    o.accessor("oninstance",
        [](Value, std::span<const Value>) -> Value {
            HostAppState* st = appStateIfPresent();
            if (inChildCompartment() || !st || !st->onInstanceHandler) return ev::null();
            return ev::isFunction(st->onInstanceHandler->get()) ? st->onInstanceHandler->get() : ev::null();
        },
        [](Value, std::span<const Value> a) -> Value {
            if (inChildCompartment()) return ev::undefined();
            HostAppState& st = appState();
            if (!st.onInstanceHandler) st.onInstanceHandler = std::make_unique<ev::Persistent>();
            st.onInstanceHandler->set((hasArg(a, 0) && ev::isFunction(a[0])) ? a[0] : ev::null());
            flushHeldInstances();
            return ev::undefined();
        });

    o.def("addEventListener", 2, [](Value, std::span<const Value> a) -> Value {
        if (inChildCompartment() || !hasArg(a, 0) || !hasArg(a, 1)) return ev::undefined();
        if (ev::toUtf8(a[0]) != "instance" || !ev::isFunction(a[1])) return ev::undefined();
        HostAppState& st = appState();
        const uint64_t bits = ev::toBits(a[1]);
        for (const auto& p : st.instanceListeners) {
            if (p && ev::toBits(p->get()) == bits) {
                flushHeldInstances();
                return ev::undefined();
            }
        }
        st.instanceListeners.push_back(std::make_unique<ev::Persistent>(a[1]));
        flushHeldInstances();
        return ev::undefined();
    });

    o.def("removeEventListener", 2, [](Value, std::span<const Value> a) -> Value {
        if (inChildCompartment() || !hasArg(a, 0) || !hasArg(a, 1)) return ev::undefined();
        if (ev::toUtf8(a[0]) != "instance") return ev::undefined();
        HostAppState* st = appStateIfPresent();
        if (!st) return ev::undefined();
        const uint64_t bits = ev::toBits(a[1]);
        for (size_t i = 0; i < st->instanceListeners.size(); ++i) {
            if (st->instanceListeners[i] && ev::toBits(st->instanceListeners[i]->get()) == bits) {
                st->instanceListeners.erase(st->instanceListeners.begin() + static_cast<ptrdiff_t>(i));
                break;
            }
        }
        return ev::undefined();
    });
    installAppInstanceDefs(o);
    installAppUpdate(o);
    installAppLogin(o);
    // A headless test's stand-in for a second launch: delivered as a real one is.
    // Never exposed in windowed production runs or child compartments.
    if (!inChildCompartment()) {
        if (auto* eng = hostEngine(); eng && eng->displayMode() == engine::DisplayMode::Headless) {
            o.def("_simulateInstance", 2, [](Value, std::span<const Value> a) -> Value {
                if (inChildCompartment()) return ev::undefined();
                std::vector<std::string> argv = hasArg(a, 0) ? readStrings(a[0]) : std::vector<std::string>{};
                std::string cwd = hasArg(a, 1) ? ev::toUtf8(a[1]) : engine::currentWorkingDirectory();
                engine::simulateAppInstance(argv, cwd);
                return ev::undefined();
            });
        }
    }
    return o.get();
}

Value appOpenRecordsValue() {
    const auto& opens = appOpens();
    return hostArrayOf(opens.size(), [&opens](size_t i) -> Value { return appOpenValue(opens[i]); });
}

void clearAppOpenRecords() { appOpens().clear(); }

void clearAppInstanceListeners() {
    HostAppState* st = appStateIfPresent();
    if (!st) return;
    st->instanceListeners.clear();
    st->onInstanceHandler.reset();
    st->appObject.reset();
}

}  // namespace bro::bronze_host
