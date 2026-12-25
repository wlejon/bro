#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

class Engine;

/// What --profile and the options beside it asked for (docs/headless.md).
struct HeadlessProfile {
    std::vector<std::string> outputs;  // --profile, each file by its name's end
    uint32_t hz = 1000;
    std::string threads = "all";
    std::string against;  // an earlier profile to compare with
    std::string label;    // the app and the script
};

struct HeadlessHooks {
    std::function<void()> beforeEngine;

    /// --profile: starts sampling, before the Engine is made (false ends the
    /// run); is given the Engine once there is one; and ends the profile and
    /// writes it, while the Engine still stands (false fails the run). Unset
    /// in a host without the profiler: --profile is then an error.
    std::function<bool(const HeadlessProfile&)> startProfile;
    std::function<void(Engine&)> attachProfile;
    std::function<bool()> finishProfile;
    /// --profile-compare <before> <after>: prints what changed. The exit code.
    std::function<int(const std::string& before, const std::string& after)> compareProfiles;

    /// --remote-debugging-port=<port> (docs/devtools-protocol.md): takes the
    /// port, before the Engine is made (false: it is none); serves on it once
    /// the page is up (false ends the run); and, for a run with no script,
    /// keeps the page running until it is closed. Unset: the option is an error.
    std::function<bool(const std::string& port)> requestDevTools;
    /// --remote-debugging-pipe: the same over the pipe the process was started
    /// with (false: there is none), alone or beside a port.
    std::function<bool()> requestDevToolsPipe;
    std::function<bool(Engine&)> serveDevTools;
    std::function<void(Engine&)> runForDevTools;

    /// Run once the Engine is up and its first run() has returned — virtual
    /// time rebased, the app's document laid out — and before the headless
    /// globals go in or any script evaluates: the seam a host with native
    /// logic of its own starts it at, where a page's own JS already is by
    /// this point (finished, with its first frame scheduled). The driver
    /// script that follows then steps a running app rather than starting one.
    std::function<void(Engine&)> afterEngine;

    /// Host bindings to register when bronze web host globals are installed.
    std::function<void(Engine&)> installHostBindings;

    /// Host-extension APIs mounted onto `bro` inside installBroRoots before permission gating.
    std::function<void(Engine&)> installHostRootApis;

    /// Per-thread host bindings for each Worker (EngineConfig::installWorkerHostBindings).
    std::function<void()> installWorkerHostBindings;

    /// Called when a child compartment is destroyed.
    std::function<void(uint64_t)> onDropCompartment;

    /// Called during hot-reload beside shutdownPackApisForReload().
    std::function<void()> onShutdownForReload;

    /// Run after the Engine is destroyed and immediately before `_exit()`.
    ///
    /// The driver leaves through `_exit()`, which skips `atexit` handlers and
    /// static destruction on purpose (see the teardown comment in
    /// headless_driver.cpp). Anything a host wants reported at the end of a
    /// run — a profile table, a leak census — has to be called here rather
    /// than registered with the CRT, because the CRT never gets the chance.
    std::function<void()> beforeExit;

    /// Capabilities this host executable grants its app outright, before any
    /// `--grant` (docs/apps.md, Permissions): a shell's own headless driver
    /// grants its UI what the windowed shell does. Empty for bro-headless.
    std::vector<std::string> hostGrants;

    /// Optional allowlist of runtime capability packs (forwarded to
    /// EngineConfig::enabledPacks). Empty enables all installed packs unless
    /// bro.json specifies `"packs"`.
    std::vector<std::string> enabledPacks;

    /// Name used in usage text and diagnostics.
    std::string programName = "bro-headless";

    /// One-line summary shown at the top of --help.
    std::string tagline = "headless mode for bro";
};

/// The headless driver: argument parsing, engine construction, script/REPL
/// evaluation and teardown. Returns the process exit code.
int runHeadless(int argc, char* argv[], const HeadlessHooks& hooks = {});

} // namespace bro::engine
