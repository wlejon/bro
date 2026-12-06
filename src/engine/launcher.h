#pragma once

#include "engine/engine.h"

#include <string>

namespace bro::engine {

/// Launch plumbing shared by every executable that boots a bro Engine.
///
/// Resolving "what did the user point me at" is not trivial — a target can be
/// an app directory, a project directory, or a bro.json of either kind, and
/// the answer decides where /lib, /system, /std and /app mount. bro.exe,
/// bro-headless and bro-server each grew their own copy of the surrounding
/// helpers, and a host application that links bro_engine (ffmpeg-bro does)
/// would have had to grow a fourth. This is that logic, once.
///
/// What stays in each main() is only what genuinely differs: windowed run
/// loop vs headless script driver vs server tick loop.

/// Turn a possibly-relative path into an absolute one. Returns the input
/// unchanged when it cannot be resolved (e.g. it does not exist yet).
std::string absolutePath(const std::string& path);

/// Resolve the positional launch argument into `config.appDir` and
/// `config.projectRoot`, parsing whichever bro.json applies.
///
/// `target` may be empty, in which case util::resourceDir() (the executable's
/// own directory, or a macOS bundle's Contents/Resources) is probed for a bro.json, an index.html, or the bundled project manager —
/// the behaviour of running `bro` with no arguments.
///
/// Returns false when no app could be located, which the caller should treat
/// as a usage error.
bool resolveLaunchTarget(const std::string& target, EngineConfig& config);

/// Publish the resolved locations to the environment: BRO_EXE_DIR,
/// BRO_APP_DIR and BRO_PROJECT_ROOT. JS reads these through process.env, and
/// child bro processes inherit them so a launcher's children land in the same
/// project. Call after resolveLaunchTarget; it also absolutises the paths in
/// `config` in place, and settles the app's identity (finalizeAppIdentity in
/// app_runtime.h: config.appId, BRO_APP_ID, bro.app). Set config.appArgs and
/// config.launchCwd first.
void publishLaunchEnv(EngineConfig& config);

/// `bro --install` and friends (docs/apps.md): install, link, uninstall and
/// list folder apps, and write their FreeDesktop desktop entries. `args` is
/// the command line after the program name. Returns the process exit status,
/// or -1 when `args` is not an app-management command.
int runAppCommand(const std::vector<std::string>& args, const std::string& defaultExecPath = {});

/// `bro --permissions [<id|dir>]`, `--grant-app <id|dir> <cap>`,
/// `--revoke-app <id|dir> <cap>`, `--dev-mode on|off`: the grant store
/// (grant_store.h). runAppCommand hands these over; `args[0]` is the command.
int runPermissionsCommand(const std::vector<std::string>& args);

/// `bro --init <dir> [--template <name>]`, `--list-templates`, `--version`:
/// fast CLI scaffolding from system/skeletons/ (app_init.cpp).
int runInitCommand(const std::vector<std::string>& args);

} // namespace bro::engine
