// Wake locks and the idle user (host_presence.h). All of it is the page
// thread's: a worker has neither API.

#include "bronze_host/host_presence.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "engine/engine_config.h"
#include "platform/system_info.h"
#include "platform/window.h"

#include <span>
#include <vector>

extern "C" {
void bro_presence_main();
void bro_screen_orientation_main();
}

namespace bro::bronze_host {

namespace {

constexpr const char* kHook = "presence";

std::vector<RealmLink>& holders() {  // one entry a page with locks
    static auto* v = new std::vector<RealmLink>();
    return *v;
}
bool g_awake = false;
PretendUser g_pretend;

bool headless() {
    engine::Engine* e = hostEngine();
    return !e || e->displayMode() == engine::DisplayMode::Headless;
}

// Has the window keep its display on while any page asks. False when the
// window system would not.
bool applyAwake() {
    const bool want = !holders().empty();
    if (want == g_awake) return true;
    if (!headless()) {
        platform::Window* window = hostEngine()->window();
        if (want && (!window || !window->setKeepAwake(true))) return false;
        if (!want && window) window->setKeepAwake(false);
    }
    g_awake = want;
    return true;
}

// (whether this page wants the screen on) -> whether it is so
Value holdAwake(Value, std::span<const Value> a) {
    const RealmLink link = currentRealmLink();
    std::erase_if(holders(), [&link](const RealmLink& l) { return l.sameRealm(link); });
    if (boolAt(a, 0)) holders().push_back(link);
    if (applyAwake()) return ev::fromBool(true);
    releaseRealmWakeLocks(link);
    return ev::fromBool(false);
}

// () -> [ms since the user last did something, whether the session is locked]
Value activity(Value, std::span<const Value>) {
    PretendUser now = g_pretend;
    if (!headless())
        if (const auto real = platform::systemInfo().userActivity()) now = {real->idleMs, real->locked};
    return hostArrayOf(2, [&now](size_t i) -> Value {
        return i == 0 ? ev::fromDouble(now.idleMs) : ev::fromBool(now.locked);
    });
}

}  // namespace

// Whether the window system says when the user last did something. (Headless
// has a user the test says.)
static bool canTellUserIdle() { return headless() || platform::systemInfo().userActivity().has_value(); }

void setPretendUser(PretendUser user) { g_pretend = user; }

bool screenHeldAwake() { return g_awake; }

void releaseRealmWakeLocks(const RealmLink& link) {
    if (!link.page) return;
    if (std::erase_if(holders(), [&link](const RealmLink& l) { return l.sameRealm(link); }) > 0) applyAwake();
}

void installPresenceModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook(kHook, argAt(a, 0));
        return ev::undefined();
    });
    native.def("holdAwake", 1, holdAwake);
    native.def("activity", 0, activity);
    native.def("tellsIdle", 0, [](Value, std::span<const Value>) { return ev::fromBool(canTellUserIdle()); });
    ev::setProperty(global.get(), "__bro_presence", native.get());
    ev::runEntry(bro_presence_main);
    ev::deleteProperty(global.get(), "__bro_presence");
    // On every window system: an ahead-of-time module is compiled against the
    // names a page has, in a process with another window system or none.
    for (const char* name : {"WakeLock", "WakeLockSentinel", "IdleDetector"}) adoptGlobalProperty(name);
}

void installScreenOrientationModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("screenOrientation", argAt(a, 0));
        return ev::undefined();
    });
    ev::setProperty(global.get(), "__bro_screen_orientation", native.get());
    ev::runEntry(bro_screen_orientation_main);
    ev::deleteProperty(global.get(), "__bro_screen_orientation");
    adoptGlobalProperty("ScreenOrientation");
}

}  // namespace bro::bronze_host
