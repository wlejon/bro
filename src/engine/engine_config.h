#pragma once

#include "engine/app_manifest.h"
#include "engine/scrollbar.h"
#include <climits>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

class Engine;
class HostRuntimeBridge;

enum class DisplayMode { Windowed, Headless, Server, Drm };

/// Sentinel for "no explicit startup window position requested" (the bro.json
/// windowX/windowY keys). Any real coordinate — including negative ones on a
/// multi-monitor desktop — is representable, so use INT_MIN, not 0/-1.
inline constexpr int kWindowPosUnset = INT_MIN;

/// Graphics/display settings configurable per app.
struct GraphicsConfig {
    int width = 1920;
    int height = 1080;
    bool resizable = true;    // whether the window can be resized
    bool vsync = true;        // true = adaptive or standard vsync; false = uncapped
    double maxFrameIntervalMs = 8.0;  // layout/raster throttle (0 = uncapped)
    double maxFps = 0.0;      // present-rate cap independent of vsync (0 = uncapped)

    // Startup window management
    bool borderless = false;   // no title bar / border
    bool alwaysOnTop = false;  // keep above all normal windows
    bool transparent = false;  // per-pixel alpha over the desktop (fixed at creation)
    bool clickThrough = false; // pointer input the page would not hit passes beneath
    int minWidth = 0;          // min/max resize limits; 0 = unconstrained
    int minHeight = 0;
    int maxWidth = 0;
    int maxHeight = 0;
    int windowX = kWindowPosUnset;  // explicit startup position (both must be set)
    int windowY = kWindowPosUnset;
    int display = -1;          // display INDEX to center on at startup; -1 = OS default
};

/// Input behavior settings configurable per app.
struct InputConfig {
    float scrollSpeed = 48.0f;             // pixels per mouse wheel tick
    double doubleClickThresholdMs = 500.0; // max time between clicks for dblclick
    float doubleClickDistancePx = 5.0f;    // max movement between clicks for dblclick
};

/// One runtime-path `import()` unit for `--build-code-cache`.
struct CodeCacheImportUnit {
    std::string referrer;
    std::string specifier;
    std::string attributeType;
    std::vector<std::string> runningModules;
};

/// One Worker unit for `--build-code-cache`.
struct CodeCacheWorkerUnit {
    std::string script;
    std::string base;
    bool moduleScript = true;
};

/// Configuration for compile-only offline code-cache builds (`--build-code-cache`).
struct CodeCacheBuildConfig {
    std::string outDir;
    std::string unitsFile;
    std::vector<CodeCacheImportUnit> imports;
    std::vector<CodeCacheWorkerUnit> workers;
    size_t jobs = 0;  // 0 = auto (half hardware concurrency, clamped 1..8)
};

struct EngineConfig {
    std::string appDir;
    std::string title;   // window title override (empty = use <title> from HTML)
    std::string settingsPath; // path to .bro_settings.json (empty = auto-detect)
    // The user's all-apps profile under settingsPath, for an app with a file
    // of its own (empty, or the same file: no profile layer).
    std::string sharedSettingsPath;
    std::string projectRoot;
    std::string libDirName    = "lib";
    std::string systemDirName = "system";
    DisplayMode displayMode = DisplayMode::Windowed;
    bool realAudio = false;
    bool noGpu = false;  // headless only: skip Vulkan and hidden window init
    bool showSplash = true;
    bool startHidden = false;  // the main window waits for bro.window.show()
    // An installed app's executable: the directory holding its page scripts
    // compiled ahead of time (engine/app_exe.h, appExeAotDir). Each script unit
    // runs its module there while the module is still the program a compile
    // would build, and compiles in process otherwise. Empty: every unit compiles.
    std::string aotDir;
    // `bro-headless <app> --aot <dir>`: aotDir was asked for by a test, so a
    // page unit whose module is out of date is a failure of the run (logged,
    // the unit still compiles so the rest of the output is there), never a
    // quiet fall back to the JIT the test did not ask for.
    bool aotRequired = false;
    // `bro-headless <app> --aot-build <dir>`: compile the page's script units
    // into `aotDir`'s layout at <dir> instead of running them
    // (bronze_host/app_aot.h), then stop.
    std::string aotBuildDir;
    // `bro-headless <app> --build-code-cache <dir>` (or `bro` with the same flag):
    // compile every unit's `.bzc` + `.mod` into `codeCacheBuild.outDir` without
    // running the app, opening a window, or initializing the GPU.
    CodeCacheBuildConfig codeCacheBuild;
    // bro-server: the server script (absolute), run as the app's one script
    // unit in place of its page, so it compiles, and with aotDir is
    // harvested and built, as a page's units are. Empty: the app's own
    // script entry (server.js / main.js of an app without index.html).
    std::string serverScript;
    // The process ends when this engine does, so shutdown() gives Workers a
    // second in all to stop rather than waiting out whatever native call one is
    // in (Engine::workerLeftRunning, which the host then asks). Off, it waits.
    bool endsWithProcess = false;
    // bro.json `"watch"`: reload the app when a source file under its dir
    // changes. Only ever active for a windowed app whose scripts compile
    // in-process (docs/hot-reload.md); BRO_WATCH=0|1 overrides.
    bool watchSources = true;
    // Headless only: device px per CSS px to render at, which is also what
    // window.devicePixelRatio and @media (resolution) report (bro-headless
    // --device-scale-factor). A windowed engine follows its window instead.
    float deviceScaleFactor = 1.0f;
    GraphicsConfig graphics;
    InputConfig input;
    Scrollbar::Style viewportScrollbar;
    // Colours come from the element's scheme / scrollbar-color at draw time
    // (Scrollbar::colorsFor).
    Scrollbar::Style elementScrollbar{5.0f, 1.0f, 16.0f};
    // The capabilities (capabilities.h) the host executable grants its app,
    // whatever the app's manifest declares and whatever the grant store
    // holds: helm's main grants its UI `shell` and the rest; bro and
    // bro-headless take them from `--grant` (a development and test switch,
    // logged loudly). "declared" stands for everything the manifest declares.
    // The only way to a shell capability (app_permissions.h).
    std::vector<std::string> hostGrants;
    // Why the app's bro.json could not be read (config_loader.cpp), "" when
    // it was. The Engine refuses to start with one.
    std::string manifestError;
    // bro.json "crashReports": the URL a crashed run's log (and minidump) is
    // POSTed to by the next launch, "" for none (util/crash_reports.h,
    // docs/apps.md "Crash reports").
    std::string crashReportUrl;
    // This process is the session's desktop shell over a system compositor
    // (helm as the Winlogon shell on Windows). Agent control then serves
    // "display" without BRO_CONTROL, as a DRM bro does, and its screenshots
    // and injected input are the whole session's (platform/desktop_session.h),
    // so other apps' windows and global hotkeys are in reach. Implied by DRM.
    bool desktopShell = false;
    // The app manifest's identity and desktop keys (engine/app_manifest.h,
    // docs/apps.md), and the effective id finalizeAppIdentity() settles on:
    // the declared one, else the folder's name. The id is the window's
    // app_id / WM class and keys the per-app directories.
    AppDescriptor manifest;
    std::string appId;
    // The command line after the app directory (bro.app.argv), and the
    // directory the app was launched from (bro.app.cwd).
    std::vector<std::string> appArgs;
    std::string launchCwd;
    std::function<void(Engine&)> installHostBindings;
    // Called inside installBroRoots(Engine&) after bro's built-in sibling APIs
    // and BEFORE installGatedNamespaces() / markAvailableNamespaces(), so host
    // extensions (helm) can mount privileged bro.<ns> namespaces and still get
    // full permission gating and `available: true` decoration.
    std::function<void(Engine&)> installHostRootApis;
    // Called on each Worker thread after its `bro` root is in, so an embedder
    // can put its own namespace (bro.<app>) into workers as well. Runs on the
    // worker's thread with that thread's registry: any native state it binds
    // must be per thread.
    std::function<void()> installWorkerHostBindings;
    // Called when a child compartment (iframe / appview) is destroyed.
    std::function<void(uint64_t)> onDropCompartment;
    // Called during app hot-reload beside shutdownPackApisForReload().
    std::function<void()> onShutdownForReload;
    // Optional allowlist of runtime capability packs (e.g. {"soundml", "lm"}).
    // Empty means all installed packs are enabled unless `manifest.packsSpecified`
    // is set; pass {"none"} to disable all optional packs explicitly.
    std::vector<std::string> enabledPacks;
    // Optional custom HostRuntimeBridge override (null uses the registered global bridge).
    HostRuntimeBridge* hostBridge = nullptr;
};

} // namespace bro::engine
