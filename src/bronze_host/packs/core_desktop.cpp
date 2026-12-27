// Core desktop substrate installers (brodisplays, brocompositor, and Linux broseat).

#include "bronze_host/host_extensions.h"

#include "bronze_host/host_js_modules.h"
#include "engine/engine.h"
#include "util/log.h"

#include <brocompositor/api.h>
#include <brodisplays/api.h>
#ifdef __linux__
#include <broseat/api.h>
#endif
#if defined(_WIN32)
#include <brocompositor/win/shell_backend.h>
#include "platform/window.h"
#elif defined(__APPLE__)
#include <brocompositor/mac/shell_backend.h>
#endif

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::bronze_host {

#if defined(__APPLE__)
namespace {
std::unique_ptr<brocompositor::mac::ShellBackend> s_macShellBackend;
}  // namespace
#endif

void startCompositorBackend() {
#if defined(__APPLE__)
    static bool s_tried = false;
    engine::Engine* eng = activeExtensionEngine();
    if (s_tried || !eng || eng->displayMode() == engine::DisplayMode::Headless) return;
    s_tried = true;
    std::string sErr;
    brocompositor::mac::ShellConfig sCfg;
    sCfg.recover = true;
    sCfg.report_existing = true;
    s_macShellBackend = brocompositor::mac::ShellBackend::create(sCfg, &sErr);
    if (!s_macShellBackend) {
        LOG_WARN("brocompositor: mac::ShellBackend::create failed: %s", sErr.c_str());
        return;
    }
    brocompositor::api::setEventQueue(std::shared_ptr<brocompositor::EventQueue>(
        &s_macShellBackend->events(), [](brocompositor::EventQueue*) {}));
    brocompositor::api::setCommandSink([](const std::vector<brocompositor::Command>& cmds) -> size_t {
        return s_macShellBackend ? s_macShellBackend->execute(cmds) : cmds.size();
    });
    if (eng->isDesktopShell()) {
        brocompositor::api::ShellRole role;
        role.is_desktop_shell = [] { return s_macShellBackend != nullptr; };
        role.reserve_edge = [](brocompositor::MonitorId m, brocompositor::Edge e, int32_t t) {
            return s_macShellBackend ? s_macShellBackend->reserve_edge(m, e, t) : brocompositor::kNoReservation;
        };
        role.release_edge = [](brocompositor::ReservationId id) {
            return s_macShellBackend && s_macShellBackend->release_edge(id);
        };
        brocompositor::api::setShellRole(std::move(role));
    }
#endif
}

void installCoreDesktopApis(engine::Engine& engine, bool installHooks) {
#ifdef __linux__
    broseat::api::installSeat();
    if (installHooks) {
        engine.addFramePump([eng = &engine] {
            if (activeExtensionEngine() == eng) {
                broseat::api::tickIdle(eng->activityClockMs(), eng->lastUserActivityMs(),
                                       eng->hostIdleInhibited(),
                                       eng->displayMode() != engine::DisplayMode::Headless);
            }
            broseat::api::tickSeatAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { broseat::api::shutdownSeatAsync(); });
    }
#endif
    brodisplays::api::installDisplays();
    if (installHooks) {
        engine.addFramePump([] {
            brodisplays::api::tickDisplaysAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { brodisplays::api::shutdownDisplaysAsync(); });
    }
    brocompositor::api::installCompositor();
    if (installHooks) {
#if defined(_WIN32)
        // The shutdown hook ends it. A process closed from outside runs no hook,
        // and by the time its statics go its threads are gone, which this needs to
        // end: so it is not one of them. (The journal gives hidden windows back.)
        static auto& s_winShellBackend = *new std::unique_ptr<brocompositor::win::ShellBackend>;
        if (engine.displayMode() != engine::DisplayMode::Headless) {
            brocompositor::win::ShellConfig sCfg;
            sCfg.recover = true;
            sCfg.report_existing = true;
            std::string sErr;
            s_winShellBackend = brocompositor::win::ShellBackend::create(sCfg, &sErr);
            if (!s_winShellBackend) {
                LOG_WARN("brocompositor: win::ShellBackend::create failed: %s", sErr.c_str());
            } else {
                brocompositor::api::setEventQueue(std::shared_ptr<brocompositor::EventQueue>(
                    &s_winShellBackend->events(), [](brocompositor::EventQueue*) {}));
                brocompositor::api::setCommandSink([](const std::vector<brocompositor::Command>& cmds) -> size_t {
                    return s_winShellBackend ? s_winShellBackend->execute(cmds) : cmds.size();
                });
                brocompositor::api::setWindowIconSource(
                    [](brocompositor::WindowId id, int32_t size) -> std::optional<brocompositor::WindowIcon> {
                        return s_winShellBackend ? s_winShellBackend->window_icon(id, size) : std::nullopt;
                    });
                if (engine.isDesktopShell()) {
                    brocompositor::api::ShellRole role;
                    role.is_desktop_shell = [] { return s_winShellBackend && s_winShellBackend->is_desktop_shell(); };
                    role.set_overlay = [](bool on) { return s_winShellBackend && s_winShellBackend->set_shell_raised(on); };
                    role.reserve_edge = [](brocompositor::MonitorId m, brocompositor::Edge e, int32_t t) {
                        return s_winShellBackend ? s_winShellBackend->reserve_edge(m, e, t) : brocompositor::kNoReservation;
                    };
                    role.release_edge = [](brocompositor::ReservationId id) {
                        return s_winShellBackend && s_winShellBackend->release_edge(id);
                    };
                    brocompositor::api::setShellRole(std::move(role));
                }
            }
        }
#endif
        engine.addFramePump([eng = &engine] {
#if defined(_WIN32)
            static bool s_shellAttached = false;
            if (!s_shellAttached && s_winShellBackend && activeExtensionEngine() == eng &&
                eng->isDesktopShell() && eng->window()) {
                if (void* hwnd = eng->window()->nativeHandle().hwnd) {
                    s_shellAttached = true;
                    const bool ok = s_winShellBackend->attach_desktop_shell(
                        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)));
                    LOG_INFO("brocompositor: desktop shell window %p attached=%d registered=%d", hwnd, ok ? 1 : 0,
                             s_winShellBackend->is_desktop_shell() ? 1 : 0);
                }
            }
#else
            (void)eng;
#endif
            brocompositor::api::tickCompositorAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] {
            brocompositor::api::shutdownCompositorAsync();
#if defined(_WIN32)
            brocompositor::api::setEventQueue(nullptr);
            brocompositor::api::setCommandSink({});
            brocompositor::api::setShellRole({});
            brocompositor::api::setWindowIconSource({});
            s_winShellBackend.reset();
#elif defined(__APPLE__)
            brocompositor::api::setEventQueue(nullptr);
            brocompositor::api::setCommandSink({});
            brocompositor::api::setShellRole({});
            s_macShellBackend.reset();
#endif
        });
    }
}

void shutdownCoreDesktopForReload() {
#ifdef __linux__
    broseat::api::shutdownSeatAsync();
#endif
    brodisplays::api::shutdownDisplaysAsync();
    brocompositor::api::shutdownCompositorAsync();
}

}  // namespace bro::bronze_host
