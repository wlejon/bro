#include "engine/headless_driver.h"
#include "engine/build_compare.h"
#include "engine/docs_search.h"

#include "engine/engine.h"
#include "engine/config_loader.h"
#include "engine/app_manifest.h"
#include "engine/app_runtime.h"
#include "engine/app_schedule.h"
#include "engine/capabilities.h"
#include "engine/control.h"

#include "engine/host_runtime_bridge.h"
#include "render/vulkan_debug.h"
#include "platform/desktop_notifications.h"
#include "platform/desktop_platform.h"

#include "engine/launcher.h"
using bro::engine::findAncestorProjectRoot;
#include "util/exe_dir.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/storage_file.h"

#include "api/api.h"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <crtdbg.h>
#include <tlhelp32.h>
#include <psapi.h>
#define isatty _isatty
#define fileno _fileno
#else
#include <unistd.h>
#include <climits>
#endif

namespace {

static std::string absolutize(const std::string& path) {
    if (path.empty()) return path;
#ifdef _WIN32
    char full[MAX_PATH];
    if (GetFullPathNameA(path.c_str(), MAX_PATH, full, nullptr)) {
        for (char* p = full; *p; ++p) if (*p == '\\') *p = '/';
        return full;
    }
#else
    char full[PATH_MAX];
    if (realpath(path.c_str(), full)) return full;
#endif
    return path;
}

// This run's own settings file (deleted at exit).
std::string& headlessSettingsPath() {
    static std::string path;
    return path;
}
// And its all-apps profile: a run is an app with a file of its own.
std::string& headlessSharedSettingsPath() {
    static std::string path;
    return path;
}

void removeRunSettings() {
    for (const std::string* s : {&headlessSettingsPath(), &headlessSharedSettingsPath()}) {
        if (s->empty()) continue;
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(std::u8string(s->begin(), s->end())), ec);
    }
}

std::string envText(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// 2026-12-31 (UTC, as Date reads one), or 2026-12-31T23:59[:50[.5]], which is
// local time unless a Z follows.
bool parseRunDate(const std::string& text, double& ms) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, used = 0;
    double s = 0.0;
    if (std::sscanf(text.c_str(), "%4d-%2d-%2d%n", &y, &mo, &d, &used) != 3) return false;
    std::string rest = text.substr(static_cast<size_t>(used));
    bool utc = rest.empty();
    if (!rest.empty()) {
        if (rest.back() == 'Z') { utc = true; rest.pop_back(); }
        int a = 0, b = 0;
        if (std::sscanf(rest.c_str(), "T%2d:%2d%n", &h, &mi, &a) != 2) return false;
        if (static_cast<size_t>(a) != rest.size() &&
            (std::sscanf(rest.c_str() + a, ":%lf%n", &s, &b) != 1 || static_cast<size_t>(a + b) != rest.size())) return false;
    }
    const std::chrono::year_month_day day{std::chrono::year(y), std::chrono::month(static_cast<unsigned>(mo)),
                                          std::chrono::day(static_cast<unsigned>(d))};
    if (!day.ok() || h < 0 || h > 23 || mi < 0 || mi > 59 || !(s >= 0.0 && s < 60.0)) return false;
    if (utc) {
        ms = std::chrono::sys_days(day).time_since_epoch().count() * 86400000.0 + h * 3600000.0 + mi * 60000.0 + s * 1000.0;
        return true;
    }
    std::tm local{};
    local.tm_year = y - 1900; local.tm_mon = mo - 1; local.tm_mday = d;
    local.tm_hour = h; local.tm_min = mi; local.tm_isdst = -1;
    const std::time_t t = std::mktime(&local);
    if (t == static_cast<std::time_t>(-1)) return false;
    ms = static_cast<double>(t) * 1000.0 + s * 1000.0;
    return true;
}

} // namespace

namespace bro::engine {

int runHeadless(int argc, char* argv[], const HeadlessHooks& hooks) {
#ifdef _WIN32
    // Suppress the WER "bro-headless.exe has stopped working" dialog that
    // Windows shows after an unhandled crash/abort() — headless is driven
    // by scripts/CI that need the process to just die with a nonzero exit,
    // not block on a click. The driver is the one entry every headless
    // host shares, so it belongs here.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#ifdef _DEBUG
    // Debug CRT's assert() otherwise ALSO pops its own blocking "Debug
    // Error!" Abort/Retry/Ignore dialog before the abort() above even
    // fires. Route it to stderr instead so the assertion text still shows
    // up in the log, just without the modal.
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
#endif
    bro::util::installSignalHandler();

    int width = 1920, height = 1080;
    float deviceScale = 1.0f;
    bool realAudio = false;
    bool noGpu = false;
    int cliSplash = -1;
    std::string appDir;
    std::string scriptPath;
    std::string scriptLogPath;
    std::string pdfPath;
    std::vector<std::string> inlineExprs;
    std::vector<std::string> scriptArgs;
    bool claimInstance = false;
    std::string launchNotification;
    std::string aotBuildDir;
    std::string aotRunDir;
    bro::engine::CodeCacheBuildConfig codeCacheBuild;
    std::vector<std::string> hostGrants;
    bool devTools = false;

    // bro.app.schedule records a headless run's launches and reaches no OS,
    // as bro.app.open starts nothing, unless BRO_SCHEDULE_OS=1 (a test of
    // the real backend; its launches then run bro-headless).
    {
        const char* os = std::getenv("BRO_SCHEDULE_OS");
        setScheduleRecordOnly(!(os && std::strcmp(os, "1") == 0));
    }

    if (argc > 1 && strcmp(argv[1], "--find") == 0) {
        std::string query;
        for (int i = 2; i < argc; ++i) query += std::string(argv[i]) + " ";
        return findInDocs(query);
    }
    if (argc == 4 && strcmp(argv[1], "--profile-compare") == 0 && hooks.compareProfiles) {
        return hooks.compareProfiles(argv[2], argv[3]);
    }
    HeadlessProfile profile;

    // The two that run no app here (build_compare.h). What is left of the
    // command line is what each build is run with.
    {
        std::string against, compareOut;
        int rounds = 2;
        std::vector<std::string> rest;
        bool theirs = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            theirs = theirs || arg == "--";
            const bool more = !theirs && i + 1 < argc;
            if (more && arg == "--keep") return keepBuild(argv[i + 1]);
            if (more && arg == "--against") against = argv[++i];
            else if (more && arg == "--rounds") rounds = atoi(argv[++i]);
            else if (more && arg == "--compare-out") compareOut = argv[++i];
            else rest.push_back(arg);
        }
        if (!against.empty()) return compareBuilds(against, rest, rounds, compareOut);
    }

    // What makes this run repeatable (docs/headless.md "The same run again").
    std::string seedText = envText("BRO_SEED"), dateText = envText("BRO_DATE");

    // Started as Chrome is, by a program that will drive it (Playwright,
    // Puppeteer): with a command line of Chrome's.
    bool asBrowser = false;
    for (int i = 1; i < argc && strcmp(argv[i], "--") != 0; ++i)
        asBrowser = asBrowser || strncmp(argv[i], "--remote-debugging-", 19) == 0;

    bool passThrough = false;
    for (int i = 1; i < argc; ++i) {
        if (passThrough) {
            scriptArgs.push_back(argv[i]);
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            fprintf(stderr,
                "%s — %s\n\n"
                "Usage: %s [options] <app-directory> [script.js] [-- args...]\n\n"
                "Options:\n"
                "  --width N       Viewport width  (default: 1920)\n"
                "  --height N      Viewport height (default: 1080)\n"
                "  --device-scale-factor S\n"
                "                  Render at S device px per CSS px, as a HiDPI display\n"
                "                  would (devicePixelRatio, screenshots S times the\n"
                "                  viewport; default: 1)\n"
                "  --real-audio    Enable real audio output\n"
                "  --audio         Enable real audio output\n"
                "  --no-gpu        Skip Vulkan and hidden window initialization\n"
                "                  (fast pure-CPU mode; bro.kernel.gpu === false)\n"
                "  --pdf <out>     Print the page to a PDF, after -e and the script\n"
                "                  (docs/pdf-api.js)\n"
                "  --script-log <path>\n"
                "                  Write script console.* output and uncaught errors to <path>\n"
                "  --find <words>  Which call does that? Searches docs/ and exits\n"
                "  --keep <dir>    Copy this build to <dir>, to compare against later\n"
                "  --against <build> [--rounds N] [--compare-out <dir>]\n"
                "                  Run the rest of the command line in the build at\n"
                "                  <build> and in this one, and say what differs: each\n"
                "                  picture taken, each line printed, the time\n"
                "  --seed N        Math.random gives the numbers of seed N; without it a run\n"
                "                  takes a new one, logs it, and names it if it fails\n"
                "  --date <when>   Date starts at <when> (2026-12-31T23:59:50, or with Z)\n"
                "                  and moves with the frame clock\n"
                "  --profile <out> Say on stderr where the run's time went (functions, lines,\n"
                "                  call paths, parts of the frame, the GPU) and write it to\n"
                "                  <out>: .json to compare with, .trace.json for a trace\n"
                "                  viewer, .txt the text (repeatable)\n"
                "  --profile-against <earlier.json>\n"
                "                  And say what got slower than in that profile\n"
                "  --profile-hz N, --profile-threads all|js|main|workers\n"
                "  --profile-compare <before.json> <after.json>\n"
                "                  Compare two kept profiles and exit\n"
                "  --splash        Show splash screen during load\n"
                "  --no-splash     Skip splash screen\n"
                "  -e <expr>       Evaluate JavaScript and print its value (a string as\n"
                "                  itself, else JSON; a promise is awaited)\n"
                "  --notification <args>\n"
                "                  Start as a click on a notification would: the page\n"
                "                  hears notificationclick after load (docs/sys-api.js)\n"
                "  --remote-debugging-port=N\n"
                "                  Serve the Chrome DevTools Protocol on 127.0.0.1:N (0: any\n"
                "                  free port); without a script the page runs in real time\n"
                "                  until it is closed (docs/devtools-protocol.md)\n"
                "  --remote-debugging-pipe\n"
                "                  The same over file descriptors 3 and 4, for the program\n"
                "                  that starts this one. With either, --app=<dir> names the\n"
                "                  app (or the current directory is one), --window-size=W,H\n"
                "                  the viewport, and Chrome's other options are ignored\n"
                "  --single-instance\n"
                "                  Honour the app's \"singleInstance\": take its channel, or\n"
                "                  hand `-- args` to the instance holding it and exit 0\n"
                "                  (headless runs otherwise never claim it)\n"
                "  --grant <cap>[,<cap>...]\n"
                "                  Grant the app these capabilities for this run, as a\n"
                "                  host does (tests, development; logged loudly).\n"
                "                  `declared` is every capability its bro.json declares\n"
                "  --aot-build <dir>\n"
                "                  Compile the page's scripts ahead of time into <dir>\n"
                "                  instead of running them, and exit (an app executable's\n"
                "                  AOT directory; `bro --build-exe` runs this)\n"
                "  --aot <dir>\n"
                "                  Run the page's scripts from the modules an --aot-build\n"
                "                  wrote to <dir>, as an installed app's executable does;\n"
                "                  a module out of date fails the run (tests of AOT code)\n"
                "  --build-code-cache <dir>\n"
                "                  Compile every unit's .bzc and .mod into <dir> (e.g.\n"
                "                  <app>/.code) with launch-identical keys, without running\n"
                "                  the app, opening a window, or initializing the GPU\n"
                "  --code-cache-units <file>\n"
                "                  Tab-separated list of import/worker units for\n"
                "                  --build-code-cache\n"
                "  --code-cache-import <referrer>:<specifier>\n"
                "                  Add a runtime-path import() unit (repeatable)\n"
                "  --code-cache-worker <script>\n"
                "                  Add a module Worker script (repeatable; static\n"
                "                  new Worker(...) calls are auto-discovered)\n"
                "  --code-cache-classic-worker <script>\n"
                "                  Add a classic Worker script (repeatable)\n"
                "  --code-cache-jobs <n>\n"
                "                  Compiler threads per unit for --build-code-cache\n",
                hooks.programName.c_str(), hooks.tagline.c_str(), hooks.programName.c_str());
            return 0;
        } else if (strcmp(argv[i], "--") == 0) {
            passThrough = true;
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--device-scale-factor") == 0 && i + 1 < argc) {
            deviceScale = static_cast<float>(atof(argv[++i]));
            if (!(deviceScale > 0.0f)) deviceScale = 1.0f;
        } else if (strcmp(argv[i], "--real-audio") == 0 || strcmp(argv[i], "--audio") == 0) {
            realAudio = true;
        } else if (strcmp(argv[i], "--no-gpu") == 0) {
            noGpu = true;
        } else if (strcmp(argv[i], "--pdf") == 0 && i + 1 < argc) {
            pdfPath = argv[++i];
        } else if (strcmp(argv[i], "--script-log") == 0 && i + 1 < argc) {
            scriptLogPath = argv[++i];
        } else if (strncmp(argv[i], "--script-log=", 13) == 0) {
            scriptLogPath = argv[i] + 13;
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seedText = argv[++i];
        } else if (strcmp(argv[i], "--date") == 0 && i + 1 < argc) {
            dateText = argv[++i];
        } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile.outputs.push_back(argv[++i]);
        } else if (strcmp(argv[i], "--profile-hz") == 0 && i + 1 < argc) {
            profile.hz = static_cast<uint32_t>(atoi(argv[++i]));  // held to 50..4000
        } else if (strcmp(argv[i], "--profile-threads") == 0 && i + 1 < argc) {
            profile.threads = argv[++i];
        } else if (strcmp(argv[i], "--profile-against") == 0 && i + 1 < argc) {
            profile.against = argv[++i];
        } else if (strcmp(argv[i], "--splash") == 0) {
            cliSplash = 1;
        } else if (strcmp(argv[i], "--no-splash") == 0) {
            cliSplash = 0;
        } else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            inlineExprs.push_back(argv[++i]);
        } else if (strcmp(argv[i], "--single-instance") == 0) {
            claimInstance = true;
        } else if (strcmp(argv[i], "--notification") == 0 && i + 1 < argc) {
            // This run was started by a click on one of the app's
            // notifications, as `bro --notification <args>` is: the page
            // hears it after load (docs/sys-api.js 5a), or a running single
            // instance does.
            launchNotification = argv[++i];
            bro::platform::desktop::noteLaunchNotification(launchNotification);
        } else if (strcmp(argv[i], "--scheduled") == 0 && i + 1 < argc) {
            // The OS started this run for bro.app.schedule: it happens once.
            completeScheduledLaunch(argv[++i]);
        } else if (strcmp(argv[i], "--aot-build") == 0 && i + 1 < argc) {
            aotBuildDir = argv[++i];
        } else if (strcmp(argv[i], "--build-code-cache") == 0 && i + 1 < argc) {
            codeCacheBuild.outDir = argv[++i];
        } else if (strcmp(argv[i], "--code-cache-units") == 0 && i + 1 < argc) {
            codeCacheBuild.unitsFile = argv[++i];
        } else if (strcmp(argv[i], "--code-cache-import") == 0 && i + 1 < argc) {
            const std::string spec = argv[++i];
            size_t start = 0;
            if (spec.size() >= 3 && std::isalpha(static_cast<unsigned char>(spec[0])) && spec[1] == ':' &&
                (spec[2] == '\\' || spec[2] == '/')) {
                start = 2;
            }
            const size_t colon = spec.find(':', start);
            if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size()) {
                fprintf(stderr, "Error: --code-cache-import expects <referrer>:<specifier>, got '%s'\n",
                        spec.c_str());
                return 1;
            }
            codeCacheBuild.imports.push_back({spec.substr(0, colon), spec.substr(colon + 1), {}, {}});
        } else if (strcmp(argv[i], "--code-cache-worker") == 0 && i + 1 < argc) {
            codeCacheBuild.workers.push_back({argv[++i], {}, true});
        } else if (strcmp(argv[i], "--code-cache-classic-worker") == 0 && i + 1 < argc) {
            codeCacheBuild.workers.push_back({argv[++i], {}, false});
        } else if (strcmp(argv[i], "--code-cache-jobs") == 0 && i + 1 < argc) {
            const int n = atoi(argv[++i]);
            if (n > 0) codeCacheBuild.jobs = static_cast<size_t>(n);
        } else if (strcmp(argv[i], "--aot") == 0 && i + 1 < argc) {
            aotRunDir = argv[++i];
        } else if (strncmp(argv[i], "--remote-debugging-port=", 24) == 0) {
            if (!hooks.requestDevTools || !hooks.serveDevTools || !hooks.runForDevTools) {
                fprintf(stderr, "Error: %s takes no --remote-debugging-port\n", hooks.programName.c_str());
                return 1;
            }
            if (!hooks.requestDevTools(argv[i] + 24)) {
                fprintf(stderr, "Error: --remote-debugging-port takes a port from 0 to 65535, not '%s'\n", argv[i] + 24);
                return 1;
            }
            devTools = true;
        } else if (strcmp(argv[i], "--remote-debugging-pipe") == 0) {
            if (!hooks.requestDevToolsPipe || !hooks.serveDevTools || !hooks.runForDevTools ||
                !hooks.requestDevToolsPipe()) {
                fprintf(stderr, "Error: --remote-debugging-pipe is for a program that starts %s with file descriptors "
                                "3 and 4 for it, as Playwright does\n", hooks.programName.c_str());
                return 1;
            }
            devTools = true;
        } else if (strcmp(argv[i], "--grant") == 0 && i + 1 < argc) {
            // What this run's host grants the app outright (tests, development).
            appendGrantList(argv[++i], hostGrants);
        } else if (strncmp(argv[i], "--grant=", 8) == 0) {
            appendGrantList(argv[i] + 8, hostGrants);
        } else if (asBrowser && strncmp(argv[i], "--app=", 6) == 0) {
            appDir = argv[i] + 6;
        } else if (asBrowser && strncmp(argv[i], "--window-size=", 14) == 0) {
            int w = 0, h = 0;
            if (std::sscanf(argv[i] + 14, "%d,%d", &w, &h) == 2 && w > 0 && h > 0) {
                width = w;
                height = h;
            }
        } else if (asBrowser && (argv[i][0] == '-' || strcmp(argv[i], "about:blank") == 0)) {
            // Chrome's own, which its launchers always pass.
        } else if (appDir.empty()) {
            appDir = argv[i];
        } else if (scriptPath.empty() && argv[i][0] != '-') {
            scriptPath = argv[i];
        } else {
            scriptArgs.push_back(argv[i]);
        }
    }

    if (appDir.empty() && asBrowser) {
        // A folder that is an app, and never one of a program's own scripts.
        std::error_code ec;
        if (!std::filesystem::exists("bro.json", ec) && !std::filesystem::exists("index.html", ec)) {
            fprintf(stderr, "Error: no app: pass --app=<directory> (Playwright's launch takes it in `args`), or start "
                            "%s in the app's directory\n", hooks.programName.c_str());
            return 1;
        }
        appDir = absolutize(".");
    }
    if (appDir.empty()) {
        fprintf(stderr, "Error: no app directory specified\n");
        return 1;
    }
    const bool profiling = !profile.outputs.empty() || !profile.against.empty();
    if (profiling && !(hooks.startProfile && hooks.attachProfile && hooks.finishProfile)) {
        fprintf(stderr, "Error: %s takes no --profile\n", hooks.programName.c_str());
        return 1;
    }
    profile.label = appDir + (scriptPath.empty() ? "" : " " + scriptPath);
    uint64_t seed = 0;
    if (seedText.empty()) {
        seed = std::random_device{}();
    } else {
        const auto [end, bad] = std::from_chars(seedText.data(), seedText.data() + seedText.size(), seed);
        if (bad != std::errc() || end != seedText.data() + seedText.size()) {
            fprintf(stderr, "Error: --seed takes a whole number, not '%s'\n", seedText.c_str());
            return 1;
        }
    }
    double dateMs = 0.0;
    if (!dateText.empty() && !parseRunDate(dateText, dateMs)) {
        fprintf(stderr, "Error: --date takes 2026-12-31, or 2026-12-31T23:59:50 with an optional Z, not '%s'\n",
                dateText.c_str());
        return 1;
    }
    if (!hostRuntimeBridgeRegistered()) {
        fprintf(stderr, "Fatal: %s was linked without bro's JavaScript host (bro_bronze_host's "
                        "registerHostRuntimeBridge), so no script could run\n", hooks.programName.c_str());
        return 1;
    }

    {
        auto fileExists = [](const std::string& p) {
            std::ifstream f(p);
            return f.good();
        };
        if (!fileExists(appDir) && !fileExists(appDir + "/bro.json") && !fileExists(appDir + "/index.html")) {
            std::string candidate = "src/bronze_host/" + appDir;
            if (fileExists(candidate) || fileExists(candidate + "/bro.json") || fileExists(candidate + "/index.html")) {
                appDir = candidate;
            } else if (isValidAppId(appDir)) {
                // An installed app's id (docs/apps.md).
                std::string installed = findInstalledApp(appDir);
                if (!installed.empty()) appDir = installed;
            }
        }
        // Nothing there at all: say so, before a GPU or a realm is started
        // for an app that cannot load.
        std::error_code ec;
        if (!std::filesystem::exists(std::filesystem::path(std::u8string(appDir.begin(), appDir.end())), ec)) {
            fprintf(stderr, "%s: no app directory or bro.json at '%s'\n", hooks.programName.c_str(),
                    appDir.c_str());
            return 1;
        }
    }

    hostRuntimeBridge().setScriptArgs(scriptArgs);
    hostRuntimeBridge().setScriptLogPath(scriptLogPath);
    hostRuntimeBridge().seedRandom(seed);
    if (!dateText.empty()) hostRuntimeBridge().startDateAt(dateMs);
    if (seedText.empty()) LOG_INFO("random seed %llu (--seed gives this run's numbers again)", static_cast<unsigned long long>(seed));
    hostRuntimeBridge().clearTestFailure();

    int exitCode = 0;
    bool workerLeft = false;  // in a native call: Engine::workerLeftRunning

    try {
        bro::engine::EngineConfig config;
        std::string settingsDir = bro::util::executableDir();
        // A run keeps settings of its own, deleted at exit: a test that sets
        // or resets them never touches what the user set for windowed bro
        // (which keeps them beside the same executable), nor another run's.
        {
            std::error_code ec;
            const auto tmp = std::filesystem::temp_directory_path(ec);
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            const auto p = tmp / ("bro_headless_settings_" + std::to_string(stamp) + ".json");
            const std::u8string u = p.u8string();
            config.settingsPath.assign(u.begin(), u.end());
            headlessSettingsPath() = config.settingsPath;
            const std::u8string su =
                (tmp / ("bro_headless_shared_settings_" + std::to_string(stamp) + ".json")).u8string();
            config.sharedSettingsPath.assign(su.begin(), su.end());
            headlessSharedSettingsPath() = config.sharedSettingsPath;
            // BRO_SETTINGS_FILE: the app's settings in that file instead, kept
            // at exit, for a test of what one run leaves the next.
            if (const char* keep = std::getenv("BRO_SETTINGS_FILE"); keep && *keep) {
                config.settingsPath = keep;
                headlessSettingsPath().clear();
            }
        }

#ifdef _WIN32
        _putenv_s("BRO_EXE_DIR", settingsDir.c_str());
#else
        setenv("BRO_EXE_DIR", settingsDir.c_str(), 1);
#endif

        // The same resolution as bro (launcher.cpp): an app directory, a
        // project (its default_app, then that app's own bro.json for its
        // identity and permissions), a bro.json, or an installed app's id.
        if (!bro::engine::resolveLaunchTarget(appDir, config)) {
            // Neither bro.json nor index.html: headless still runs a script
            // against the directory, in the project it lies in.
            config.appDir = appDir;
            config.projectRoot = findAncestorProjectRoot(config.appDir);
            if (config.projectRoot.empty()) config.projectRoot = inheritedProjectRoot(config.appDir);
            applyProjectDirNames(config.projectRoot, config);
        }

        config.appDir = absolutize(config.appDir);
        if (!config.projectRoot.empty()) config.projectRoot = absolutize(config.projectRoot);
        std::string exeDirPath = bro::util::executableDir();
#ifdef _WIN32
        _putenv_s("BRO_APP_DIR", config.appDir.c_str());
        _putenv_s("BRO_PROJECT_ROOT", config.projectRoot.c_str());
        _putenv_s("BRO_EXE_DIR", exeDirPath.c_str());
#else
        setenv("BRO_APP_DIR", config.appDir.c_str(), 1);
        if (!config.projectRoot.empty()) setenv("BRO_PROJECT_ROOT", config.projectRoot.c_str(), 1);
        else unsetenv("BRO_PROJECT_ROOT");
        setenv("BRO_EXE_DIR", exeDirPath.c_str(), 1);
#endif

        // The app's identity and launch context (bro.app): its argv is what
        // follows `--` (the script's arguments, scriptArgs, are the same list).
        config.appArgs = scriptArgs;
        finalizeAppIdentity(config);
        // Which app this is, for a notification click delivered here
        // (routeNotificationResponse); headless installs no desktop hooks.
        bro::platform::desktop::setHeadless(true);
        bro::platform::desktop::initNotificationActivation(config.appId, "", config.appDir, false);
        if (claimInstance && config.manifest.singleInstance &&
            claimSingleInstance(config, launchNotification) == InstanceClaim::HandedOff) {
            fprintf(stderr, "%s: handed off to the running instance of %s\n",
                    hooks.programName.c_str(), config.appId.c_str());
            return 0;
        }

        config.displayMode = bro::engine::DisplayMode::Headless;
        config.realAudio = realAudio;
        config.noGpu = noGpu || !aotBuildDir.empty() || !codeCacheBuild.outDir.empty();
        config.graphics.width = width;
        config.graphics.height = height;
        config.deviceScaleFactor = deviceScale;
        config.showSplash = (cliSplash == 1);
        config.installHostBindings = hooks.installHostBindings;
        config.installHostRootApis = hooks.installHostRootApis;
        config.installWorkerHostBindings = hooks.installWorkerHostBindings;
        config.onDropCompartment = hooks.onDropCompartment;
        config.onShutdownForReload = hooks.onShutdownForReload;
        config.endsWithProcess = true;
        config.aotBuildDir = aotBuildDir;
        config.codeCacheBuild = codeCacheBuild;
        if (!aotRunDir.empty()) {
            std::ifstream summary(aotRunDir + "/aot.txt");
            if (!summary.good()) {
                fprintf(stderr, "Error: --aot %s: no aot.txt there (make it with --aot-build)\n", aotRunDir.c_str());
                return 1;
            }
            config.aotDir = aotRunDir;
            config.aotRequired = true;
        }
        config.hostGrants = hooks.hostGrants;
        config.hostGrants.insert(config.hostGrants.end(), hostGrants.begin(), hostGrants.end());
        if (!hooks.enabledPacks.empty()) config.enabledPacks = hooks.enabledPacks;
        if (!aotBuildDir.empty() || !codeCacheBuild.outDir.empty()) config.showSplash = false;

        if (profiling && !hooks.startProfile(profile)) return 1;
        // process.exit() leaves from inside the script, by the CRT's exit: what
        // samples this thread has to end first, or it runs on into statics that
        // are gone.
        brokit::api::setProcessExitHook([&hooks, profiling](int code) {
            brokit::api::setProcessExitHook(nullptr);
            if (profiling) hooks.finishProfile();
            removeRunSettings();
            if (hooks.beforeExit) hooks.beforeExit();
            std::exit(code);
        });
        if (hooks.beforeEngine) hooks.beforeEngine();

        std::unique_ptr<bro::engine::Engine> engine = std::make_unique<bro::engine::Engine>(config);
        if (profiling) hooks.attachProfile(*engine);
        engine->run();

        // --aot-build: the engine's page load compiled the units instead of
        // running them (bronze_host/app_aot.h). Nothing else is to happen in
        // this realm, so the run ends here, with the build's verdict.
        if (!aotBuildDir.empty() || !codeCacheBuild.outDir.empty()) {
            int status = (hostRuntimeBridge().hasTestFailure() || engine->hasTestFailure()) ? 1 : 0;
            if (profiling && !hooks.finishProfile()) status = 1;
            engine.reset();
            if (hooks.beforeExit) hooks.beforeExit();
            fflush(stdout);
            fflush(stderr);
            _exit(status);
        }

        if (hooks.afterEngine) hooks.afterEngine(*engine);

        auto drainAppReloads = [&]() {
            for (int i = 0; i < 8 && engine->processPendingAppReload(); ++i) {}
        };
        drainAppReloads();

        // The page's first frame: lay it out before the test script
        // compiles, as a window shows it before anything else happens.
        // This is the frame bro.app.startup.firstFrameMs (and the log's
        // "first frame N ms after start") measures, so a launch's cost reads
        // the same headless as windowed and owes nothing to the test script.
        engine->flush();
        // Headless runs no between-frames slot, where a window starts the
        // collector's helper threads: they start here, after the boot and
        // before the script, so its first parallel collection does not
        // create them in its pause. A page without scripts has no realm
        // yet; then they start once the script's is installed, below.
        hostRuntimeBridge().hostStartGcHelpers();

        if (hostRuntimeBridge().hasTestFailure() || engine->hasTestFailure()) {
            exitCode = 1;
        }

        if (devTools) {
            if (!hooks.serveDevTools(*engine)) exitCode = 1;
            else if (scriptPath.empty() && inlineExprs.empty() && pdfPath.empty()) hooks.runForDevTools(*engine);
        }

        // The control eval (bro-ctl eval): the completion value comes back
        // as text — a string as itself, anything else as JSON — and a
        // promise is awaited, played out on virtual time. It prints on
        // stdout when it is asked for; a throw or rejection prints its stack
        // on stderr.
        auto evaluate = [&](const std::string& code, const char* option, bool printed) {
            // A page without scripts has no realm yet, and the eval command
            // registers with it.
            if (!hostRuntimeBridge().isWebHostGlobalsInstalled()) {
                hostRuntimeBridge().installWebHostGlobals(*engine);
            }
            struct EvalState {
                bool done = false;
                bool ok = false;
                std::string payload;
            };
            auto evalState = std::make_shared<EvalState>();
            engine->control().dispatch({"eval", code}, [evalState](bool o, std::string p) {
                evalState->ok = o;
                evalState->payload = std::move(p);
                evalState->done = true;
            });
            for (int step = 0; !evalState->done && step < 1000 && !bro::util::interrupted(); ++step) {
                engine->advanceTime(16);
            }
            engine->flush();
            drainAppReloads();
            if (!evalState->done) {
                std::cerr << option << ": the result did not settle\n";
                exitCode = 1;
            } else if (!evalState->ok) {
                std::cerr << evalState->payload << "\n";
                exitCode = 1;
            } else if (printed && evalState->payload != "undefined") {
                std::cout << evalState->payload << std::endl;
            }
            if (hostRuntimeBridge().hasTestFailure() || engine->hasTestFailure()) {
                exitCode = 1;
            }
        };

        if (!inlineExprs.empty()) {
            std::ostringstream oss;
            for (size_t i = 0; i < inlineExprs.size(); ++i) {
                if (i > 0) oss << ";\n";
                oss << inlineExprs[i];
            }
            evaluate(oss.str(), "-e", true);
        }

        if (!scriptPath.empty()) {
            if (!hostRuntimeBridge().isWebHostGlobalsInstalled()) {
                hostRuntimeBridge().installWebHostGlobals(*engine);
            }
            hostRuntimeBridge().hostStartGcHelpers();
            engine->setDriverScriptRunning(true);
            bool ok = hostRuntimeBridge().evalScriptFile(*engine, scriptPath);
            engine->setDriverScriptRunning(false);
            drainAppReloads();
            if (!ok || hostRuntimeBridge().hasTestFailure() || engine->hasTestFailure()) {
                exitCode = 1;
            }
        }

        if (!pdfPath.empty())
            evaluate("writeFile(" + bro::util::jsonQuote(pdfPath) + ", bro.pdf.print(document))", "--pdf", false);

        if (profiling && !hooks.finishProfile()) exitCode = 1;
        engine->shutdown();
        workerLeft = engine->workerLeftRunning();
        if (workerLeft) (void)engine.release();
        else engine.reset();

        // A skipped run that did not also fail is neither a pass nor a fail.
        if (exitCode == 0 && hostRuntimeBridge().wasTestSkipped()) exitCode = 77;
    } catch (const std::exception& e) {
        LOG_ERROR("Fatal: %s", e.what());
        exitCode = 1;
        if (profiling) hooks.finishProfile();  // what led up to it
    }

    // A Vulkan validation error (BRO_VK_VALIDATION=1) fails the run, the
    // device teardown included; known ones (BRO_VK_VALIDATION_KNOWN) are only
    // counted.
    if (const uint32_t known = bro::render::vulkanKnownValidationErrorCount())
        fprintf(stderr, "Vulkan validation: %u known error(s) (BRO_VK_VALIDATION_KNOWN)\n", known);
    if (const uint32_t errors = bro::render::vulkanValidationErrorCount()) {
        fprintf(stderr, "Vulkan validation: %u error(s)\n", errors);
        exitCode = 1;
    }

    if (seedText.empty() && exitCode != 0 && exitCode != 77)
        fprintf(stderr, "This run's random seed was %llu: --seed %llu gives the same numbers again\n",
                static_cast<unsigned long long>(seed), static_cast<unsigned long long>(seed));

    // _exit skips every destructor: the single-instance socket goes by hand.
    releaseSingleInstance();
    removeRunSettings();
    if (hooks.beforeExit) hooks.beforeExit();
    if (workerLeft) bro::util::leaveProcess(exitCode);
    _exit(exitCode);
}

} // namespace bro::engine
