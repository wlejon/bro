#pragma once

// Compile-only offline code-cache builder (`--build-code-cache <dir>`).
//
// Populates `<dir>` (for example `<app>/.code/`) with every unit's
// `<key>.bzc` and `<key>.mod.{so,dylib,dll}` using the exact same keys as a
// real launch by `bro`, without running any app script, opening a window, or
// initializing the GPU.

#include "engine/engine.h"
#include "engine/engine_config.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

/// Whether runtime unit recording is enabled (`BRO_CODE_CACHE_RECORD_UNITS`
/// set, or code caching active for the given app directory).
bool codeCacheUnitRecordingEnabled(const std::string& appDir);

/// Records a runtime-path `import()` unit observed during an app run (no-op
/// unless `BRO_CODE_CACHE_RECORD_UNITS` is set or code caching is active for
/// an app directory). Thread-safe and deduplicated in memory.
void recordCodeCacheImport(const std::string& appDir, const std::string& referrer,
                           const std::string& specifier, const std::string& attributeType,
                           const std::vector<std::string>& runningModules);

/// Records a Worker unit observed during an app run. Thread-safe and
/// deduplicated in memory.
void recordCodeCacheWorker(const std::string& appDir, const std::string& scriptPath,
                           const std::string& basePath, bool moduleScript);

/// Compiles page script units, runtime-path `import()` units, and module/classic
/// Workers (auto-discovered via static scan plus explicit/recorded lists) into
/// `cfg.outDir`. Returns true when at least one unit was processed and zero failed.
bool buildAppCodeCache(engine::Engine& engine,
                       const std::vector<engine::Engine::PageScriptUnit>& units,
                       const engine::CodeCacheBuildConfig& cfg);

}  // namespace bro::bronze_host
