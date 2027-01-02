#pragma once

#include "bronze_host/eval.h"
#include "bronze_host/eval_js_scan.h"
#include "embed/embed.h"
#include "eval/eval.h"
#include "util/asset_mounts.h"

#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace bro::engine {
class Engine;
}

namespace bro::bronze_host {

/// Drops every in-process program's queued background compiles (tier-ups
/// and OSR entries) and waits out the running ones, so none is still
/// compiling while the engine tears down.
void stopBackgroundCompiles();

/// Points `opts` at the on-disk code cache (docs/code-cache.md): the per-user
/// cache directory, or BRO_CODE_CACHE_DIR; nothing when BRO_CODE_CACHE=0.
void applyCodeCacheOptions(bronze::eval::EvalOptions& opts);

/// The path the realm's module registry has the module file `filename` under.
std::string registryKey(const std::string& filename);

/// Runs a CommonJS module for brokit's require() (brokit::api::
/// setRequireEvaluator): `code` is the module's envelope, `file` its path. The
/// compile is in process and goes through the code cache, on the calling
/// thread (page or worker), so a launch of an unchanged app finds every
/// required module compiled. brokit's own fallback builds each module into a
/// native library on every launch, about half a second a module.
bronze::embed::CallResult evalRequireModule(const std::string& code, const std::string& file);

/// The compile-and-run behind evalScriptJit: what the program produced — its
/// completion value, or what it threw — with nothing logged and no failure
/// latched. This is what a caller that has its own use for the outcome wants:
/// the `eval()` hook returns the value or rethrows, and must not fail the run
/// on a throw the script is about to catch. `moduleHandleOut`, when set,
/// brackets the run as a module load the host can later unload (bronze
/// EvalOptions::moduleHandleOut). `moduleFile` says `code` is the text of the
/// module FILE `filename` (a `<script type="module" src>`): that instance is
/// published under the file's path, so a driver script's `import` of it binds
/// the page's instance instead of running the file again (bronze
/// EvalOptions::publishEntry). `goal`: how the top level binds.
/// `keepFunctions`: the text loads something that stays (a module, a script's
/// file), so a program that defines functions is kept for the life of the
/// process and compiled callers enter them directly (bronze
/// EvalOptions::livesWithFunctions); a call through the runtime costs a small
/// function several times its own work.
bronze::embed::CallResult evalScriptJitResult(engine::Engine& engine, const std::string& code,
                                              const std::string& filename = {},
                                              bronze::embed::ModuleHandle* moduleHandleOut = nullptr,
                                              bool moduleFile = false, ScriptGoal goal = ScriptGoal::Unit,
                                              bool allowAot = true, bool keepFunctions = false);

/// An event handler content attribute's function, `function name(params)
/// { body }` with `scopes`, the outermost first, as its scope chain inside
/// the realm's globals; or the SyntaxError, thrown. A text is compiled once a
/// compartment and bound to each element's scopes, so equal handlers on many
/// elements are one program.
bronze::embed::CallResult bindHandlerFunction(engine::Engine& engine, const std::string& name,
                                              std::string_view params, std::string_view body,
                                              std::span<const bronze::embed::Persistent> scopes);
/// How many handler texts are compiled (`__host.handlerTexts()`).
size_t compiledHandlerTexts();

/// Answers an `import()` the compiler could not read, on the page or in a
/// worker: a promise of the namespace of `specifier` as the module at
/// `referrerUrl` would import it, with the import attribute `type` where
/// `attributeType` is not empty. `mounts`: this realm's mount prefixes, or
/// null. `run` compiles and runs the unit that imports it (its text, and the
/// name it resolves from) with this realm's options.
/// Formats the synthetic wrapper code and stand-in filename used by
/// `answerDynamicImport` and the offline code-cache builder so both always
/// produce identical keys.
void makeDynamicImportUnit(const std::string& referrer, const std::string& specifier,
                           const std::string& attributeType, std::string& outCode, std::string& outStandIn);

using ImportUnitRunner = std::function<bronze::embed::CallResult(const std::string& code, const std::string& standIn)>;
bronze::Value answerDynamicImport(bronze::Value specifier, const std::string& referrerUrl, const std::string& attributeType,
                                  const util::AssetMounts* mounts, const ImportUnitRunner& run);

/// Reload an ES module file in place inside the current compartment's realm:
/// invalidates its entry in bronze's module registry, compiles and evaluates
/// the updated file via JIT (bypassing any prior AOT image), retires any
/// previously reloaded handle for that module path, and returns its new
/// module namespace object.
bronze::Value reloadModuleInPlace(engine::Engine& engine, const std::string& rawPath);
void clearReloadedModulesForRealm(bronze::embed::Realm* realm);
void clearAllReloadedModules();

/// Starts compiling the page's first script on another thread, ahead of its
/// run: the realm's host globals are installed here (on this, the page
/// thread) and the compile's inputs captured, so the compile itself needs
/// nothing from this thread. The engine calls it while the GPU comes up; the
/// evalAppScript that later runs exactly this script (same text, name,
/// module-ness and goal) takes the compiled program instead of compiling
/// again, waiting for the rest of the compile if it is still going. Only one
/// at a time; false (nothing started) when JIT evaluation is off or `code` is
/// empty.
bool startAppScriptCompile(engine::Engine& engine, const std::string& code, const std::string& filename,
                           bool moduleFile, ScriptGoal goal);

/// The options a script of the page (or a string evaluated as one) compiles
/// and runs with, and the text compiled for it (a script with a top-level
/// `await` and no `import` becomes an async IIFE). Shared with the
/// ahead-of-time build (app_aot.h), whose modules must be exactly the program
/// this compile would build. Host globals must be installed: the list is read
/// off them. `goal` sets bronze's classicScript (and, for the joined unit, its
/// marker), which the code cache's key and an ahead-of-time record both hold.
bronze::eval::EvalOptions scriptEvalOptions(engine::Engine& engine, const std::string& filename, bool moduleFile,
                                            ScriptGoal goal);
std::string scriptExecCode(const std::string& code, const std::string& filename);

/// Waits out and drops a compile startAppScriptCompile began that no run took.
void discardAppScriptCompile();

/// Evaluates JavaScript code in-memory using the Brass JIT engine without disk files.
/// Returns true on success, false on failure (and logs error / sets test failure).
bool evalScriptJit(engine::Engine& engine, const std::string& code, const std::string& filename = {},
                   bronze::embed::ModuleHandle* moduleHandleOut = nullptr,
                   bool moduleFile = false, ScriptGoal goal = ScriptGoal::Unit);

/// Evaluates a JavaScript file in-memory using the Brass JIT engine without disk files.
/// Returns true on success, false on failure (and logs error / sets test failure).
bool evalScriptFileJit(engine::Engine& engine, const std::string& filePath);

/// A script with top-level `await`, rewritten as an async IIFE bronze can
/// compile. Its `.catch` reports the rejection as TEXT — `stack` when set,
/// else `Name: message` — and fails the run through `assert`: an error
/// object handed to `console.error` prints as "[object]" and names nothing.
/// Shared by the JIT and AOT paths so the two report a failure identically.
/// `filename` names the script in that report; bronze records no source
/// position on an Error, so the file is the location the report can give.
std::string wrapAsyncIife(const std::string& code, const std::string& filename = {});

/// Whether `code` has a top-level `await` (function depth 0, outside comments,
/// strings, template literals, regexes, and nested function/arrow/method/class
/// bodies).
bool hasAwaitStmt(const std::string& code);

/// Whether `code` has a top-level ES module `import` or `export` declaration
/// (outside comments/strings/templates/regexes, excluding dynamic `import(...)`
/// calls and `import.meta`).
bool hasImportStmt(const std::string& code);

} // namespace bro::bronze_host

