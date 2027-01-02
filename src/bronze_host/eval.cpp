#include "bronze_host/eval.h"
#include "bronze_host/code_cache_build.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/eval_reads.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_list_proxy.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_trusted_types.h"

#include "api/api.h"  // brokit::api::RequireDirGuard
#include "embed/embed.h"
#include "eval/scoped_function.h"
#include "modules/modules.h"
#include "engine/engine.h"
#include "util/asset_mounts.h"
#include "util/crash_handler.h"
#include "util/storage_file.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

namespace {

struct EvalDynCache {
    std::unordered_map<std::string, ev::Persistent> dynFnCache;
};

EvalDynCache& evalDynCache() {
    return hostContext().slot<EvalDynCache>(HostSlot::Eval);
}

void cleanGlobalProp(const std::string& name) {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (gt.found && ev::isObject(gt.value)) {
        // Rooted: getProperty and fromUtf8 allocate, and the argument array
        // must not pair a pre-allocation globalThis with the new string.
        ev::Persistent global(gt.value);
        ev::GlobalValue reflectG = ev::globalValue("Reflect");
        if (reflectG.found && ev::isObject(reflectG.value)) {
            ev::Persistent reflect(reflectG.value);
            ev::Persistent delFn(ev::getProperty(reflect.get(), "deleteProperty"));
            if (ev::isFunction(delFn.get())) {
                ev::Persistent key(ev::fromUtf8(name));
                const Value dArgs[2] = { global.get(), key.get() };
                ev::call(delFn.get(), reflect.get(), std::span<const Value>(dArgs, 2));
                return;
            }
        }
        ev::setProperty(global.get(), name, ev::undefined());
    }
}

} // namespace

// Module roots for a compile that runs against `engine`'s app. Every engine
// mount (`/app`, `/lib`, `/system`, `/std`) becomes a root, so the compiler
// resolves `import "/lib/x.js"` exactly as the asset loader resolves
// `<script src="/lib/x.js">`. The compiling document's import map adds its
// entries ("three" -> a file, "three/addons/" -> a folder), for static and
// dynamic imports alike.
std::vector<bronze::modules::ModuleRoot> moduleRootsFor(const engine::Engine& engine) {
    std::vector<bronze::modules::ModuleRoot> roots;
    const Compartment* comp = currentCompartment();
    const bool appViewOverride = comp && comp->kind == CompartmentKind::AppView && !comp->appDir.empty();
    for (const auto& [prefix, target] : engine.assetMounts().mounts()) {
        if (appViewOverride && prefix == "/app") {
            roots.push_back({prefix, std::filesystem::path(comp->appDir)});
        } else {
            roots.push_back({prefix, std::filesystem::path(target)});
        }
    }
    const dom::Document* doc = currentHostDocument();
    const auto& importMap = doc && doc != engine.document() ? doc->importMap() : engine.pageImportMap();
    for (const auto& [specifier, target] : importMap) {
        roots.push_back({specifier, std::filesystem::path(target)});
    }
    return roots;
}

// Where script text handed to evalScript lives, as far as its own `./x.js`
// imports are concerned: the document it came from, or for `-e` text with no
// document, a file in the app dir.
std::string entryResolvesAsFor(const engine::Engine& engine, const std::string& filename) {
    std::error_code ec;
    if (!filename.empty()) return std::filesystem::absolute(filename, ec).string();
    if (!engine.appDir().empty()) {
        return (std::filesystem::absolute(engine.appDir(), ec) / "eval.js").string();
    }
    return {};
}

bool evalScript(engine::Engine& engine, const std::string& code, const std::string& filename, ScriptGoal goal) {
    HostEvalScope evalScope;
    return evalScriptJit(engine, code, filename, nullptr, false, goal);
}

bool evalAppScript(engine::Engine& engine, const std::string& code, const std::string& filename,
                   bool moduleFile, ScriptGoal goal) {
    ev::ModuleHandle handle = 0;
    // A module script file's require('./x') resolves against its own folder
    // while its top level runs (docs/brokit-api.js: the calling file's).
    // Classic scripts are one program named for the page, and use the app
    // directory brokit falls back to (host_brokit.cpp).
    std::optional<brokit::api::RequireDirGuard> requireDir;
    if (moduleFile) {
        const std::filesystem::path file(std::u8string(filename.begin(), filename.end()));
        requireDir.emplace(file.parent_path());
    }
    bool ok;
    {
        HostEvalScope evalScope;
        ok = evalScriptJit(engine, code, filename, &handle, moduleFile, goal);
    }
    // Recorded on failure too: a top level that threw halfway still
    // registered its spans, and they are still the reload's to retire.
    engine.addAppModuleHandle(handle);
    return ok;
}

bool evalSubDocScript(engine::Engine& engine, Compartment& comp, const std::string& code,
                      const std::string& filename, bool moduleFile, ScriptGoal goal) {
    ev::ModuleHandle handle = 0;
    std::optional<brokit::api::RequireDirGuard> requireDir;
    if (moduleFile) {
        const std::filesystem::path file(std::u8string(filename.begin(), filename.end()));
        requireDir.emplace(file.parent_path());
    }
    bool ok;
    {
        HostEvalScope evalScope;
        ok = evalScriptJit(engine, code, filename, &handle, moduleFile, goal);
    }
    if (handle != 0) comp.moduleHandles.push_back(handle);
    return ok;
}

namespace {
constexpr const char* kClassicScriptMarker = "__broClassicScript";
}  // namespace

const char* classicScriptMarkerName() { return kClassicScriptMarker; }

std::string classicScriptMarker(size_t index) {
    return std::string("globalThis.") + kClassicScriptMarker + "=" + std::to_string(index) + ";";
}

std::string classicScriptEventCall(const char* type) {
    return std::string("__broClassicScriptEvent(\"") + type + "\");";
}

void clearClassicScriptMarker() {
    cleanGlobalProp(kClassicScriptMarker);
}

int takeClassicScriptMarker() {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return -1;
    Value v = ev::getProperty(gt.value, kClassicScriptMarker);
    const int reached = ev::isUndefined(v) || ev::isObject(v) ? -1 : static_cast<int>(ev::toDouble(v));
    cleanGlobalProp(kClassicScriptMarker);
    return reached;
}

int currentClassicScript() {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return -1;
    Value v = ev::getProperty(gt.value, kClassicScriptMarker);
    return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : -1;
}

bool evalScriptFile(engine::Engine& engine, const std::string& filePath) {
    HostEvalScope evalScope;
    // The breadcrumb a crash report prints. The host cannot name the LINE a
    // faulted native call came from — the script is compiled and running as
    // machine code by then — but it can always name the file, and on a run
    // that drives five model surfaces in a loop that is most of the answer.
    util::setCrashContext("script " + filePath);
    return evalScriptFileJit(engine, filePath);
}

namespace {

const char* sourcePrefixFor(ev::DynamicFunctionKind kind) {
    switch (kind) {
        case ev::DynamicFunctionKind::Generator: return "(function* anonymous(";
        case ev::DynamicFunctionKind::Async: return "(async function anonymous(";
        case ev::DynamicFunctionKind::AsyncGenerator: return "(async function* anonymous(";
        default: return "(function anonymous(";
    }
}

bronze::Value dynamicFunction(ev::DynamicFunctionKind kind, std::span<const bronze::Value> args) {
    engine::Engine* activeEngine = hostContext().engine;
    if (!activeEngine) {
        return ev::throwError("new Function: no active engine available");
    }

    std::string params;
    std::string body;
    for (size_t i = 0; i < args.size(); ++i) {
        const bool last = (i + 1 == args.size());
        std::string text =
            ev::isUndefined(args[i]) ? std::string("undefined") : ev::toUtf8(args[i]);
        if (last) {
            body = std::move(text);
        } else {
            if (!params.empty()) params += ",";
            params += text;
        }
    }

    body = trustedCodeText(body, "Function");

    // Per compartment: a function is its realm's (it runs there whoever calls
    // it), so one compartment's compiled `new Function` is never another's.
    const std::string cacheKey = std::to_string(currentCompartmentId()) + "\n" +
                                 std::to_string(static_cast<int>(kind)) + "\n" + params + "\n" + body;
    auto& dynFnCache = evalDynCache().dynFnCache;
    auto it = dynFnCache.find(cacheKey);
    if (it != dynFnCache.end() && !ev::isUndefined(it->second.get())) {
        return it->second.get();
    }

    // One compile whose completion value is the function. What the compile
    // or the run threw (a SyntaxError for a bad body) is thrown to the caller
    // as that value, so it is catchable and leaves the page unharmed: through
    // evalScript, one bad body latched the page's failure flag, and every
    // later `new Function` in the page then failed as well.
    const std::string expr = std::string(sourcePrefixFor(kind)) + params + ") {\n" + body + "\n})";
    auto res = evalScriptJitResult(*activeEngine, expr, "<new Function>", nullptr, false, ScriptGoal::Module);
    if (res.thrown) return ev::throwValue(res.value);
    if (!ev::isFunction(res.value)) return ev::throwError("new Function: created function was not found");
    ev::Persistent& cached = dynFnCache[cacheKey];
    cached.set(res.value);
    return cached.get();
}

bronze::Value dynamicEval(bronze::Value source, const std::string& scope) {
    engine::Engine* activeEngine = hostContext().engine;
    if (!activeEngine) {
        return ev::throwError("eval: no active engine available");
    }
    const std::string code = trustedCodeText(ev::toUtf8(source), "eval");

    // Text that only reads globals and their members needs no compile, where
    // no name around the call could be meant instead.
    if (scope.empty() || scope.back() == ';') {
        if (const auto value = evalReads(code)) return *value;
    }

    // One compile of the text as written, in the scope of its caller. What it
    // threw is rethrown as the value it was, for the caller's catch.
    HostEvalScope evalScope;
    bronze::eval::EvalOptions opts = scriptEvalOptions(*activeEngine, "<eval>", false, ScriptGoal::Module);
    opts.evalCode = scope;
    const ev::CallResult res = bronze::eval::evalScript(code, opts);
    if (res.thrown) return ev::throwValue(res.value);
    return res.value;
}

// The importer's `import.meta.url` as a file path: a file: URL decoded
// (`file:///C:/x%20y/a.js` is C:/x y/a.js, `file:///home/a.js` /home/a.js),
// anything else as it is.
std::string referrerPath(const std::string& url) {
    std::string rest = url;
    if (rest.rfind("file://", 0) == 0) {
        rest = rest.substr(7);
        if (rest.size() >= 3 && rest[0] == '/' && std::isalpha(static_cast<unsigned char>(rest[1])) &&
            rest[2] == ':') {
            rest = rest.substr(1);
        }
    }
    std::string out;
    out.reserve(rest.size());
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '%' && i + 2 < rest.size() && std::isxdigit(static_cast<unsigned char>(rest[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(rest[i + 2]))) {
            out.push_back(static_cast<char>(std::stoi(rest.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(rest[i]);
        }
    }
    return out;
}

Value errorValue(const std::string& message) {
    ev::GlobalValue ctor = ev::globalValue("Error");
    if (!ctor.found) return ev::fromUtf8(message);
    ev::Persistent fn(ctor.value);
    ev::Persistent msg(ev::fromUtf8(message));
    const Value args[1] = {msg.get()};
    ev::CallResult made = ev::construct(fn.get(), std::span<const Value>(args, 1));
    return made.value;
}

// An `import()` whose specifier the compiler could not read (built at run
// time). It is answered as a static import of the same specifier written in
// the importer would be: a unit that imports the module's namespace,
// compiled to resolve as the importer does (its file, the app's mounts and
// import map), so a relative specifier resolves against the importer, and
// a module already loaded (the page's, an earlier import()) is the same
// instance and namespace rather than a second one. A file that is not there
// rejects with an Error; what the module's evaluation threw rejects with
// that value. The module is evaluated before import() returns; its promise
// settles as a job, as always.
Value dynamicImport(Value specifierValue, const std::string& referrerUrl, const std::string& attributeType) {
    engine::Engine* activeEngine = hostContext().engine;
    if (!activeEngine) {
        ev::Persistent promise(ev::createPromise());
        ev::Persistent err(errorValue("import(): no active engine available"));
        ev::rejectPromise(promise.get(), err.get());
        return promise.get();
    }
    // Root `specifierValue` across allocations and avoid double `toUtf8()` conversion.
    const ev::Persistent specRoot(specifierValue);
    std::string specStr;
    if (codeCacheUnitRecordingEnabled(activeEngine->appDir())) {
        specStr = ev::toUtf8(specRoot.get());
    }
    return answerDynamicImport(specRoot.get(), referrerUrl, attributeType, &activeEngine->assetMounts(),
                               [&](const std::string& code, const std::string& standIn) {
                                   if (codeCacheUnitRecordingEnabled(activeEngine->appDir())) {
                                       bronze::eval::EvalOptions probe;
                                       probe.moduleRegistry = true;
                                       probe.hostGlobals = {"-"};
                                       probe.nativeManifestJson = std::string();
                                       bronze::eval::captureThreadInputs(probe);
                                       recordCodeCacheImport(activeEngine->appDir(), referrerPath(referrerUrl),
                                                             specStr, attributeType, probe.runningModules);
                                   }
                                   return evalScriptJitResult(*activeEngine, code, standIn, nullptr, false,
                                                              ScriptGoal::Module, /*allowAot=*/true,
                                                              /*keepFunctions=*/true);
                               });
}

} // namespace

void makeDynamicImportUnit(const std::string& referrer, const std::string& specifier,
                           const std::string& attributeType, std::string& outCode, std::string& outStandIn) {
    const std::string with = attributeType.empty() ? "" : " with { type: " + util::jsonQuote(attributeType) + " }";
    outCode = "import * as __broDynamicImport from " + util::jsonQuote(specifier) + with + ";\n__broDynamicImport\n";
    outStandIn = referrer;
    if (!referrer.empty()) {
        std::string what = specifier;
        std::replace_if(what.begin(), what.end(), [](char c) { return c == '/' || c == '\\'; }, '|');
        outStandIn += " import() " + what;
    }
}

Value answerDynamicImport(Value specifierValue, const std::string& referrerUrl, const std::string& attributeType,
                          const util::AssetMounts* mounts, const ImportUnitRunner& run) {
    ev::Persistent promise(ev::createPromise());
    const std::string specifier = ev::toUtf8(specifierValue);
    const std::string referrer = referrerPath(referrerUrl);

    // A path the compiler would look for beside the importer (or an absolute /
    // file:// path): check read permission BEFORE probing the filesystem so
    // denied paths cannot act as an existence oracle or bypass the access gate.
    const bool relative = specifier.rfind("./", 0) == 0 || specifier.rfind("../", 0) == 0;
    const bool isFileUrl = specifier.rfind("file://", 0) == 0;
    std::filesystem::path resolvedTarget;
    bool hasFileTarget = false;
    if (isFileUrl) {
        std::string p = specifier.substr(7);
        if (const size_t cut = p.find_first_of("?#"); cut != std::string::npos) p.erase(cut);
        // Strip localhost authority if present: file://localhost/path -> /path
        if (p.rfind("localhost/", 0) == 0) p.erase(0, 9);
#ifdef _WIN32
        if (p.size() >= 3 && p[0] == '/' && std::isalpha(static_cast<unsigned char>(p[1])) && p[2] == ':')
            p.erase(0, 1);
#endif
        resolvedTarget = std::filesystem::path(std::u8string(p.begin(), p.end())).lexically_normal();
        hasFileTarget = true;
    } else if (relative && !referrer.empty()) {
        const std::filesystem::path base = std::filesystem::path(std::u8string(referrer.begin(), referrer.end()))
                                               .parent_path();
        resolvedTarget =
            (base / std::filesystem::path(std::u8string(specifier.begin(), specifier.end()))).lexically_normal();
        hasFileTarget = true;
    } else if (!specifier.empty()) {
        std::filesystem::path sp(std::u8string(specifier.begin(), specifier.end()));
        if (sp.is_absolute()) {
            // Virtual mount prefixes (e.g. /lib/...) resolve through assetMounts.
            std::string mounted = mounts ? mounts->resolve(specifier) : std::string{};
            if (!mounted.empty()) {
                resolvedTarget = std::filesystem::path(std::u8string(mounted.begin(), mounted.end())).lexically_normal();
            } else {
                resolvedTarget = sp.lexically_normal();
            }
            hasFileTarget = true;
        }
    }
    if (hasFileTarget) {
        const std::u8string targetU8 = resolvedTarget.u8string();
        const std::string targetUtf8(targetU8.begin(), targetU8.end());
        std::string asked;
        const std::string refused = pathRefusal(targetUtf8, false, &asked);
        if (!refused.empty()) {
            ev::Persistent err(errorValue(refused));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        std::error_code ec;
        if (relative && !std::filesystem::is_regular_file(resolvedTarget, ec)) {
            ev::Persistent err(errorValue("import(): could not load module '" + specifier + "' from '" +
                                          referrer + "' (no file " + resolvedTarget.generic_string() + ")"));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        // Loaded already: its namespace is the answer, with nothing to compile.
        Value loaded;
        if (attributeType.empty() && ev::lookupModuleNamespace(registryKey(targetUtf8), loaded)) {
            ev::Persistent ns(loaded);
            ev::resolvePromise(promise.get(), ns.get());
            return promise.get();
        }
    }

    std::string code;
    std::string standIn;
    makeDynamicImportUnit(referrer, specifier, attributeType, code, standIn);
    auto res = run(code, standIn);
    ev::Persistent value(res.value);
    if (res.thrown) {
        ev::rejectPromise(promise.get(), value.get());
    } else {
        ev::resolvePromise(promise.get(), value.get());
    }
    return promise.get();
}

namespace {

// The compiled form of a handler's text: a function that takes the scope
// objects and gives the handler inside them. The handler is a declaration
// after the `return`, so whatever a text that closes the function's braces
// goes on to say is never reached.
ev::CallResult handlerFactory(engine::Engine& engine, const std::string& local, std::string_view params,
                              std::string_view body, size_t scopeCount) {
    std::string scopeParams;
    std::string text;
    for (size_t i = 0; i < scopeCount; ++i) {
        const std::string scope = "__bronze_handler_scope" + std::to_string(i);
        scopeParams += (i == 0 ? "" : ", ") + scope;
        text += "with (" + scope + ") { ";
    }
    text += "return " + local + "; function " + local + "(" + std::string(params) + "\n) {\n" + std::string(body) + "\n}";
    for (size_t i = 0; i < scopeCount; ++i) text += " }";
    const bronze::eval::EvalOptions opts = scriptEvalOptions(engine, "<event handler>", false, ScriptGoal::Module);
    return bronze::eval::compileScopedFunction("", scopeParams, text, {}, opts);
}

ev::CallResult syntaxError(const char* message) {
    const ev::Persistent ctor(ev::globalValue("SyntaxError").value);
    const Value args[1] = {ev::fromUtf8(message)};
    ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(args, 1));
    made.thrown = true;
    return made;
}

std::string functionText(const ev::Persistent& fn) {
    const ev::Persistent toString(ev::getProperty(fn.get(), "toString"));
    const ev::CallResult r = ev::call(toString.get(), fn.get(), {});
    return r.thrown ? std::string() : ev::toUtf8(r.value);
}

}  // namespace

ev::CallResult bindHandlerFunction(engine::Engine& engine, const std::string& name, std::string_view params,
                                   std::string_view body, std::span<const ev::Persistent> scopes) {
    HostEvalScope evalScope;
    // The function's own name is in scope in its text, where `onclick` is the
    // element's: a text that says it is given a function under another.
    const bool ownName = !name.empty() && body.find(name) == std::string_view::npos;
    const std::string local = ownName ? name : "__bronze_handler";
    const std::string key = std::to_string(currentCompartmentId()) + "\nhandler " + std::to_string(scopes.size()) +
                            "\n" + local + "\n" + std::string(params) + "\n" + std::string(body);
    auto& cache = evalDynCache().dynFnCache;
    ev::Persistent factory;
    const auto it = cache.find(key);
    const bool compiled = it != cache.end();
    if (compiled) {
        factory.set(it->second.get());
    } else {
        const ev::CallResult made = handlerFactory(engine, local, params, body, scopes.size());
        if (made.thrown) return made;
        factory.set(made.value);
    }

    std::vector<Value> args;
    args.reserve(scopes.size());
    for (const ev::Persistent& scope : scopes) args.push_back(scope.get());
    const ev::CallResult bound = ev::call(factory.get(), ev::undefined(), args);
    if (bound.thrown) return bound;
    const ev::Persistent fn(bound.value);
    if (!compiled) {
        const std::string whole = "function " + local + "(" + std::string(params) + "\n) {\n" + std::string(body) + "\n}";
        if (!ev::isFunction(fn.get()) || functionText(fn) != whole) return syntaxError("Unexpected token '}'");
        evalDynCache().dynFnCache[key].set(factory.get());
    }
    if (!ownName) {
        ObjectBuilder named;
        named.set("value", ev::fromUtf8(name));
        named.set("configurable", ev::fromBool(true));
        const ev::Persistent descriptor(named.get());
        const ev::Persistent property(ev::fromUtf8("name"));
        reflectCall("defineProperty", {fn.get(), property.get(), descriptor.get()});
    }
    return ev::CallResult{fn.get(), false};
}

size_t compiledHandlerTexts() {
    const auto* c = hostContext().slotIfPresent<EvalDynCache>(HostSlot::Eval);
    size_t n = 0;
    if (c)
        for (const auto& [key, factory] : c->dynFnCache) n += key.compare(key.find('\n') + 1, 8, "handler ") == 0;
    return n;
}

void installDynamicHooks(engine::Engine& engine) {
    if (!hostContext().engine) hostContext().engine = &engine;
    ev::setDynamicFunctionHook(dynamicFunction);
    ev::setDynamicEvalHook(dynamicEval);
    ev::setDynamicImportHook(dynamicImport);
}

void clearDynamicModules() {
    if (auto* c = hostContext().slotIfPresent<EvalDynCache>(HostSlot::Eval)) {
        c->dynFnCache.clear();
    }
}

void clearDynamicFunctionsForCompartment(uint64_t compartmentId) {
    auto* c = hostContext().slotIfPresent<EvalDynCache>(HostSlot::Eval);
    if (!c) return;
    const std::string prefix = std::to_string(compartmentId) + "\n";
    for (auto it = c->dynFnCache.begin(); it != c->dynFnCache.end();) {
        if (it->first.compare(0, prefix.size(), prefix) == 0) {
            it = c->dynFnCache.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace bro::bronze_host
