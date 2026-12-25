// bro-headless (runtime_mains.h): compiled into libbro, entered through
// bro_run_headless.

#include "runtime/runtime_mains.h"

#include "engine/headless_driver.h"
#include "engine/engine.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "bronze_host/host_profile.h"
#include "bronze_host/host_runtime_bridge.h"
#include "bronze_host/unread_options.h"
#include "bronze_host/host_storage.h"
#include "bronze_host/profile_capture.h"
#include "bronze_host/slow_run.h"
#include "cdp/cdp.h"
#include "util/crash_handler.h"
#include "embed/embed_profiler.h"

int bro::runtime::runHeadlessMain(int argc, char* argv[]) {
    // First thing, before anything can print or fault: unbuffer the standard
    // streams and arm the crash handlers. A headless run is usually redirected
    // to a file, which is exactly when the CRT starts buffering, and a run
    // that renders for an hour and then segfaults used to discard every line
    // it had written along with the reason it died.
    bro::util::installCrashHandler("bro-headless");
    bro::util::setSuspendedStackWalker(&bronze::embed::walkSuspendedStack);
    bro::bronze_host::registerHostRuntimeBridge();
    bro::bronze_host::warnOfUnreadOptions();

    bro::engine::HeadlessHooks hooks;
    hooks.beforeEngine = [] { bro::bronze_host::startSlowRunWatch(); };
    hooks.startProfile = &bro::bronze_host::startHeadlessProfile;
    hooks.attachProfile = &bro::bronze_host::attachProfile;
    hooks.finishProfile = &bro::bronze_host::finishHeadlessProfile;
    hooks.compareProfiles = &bro::bronze_host::compareProfileFiles;
    int devToolsPort = -1;  // none; runHeadless returns, or exits, before it goes
    hooks.requestDevTools = [&devToolsPort](const std::string& port) {
        if (!bro::cdp::parsePort(port, devToolsPort)) return false;
        bro::cdp::request();
        return true;
    };
    hooks.requestDevToolsPipe = &bro::cdp::requestPipe;
    hooks.serveDevTools =[&devToolsPort](bro::engine::Engine& engine) { return bro::cdp::start(engine, devToolsPort); };
    hooks.runForDevTools = [](bro::engine::Engine& engine) { bro::cdp::runUntilClosed(engine); };
    hooks.beforeExit = [] {
        bro::bronze_host::endSlowRunWatch();
        bro::bronze_host::flushHostStorage();
        bro::bronze_host::hostProfileDump();
        // The run leaves by _exit, which skips BRONZE_SAMPLE's atexit report.
        bronze::embed::samplerReportNow();
    };
    return bro::engine::runHeadless(argc, argv, hooks);
}
