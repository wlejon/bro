#pragma once

#include "engine/engine.h"
#include <string>

namespace bro::engine {

/// Parse a bro.json file into an EngineConfig. Recognized keys:
///   App manifest:  app, title, width, height, vsync, resizable, splash,
///                  maxFps, scrollSpeed, doubleClickThreshold,
///                  doubleClickDistance, borderless, alwaysOnTop,
///                  transparent, clickThrough,
///                  minWidth, minHeight, maxWidth, maxHeight,
///                  windowX, windowY, display
///   Project root:  default_app, lib, system
///
/// Returns false if the file can't be opened. Sets `*outIsProjectManifest`
/// (when supplied) to true if any of the project-root keys was present —
/// callers use this to decide whether the bro.json's directory is a project
/// root or just an app dir with a manifest.
bool parseConfig(const std::string& path,
                 EngineConfig& config,
                 bool* outIsProjectManifest = nullptr);

/// Walk upward from `appDir` looking for the nearest ancestor directory whose
/// own bro.json is a project manifest (has default_app/lib/system keys).
/// Returns that ancestor's path, or "" if none is found within a few levels.
///
/// Covers launching an app by passing its own directory directly (e.g.
/// `bro-headless ../broworkshop/games/fps`) when that app's own bro.json
/// carries no project keys itself and BRO_PROJECT_ROOT isn't preset — without
/// this, apps that import shared `/lib/*` modules only work when spawned by
/// a parent bro process that already resolved the project root.
///
/// The walk starts from the app's real path, so an app reached through a
/// symlink (`bro --install --link`) still finds the project it lives in.
std::string findAncestorProjectRoot(const std::string& appDir);

/// The project root a parent bro process published (BRO_PROJECT_ROOT), when
/// `appDir` lies inside it; else "". The variable is inherited by everything
/// the parent starts, a terminal's shells included, so an app elsewhere must
/// not take another project's /lib.
std::string inheritedProjectRoot(const std::string& appDir);

/// Take a project root's `lib` and `system` directory names from its
/// bro.json into `config` (defaults "lib" / "system"). For a root found by
/// walking up or inherited from BRO_PROJECT_ROOT, whose manifest was not the
/// one launched.
void applyProjectDirNames(const std::string& projectRoot, EngineConfig& config);

/// The directory a project root mounts at /lib (its manifest's `lib`, default
/// "lib"), or "" when there is no such directory.
std::string projectLibDir(const std::string& projectRoot);

/// Resolve /lib, /system, /std, /app, and bro.json `mounts` into `mounts`,
/// appending only trusted roots (inside appDir, projectRoot, or a non-dot
/// sibling outside $HOME) to `trustedReadRoots`.
void populateAssetMounts(const EngineConfig& config, util::AssetMounts& mounts,
                         std::vector<std::string>& trustedReadRoots);

} // namespace bro::engine
