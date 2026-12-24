#include "platform/desktop_notifications.h"
#include "platform/desktop_platform.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern "C" char** environ;
#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
#include "brodbus/bus.h"
#endif
#endif

namespace bro::platform::desktop {

namespace {

std::mutex s_mutex;
std::vector<NotificationRecord> s_records;
std::atomic<uint32_t> s_nextId{1};

std::mutex s_activationMutex;
std::vector<NotificationActivation> s_activations;
// What each notification of this run was posted with, by id: what a
// D-Bus ActionInvoked (which carries only the id) and a headless click
// report back.
std::map<uint32_t, std::string> s_payloads;

void record(uint32_t id, const std::string& title, const std::string& body, const NotificationOptions& options,
            const char* via) {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_records.push_back({id, title, body, options, via});
    s_payloads[id] = options.payload;
}

// This run, as a click's arguments name it: a click on a notification an
// earlier run posted carries another run's token.
const std::string& runToken() {
    static const std::string token = [] {
#ifdef _WIN32
        const unsigned long pid = GetCurrentProcessId();
#else
        const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
        const auto t = std::chrono::steady_clock::now().time_since_epoch().count();
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%lx-%llx", pid, static_cast<unsigned long long>(t));
        return std::string(buf);
    }();
    return token;
}

std::string percentEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

std::string percentDecode(const std::string& s) {
    auto hexVal = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const int hi = s[i] == '%' && i + 2 < s.size() ? hexVal(s[i + 1]) : -1;
        const int lo = hi >= 0 ? hexVal(s[i + 2]) : -1;
        if (lo >= 0) {
            out += static_cast<char>(hi * 16 + lo);
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string s_exePath, s_appDir;

}  // namespace

void queueNotificationActivation(NotificationActivation a) {
    {
        std::lock_guard<std::mutex> lock(s_activationMutex);
        s_activations.push_back(std::move(a));
    }
    // A windowed loop asleep for want of work takes it now.
    util::wakeMainLoop();
}

std::string encodeNotificationArgs(uint32_t id, const std::string& action, const std::string& payload) {
    return "bro1;" + runToken() + ";" + std::to_string(id) + ";" + percentEncode(action) + ";" + payload;
}

bool decodeNotificationArgs(const std::string& args, NotificationActivation& out) {
    // bro1;<run>;<id>;<action>;<payload...>
    if (args.compare(0, 5, "bro1;") != 0) return false;
    size_t p = 5;
    auto field = [&](std::string& f) {
        const size_t e = args.find(';', p);
        if (e == std::string::npos) return false;
        f = args.substr(p, e - p);
        p = e + 1;
        return true;
    };
    std::string run, id, action;
    if (!field(run) || !field(id) || !field(action)) return false;
    out.earlierRun = run != runToken();
    out.id = out.earlierRun ? 0 : static_cast<uint32_t>(std::strtoul(id.c_str(), nullptr, 10));
    out.action = percentDecode(action);
    out.payload = args.substr(p);
    out.close = false;
    return true;
}

void noteLaunchNotification(const std::string& args) {
    NotificationActivation a;
    if (!decodeNotificationArgs(args, a)) return;
    // Posted by the run before this one, whatever the token says (a
    // launch's run is never the one that posted).
    a.earlierRun = true;
    a.id = 0;
    queueNotificationActivation(std::move(a));
}

bool simulateNotificationActivation(uint32_t id, const std::string& action, bool close) {
    NotificationActivation a;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        auto it = s_payloads.find(id);
        if (it == s_payloads.end()) return false;
        a.payload = it->second;
    }
    a.id = id;
    a.action = close ? std::string() : action;
    a.close = close;
    queueNotificationActivation(std::move(a));
    return true;
}

namespace {

#ifdef _WIN32
constexpr UINT kNotificationTrayId = 0xBE;
HWND g_trayOwner = nullptr;

bool showBalloon(const Window* window, const std::string& title, const std::string& body,
                 const NotificationOptions& options) {
    HWND hwnd = hwndOf(window);
    if (!hwnd) return false;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = kNotificationTrayId;
    if (!g_trayOwner) {
        nid.uFlags = NIF_ICON | NIF_TIP;
        nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
        copyWide(nid.szTip, ARRAYSIZE(nid.szTip), utf8ToWide(options.appName.empty() ? "bro" : options.appName));
        if (Shell_NotifyIconW(NIM_ADD, &nid)) g_trayOwner = hwnd;
    }
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME | (options.silent ? NIIF_NOSOUND : 0);
    copyWide(nid.szInfoTitle, ARRAYSIZE(nid.szInfoTitle), utf8ToWide(title.empty() ? "bro" : title));
    copyWide(nid.szInfo, ARRAYSIZE(nid.szInfo), utf8ToWide(body.empty() ? " " : body));
    return Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE;
}
#else

// Runs `argv` without a shell (nothing in a title can be read as a command)
// and reaps it off this thread.
bool spawnQuiet(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return false;
    std::thread([pid] {
        int status = 0;
        waitpid(pid, &status, 0);
    }).detach();
    return true;
}

#if defined(__APPLE__)
// An AppleScript string literal.
std::string appleScriptString(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}
#else

#if defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
// bro's own session bus connection (sd-bus via brodbus): the server sends
// ActionInvoked and NotificationClosed back to the connection that posted
// each notification.
std::mutex g_dbusMutex;
std::unique_ptr<brodbus::Bus> g_bus;
brodbus::Slot g_invokedSlot;
brodbus::Slot g_closedSlot;
bool g_dbusTried = false;
// The D-Bus ids this run posted, and their payloads (other apps' signals ignored).
std::map<uint32_t, std::string> g_dbusPosted;

brodbus::Bus* notificationBus() {
    if (g_bus) return g_bus.get();
    if (g_dbusTried) return nullptr;
    g_dbusTried = true;
    g_bus = brodbus::Bus::open_user();
    if (!g_bus) return nullptr;

    g_invokedSlot = g_bus->add_match(
        "type='signal',interface='org.freedesktop.Notifications',member='ActionInvoked'",
        [](brodbus::Message& msg) {
            uint32_t id = 0;
            std::string key;
            if (!msg.read_uint32(&id) || !msg.read_string(&key)) return;
            auto posted = g_dbusPosted.find(id);
            if (posted == g_dbusPosted.end()) return;
            NotificationActivation a;
            a.id = id;
            a.payload = posted->second;
            a.action = key == "default" ? std::string() : key;
            queueNotificationActivation(std::move(a));
        });

    g_closedSlot = g_bus->add_match(
        "type='signal',interface='org.freedesktop.Notifications',member='NotificationClosed'",
        [](brodbus::Message& msg) {
            uint32_t id = 0;
            uint32_t reason = 0;
            if (!msg.read_uint32(&id) || !msg.read_uint32(&reason)) return;
            auto posted = g_dbusPosted.find(id);
            if (posted == g_dbusPosted.end()) return;
            // Reason 2 is "dismissed by the user"; expiry (1) and CloseNotification (3) are not.
            if (reason == 2) {
                NotificationActivation a;
                a.id = id;
                a.payload = posted->second;
                a.close = true;
                queueNotificationActivation(std::move(a));
            }
            g_dbusPosted.erase(posted);
        });
    return g_bus.get();
}

void pollDbusSignals() {
    std::lock_guard<std::mutex> lock(g_dbusMutex);
    if (!g_bus || g_dbusPosted.empty()) return;
    while (g_bus->process() > 0) {}
}

uint32_t sendDbusNotification(const std::string& title, const std::string& body, const NotificationOptions& options) {
    std::lock_guard<std::mutex> lock(g_dbusMutex);
    brodbus::Bus* bus = notificationBus();
    if (!bus) return 0;

    const std::string appName = options.appName.empty() ? std::string("bro") : options.appName;
    std::vector<std::string> actions{"default", "Open"};
    for (const auto& a : options.actions) {
        if (a.id.empty() || a.id == "default") continue;
        actions.push_back(a.id);
        actions.push_back(a.title);
    }

    uint32_t notificationId = 0;
    bus->call_method(
        "org.freedesktop.Notifications",
        "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications",
        "Notify",
        [&](brodbus::Message& m) {
            m.append_string(appName);
            m.append_uint32(options.replacesId);
            m.append_string(options.icon);
            m.append_string(title);
            m.append_string(body);
            m.append_string_list(actions);
            m.open_container('a', "{sv}");
            if (!options.appId.empty()) {
                m.open_container('e', "sv");
                m.append_string("desktop-entry");
                m.open_container('v', "s");
                m.append_string(options.appId);
                m.close_container();
                m.close_container();
            }
            if (options.silent) {
                m.open_container('e', "sv");
                m.append_string("suppress-sound");
                m.open_container('v', "b");
                m.append_bool(true);
                m.close_container();
                m.close_container();
            }
            m.close_container();
            m.append_int32(options.timeoutMs);
        },
        [&](brodbus::Message& reply) { reply.read_uint32(&notificationId); },
        nullptr,
        /*timeout_usec=*/1'000'000);

    if (notificationId) g_dbusPosted[notificationId] = options.payload;
    return notificationId;
}
#else
void pollDbusSignals() {}
uint32_t sendDbusNotification(const std::string&, const std::string&, const NotificationOptions&) { return 0; }
#endif  // BRO_HAVE_BRODBUS

#endif  // !__APPLE__
#endif  // !_WIN32

} // namespace

uint32_t showNotification(
    const Window* window,
    const std::string& title,
    const std::string& body,
    const NotificationOptions& options
) {
    const uint32_t generatedId = s_nextId.fetch_add(1, std::memory_order_relaxed);

    if (isHeadless()) {
        record(generatedId, title, body, options, "headless");
        return generatedId;
    }

#ifdef _WIN32
    // A toast needs an AppUserModelID: the app's id. An anonymous app (no
    // id) gets the tray balloon.
    if (!options.appId.empty() &&
        showWindowsToast(options.appId, options.appName, title, body, options, options.replacesId ? options.replacesId : generatedId)) {
        record(generatedId, title, body, options, "toast");
        return options.replacesId ? options.replacesId : generatedId;
    }
    const bool shown = showBalloon(window, title, body, options);
    record(generatedId, title, body, options, shown ? "balloon" : "");
    return generatedId;
#elif defined(__APPLE__)
    (void)window;
    if (showMacUserNotification(title, body, options, options.replacesId ? options.replacesId : generatedId)) {
        record(generatedId, title, body, options, "usernotifications");
        return options.replacesId ? options.replacesId : generatedId;
    }
    std::string script = "display notification " + appleScriptString(body) + " with title " +
                         appleScriptString(title.empty() ? (options.appName.empty() ? "bro" : options.appName) : title);
    if (!options.silent) script += " sound name \"default\"";
    const bool shown = spawnQuiet({"osascript", "-e", script});
    if (static std::atomic<bool> said{false};
        (!options.icon.empty() || !options.actions.empty() || options.timeoutMs > 0 || options.replacesId) && !said.exchange(true))
        LOG_WARN("bro.window.notify: macOS gives a program outside an app bundle title and text only: no icon, "
                 "actions, timeout, replacesId or clicks (`bro --install` makes a bundle)");
    record(generatedId, title, body, options, shown ? "osascript" : "");
    return shown ? generatedId : 0;
#else
    (void)window;
    uint32_t dbusId = sendDbusNotification(title, body, options);
    if (dbusId > 0) {
        record(dbusId, title, body, options, "dbus");
        return dbusId;
    }
    std::vector<std::string> args{"notify-send"};
    if (!options.appName.empty()) args.push_back("--app-name=" + options.appName);
    if (!options.icon.empty()) args.push_back("--icon=" + options.icon);
    args.push_back("--");
    args.push_back(title);
    args.push_back(body);
    const bool shown = spawnQuiet(args);
    record(generatedId, title, body, options, shown ? "notify-send" : "");
    return generatedId;
#endif
}

bool notificationsAnswerLater() {
#if defined(__APPLE__)
    return !isHeadless() && macNotificationsInBundle();
#else
    return false;
#endif
}

bool closeNotification(uint32_t id) {
#if defined(__APPLE__)
    if (isHeadless() || !macNotificationsInBundle()) return false;
    closeMacUserNotification(id);
    return true;
#else
    (void)id;
    return false;
#endif
}

std::vector<NotificationRecord> getRecordedNotifications() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_records;
}

void clearRecordedNotifications() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_records.clear();
}

std::vector<NotificationActivation> takeNotificationActivations() {
#if !defined(_WIN32) && !defined(__APPLE__)
    pollDbusSignals();
#endif
    std::lock_guard<std::mutex> lock(s_activationMutex);
    std::vector<NotificationActivation> out;
    out.swap(s_activations);
    return out;
}

namespace {
std::atomic<NotificationLaunchHandler> s_launchHandler{nullptr};
bool s_bareLaunch = false;

bool sameAppDir(const std::string& a, const std::string& b) {
    if (a == b) return true;
    auto canonical = [](const std::string& s, std::error_code& ec) {
        return std::filesystem::weakly_canonical(std::filesystem::path(std::u8string(s.begin(), s.end())), ec);
    };
    std::error_code ec;
    const auto ca = canonical(a, ec);
    if (ec) return false;
    const auto cb = canonical(b, ec);
    return !ec && ca == cb;
}
}  // namespace

void setNotificationLaunchHandler(NotificationLaunchHandler handler) { s_launchHandler.store(handler); }
bool notificationBareLaunch() { return s_bareLaunch; }

NotificationRoute routeNotificationResponse(const std::string& postedAppDir, const std::string& args,
                                            const std::string& action, bool close) {
    NotificationActivation a;
    if (!decodeNotificationArgs(args, a)) return NotificationRoute::Dropped;
    if (postedAppDir.empty() || s_appDir.empty() || sameAppDir(postedAppDir, s_appDir)) {
        a.close = close;
        a.action = close ? std::string() : action;
        queueNotificationActivation(std::move(a));
        return NotificationRoute::Queued;
    }
    // Another app's: a click starts it, carrying the click as a launch does
    // (Windows' toast activator starts the posting app the same way); the
    // user closing another app's notification concerns nobody running.
    if (close) return NotificationRoute::Dropped;
    const NotificationLaunchHandler launch = s_launchHandler.load();
    if (!launch || !launch(postedAppDir, encodeNotificationArgs(0, action, a.payload)))
        return NotificationRoute::Dropped;
    return NotificationRoute::Launched;
}

void initNotificationActivation(const std::string& appId, const std::string& exePath, const std::string& appDir,
                                bool comLaunch, bool bareLaunch) {
    s_exePath = exePath;
    s_appDir = appDir;
    s_bareLaunch = bareLaunch;
    if (isHeadless()) return;
#ifdef _WIN32
    if (!appId.empty()) initWindowsToastActivation(appId, comLaunch, /*onlyIfRegistered=*/!comLaunch);
#elif defined(__APPLE__)
    (void)appId;
    (void)comLaunch;
    initMacNotificationDelegate();
#else
    (void)appId;
    (void)comLaunch;
#endif
}

const std::string& notificationLaunchExe() { return s_exePath; }
const std::string& notificationLaunchAppDir() { return s_appDir; }

} // namespace bro::platform::desktop
