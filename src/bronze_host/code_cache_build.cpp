// Compile-only offline code-cache builder (`--build-code-cache <dir>`).
// Builds page scripts, runtime-path `import()` units, and module/classic
// Workers with the exact same keys as a real launch, without running the app.

#include "bronze_host/code_cache_build.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/eval.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_worker_internal.h"
#include "util/asset_mounts.h"
#include "util/log.h"
#include "util/sha.h"
#include "util/user_dirs.h"

#include "eval/eval.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace fs = std::filesystem;

std::string u8str(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

fs::path u8path(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string canonGeneric(const fs::path& p) {
    std::error_code ec;
    const fs::path c = fs::weakly_canonical(p, ec);
    const std::u8string u8 = (ec ? p : c).generic_u8string();
    return std::string(u8.begin(), u8.end());
}

std::string oneLine(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    if (s.size() > 240) s.resize(240);
    return s;
}

std::string trimCopy(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::string unitRecordFilePath(const std::string& appDir) {
    if (const char* env = std::getenv("BRO_CODE_CACHE_RECORD_UNITS"); env && *env) {
        return std::string(env);
    }
    const char* off = std::getenv("BRO_CODE_CACHE");
    if (off && (std::strcmp(off, "0") == 0 || std::strcmp(off, "false") == 0)) return {};
    if (appDir.empty()) return {};
    std::string base;
    if (const char* d = std::getenv("BRO_CODE_CACHE_DIR"); d && *d) base = d;
    else base = util::userCacheDir() + "/code-cache";
    if (base.empty()) return {};
    util::Sha256 h;
    const std::string canon = canonGeneric(u8path(appDir));
    h.update(canon.data(), canon.size());
    return base + "/units/" + h.hex().substr(0, 16) + ".txt";
}

std::mutex& recordMutex() {
    static auto* m = new std::mutex();
    return *m;
}

std::unordered_set<std::string>& recordedLines() {
    static auto* s = new std::unordered_set<std::string>();
    return *s;
}

void appendRecordedLine(const std::string& appDir, const std::string& line) {
    const std::string path = unitRecordFilePath(appDir);
    if (path.empty()) return;
    if (line.find('\n') != std::string::npos || line.find('\r') != std::string::npos) return;
    std::lock_guard<std::mutex> lock(recordMutex());
    const fs::path p = u8path(path);
    // Avoid duplicates across launches by loading existing lines before inserting.
    static auto* loadedFiles = new std::unordered_set<std::string>();
    if (loadedFiles->insert(path).second) {
        std::ifstream in(p, std::ios::binary);
        std::string existing;
        while (in && std::getline(in, existing)) {
            if (!existing.empty() && existing.back() == '\r') existing.pop_back();
            recordedLines().insert(path + "\n" + existing);
        }
    }
    const std::string dedup = path + "\n" + line;
    if (!recordedLines().insert(dedup).second) return;
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::app);
    if (out) out << line << '\n';
}

std::string joinCsv(const std::vector<std::string>& items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += ',';
        out += items[i];
    }
    return out;
}

std::vector<std::string> splitCsv(std::string_view s) {
    std::vector<std::string> out;
    while (!s.empty()) {
        const size_t comma = s.find(',');
        const std::string item = trimCopy(s.substr(0, comma));
        if (!item.empty()) out.push_back(item);
        if (comma == std::string_view::npos) break;
        s.remove_prefix(comma + 1);
    }
    return out;
}

std::vector<std::string> splitTabs(std::string_view s) {
    std::vector<std::string> out;
    for (;;) {
        const size_t tab = s.find('\t');
        out.emplace_back(s.substr(0, tab));
        if (tab == std::string_view::npos) break;
        s.remove_prefix(tab + 1);
    }
    return out;
}

std::string resolveAgainstApp(const std::string& raw, const fs::path& appDir) {
    if (raw.empty()) return {};
    const fs::path p = u8path(raw);
    if (p.is_absolute()) return canonGeneric(p);
    return canonGeneric(appDir / p);
}

void mergeUnique(std::vector<std::string>& dst, const std::vector<std::string>& src) {
    std::unordered_set<std::string> have(dst.begin(), dst.end());
    for (const std::string& s : src) {
        if (!s.empty() && have.insert(s).second) dst.push_back(s);
    }
}

void loadUnitsFile(const fs::path& file, std::vector<engine::CodeCacheImportUnit>& imports,
                   std::vector<engine::CodeCacheWorkerUnit>& workers) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = trimCopy(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        const std::vector<std::string> fields = splitTabs(trimmed);
        if (fields.size() >= 3 && fields[0] == "import") {
            engine::CodeCacheImportUnit u;
            u.referrer = fields[1];
            u.specifier = fields[2];
            if (fields.size() >= 4) u.attributeType = fields[3];
            if (fields.size() >= 5) u.runningModules = splitCsv(fields[4]);
            imports.push_back(std::move(u));
        } else if (fields.size() >= 2 && fields[0] == "worker") {
            engine::CodeCacheWorkerUnit w;
            w.script = fields[1];
            if (fields.size() >= 3) w.moduleScript = (fields[2] == "1" || fields[2] == "true" || fields[2] == "module");
            if (fields.size() >= 4) w.base = fields[3];
            workers.push_back(std::move(w));
        }
    }
}

size_t skipWsAndComments(std::string_view src, size_t i) {
    while (i < src.size()) {
        if (std::isspace(static_cast<unsigned char>(src[i]))) {
            ++i;
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
            i += 2;
            while (i < src.size() && src[i] != '\n') ++i;
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            i = std::min(src.size(), i + 2);
        } else {
            break;
        }
    }
    return i;
}

bool readStringLiteral(std::string_view src, size_t& i, std::string& out) {
    if (i >= src.size()) return false;
    const char q = src[i];
    if (q != '\'' && q != '"' && q != '`') return false;
    ++i;
    out.clear();
    while (i < src.size()) {
        const char c = src[i++];
        if (c == '\\' && i < src.size()) {
            out.push_back(src[i++]);
        } else if (q == '`' && c == '$' && i < src.size() && src[i] == '{') {
            return false;  // dynamic template literal
        } else if (c == q) {
            return true;
        } else if (c == '\n' && q != '`') {
            return false;
        } else {
            out.push_back(c);
        }
    }
    return false;
}

bool isIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}

bool matchWord(std::string_view src, size_t pos, std::string_view word) {
    if (pos + word.size() > src.size()) return false;
    if (src.compare(pos, word.size(), word) != 0) return false;
    if (pos > 0 && isIdentChar(src[pos - 1])) return false;
    if (pos + word.size() < src.size() && isIdentChar(src[pos + word.size()])) return false;
    return true;
}

void skipTemplateLiteral(std::string_view src, size_t& i) {
    // Assumes src[i] == '`'. Advances `i` past the matching closing '`' while
    // respecting escapes and nested `${...}` expressions (including nested
    // strings/templates/comments).
    ++i;
    while (i < src.size()) {
        const char c = src[i++];
        if (c == '\\' && i < src.size()) {
            ++i;
        } else if (c == '`') {
            return;
        } else if (c == '$' && i < src.size() && src[i] == '{') {
            ++i;
            int braces = 1;
            while (i < src.size() && braces > 0) {
                const char ec = src[i];
                if (ec == '/' && i + 1 < src.size() && src[i + 1] == '/') {
                    i += 2;
                    while (i < src.size() && src[i] != '\n') ++i;
                } else if (ec == '/' && i + 1 < src.size() && src[i + 1] == '*') {
                    i += 2;
                    while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
                    i = std::min(src.size(), i + 2);
                } else if (ec == '`') {
                    skipTemplateLiteral(src, i);
                } else if (ec == '\'' || ec == '"') {
                    std::string tmp;
                    if (!readStringLiteral(src, i, tmp)) ++i;
                } else if (ec == '{') {
                    ++braces;
                    ++i;
                } else if (ec == '}') {
                    --braces;
                    ++i;
                } else {
                    ++i;
                }
            }
        }
    }
}

bool detectModuleOption(std::string_view src, size_t start) {
    // Walk to matching ')' of `new Worker(...)` and look for an object property
    // `type: 'module'` / `"module"` (skipping strings, comments, and other keys).
    int depth = 1;
    int braceDepth = 0;
    size_t i = start;
    while (i < src.size() && depth > 0 && i - start < 1024) {
        i = skipWsAndComments(src, i);
        if (i >= src.size()) break;
        const char c = src[i];
        if (c == '`') {
            skipTemplateLiteral(src, i);
            continue;
        }
        if (c == '\'' || c == '"') {
            std::string tmp;
            size_t j = i;
            if (readStringLiteral(src, j, tmp)) i = j;
            else ++i;
            continue;
        }
        if (c == '(') { ++depth; ++i; continue; }
        if (c == ')') { --depth; ++i; continue; }
        if (c == '{') { ++braceDepth; ++i; continue; }
        if (c == '}') { if (braceDepth > 0) --braceDepth; ++i; continue; }
        if (depth == 1 && braceDepth == 1 && matchWord(src, i, "type")) {
            const size_t colon = skipWsAndComments(src, i + 4);
            if (colon < src.size() && src[colon] == ':') {
                size_t v = skipWsAndComments(src, colon + 1);
                std::string val;
                if (readStringLiteral(src, v, val)) return val == "module";
            }
            i += 4;
            continue;
        }
        ++i;
    }
    return false;
}

void scanWorkersInFile(const fs::path& filePath, const fs::path& appDir,
                       const util::AssetMounts* mounts,
                       std::vector<engine::CodeCacheWorkerUnit>& out) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string src = ss.str();
    const std::string_view sv(src);

    for (size_t i = 0; i < sv.size(); ++i) {
        const char c = sv[i];
        if (c == '/' && i + 1 < sv.size() && sv[i + 1] == '/') {
            i += 2;
            while (i < sv.size() && sv[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < sv.size() && sv[i + 1] == '*') {
            i += 2;
            while (i + 1 < sv.size() && !(sv[i] == '*' && sv[i + 1] == '/')) ++i;
            ++i;
            continue;
        }
        if (c == '`') {
            skipTemplateLiteral(sv, i);
            if (i > 0) --i;
            continue;
        }
        if (c == '\'' || c == '"') {
            std::string tmp;
            size_t j = i;
            if (readStringLiteral(sv, j, tmp)) i = j - 1;
            continue;
        }
        if (!matchWord(sv, i, "new")) continue;
        size_t p = skipWsAndComments(sv, i + 3);
        if (!matchWord(sv, p, "Worker")) continue;
        p = skipWsAndComments(sv, p + 6);
        if (p >= sv.size() || sv[p] != '(') continue;
        const size_t argsStart = p + 1;
        p = skipWsAndComments(sv, argsStart);

        std::string spec;
        bool relativeToFile = false;
        if (matchWord(sv, p, "new")) {
            size_t q = skipWsAndComments(sv, p + 3);
            if (!matchWord(sv, q, "URL")) continue;
            q = skipWsAndComments(sv, q + 3);
            if (q >= sv.size() || sv[q] != '(') continue;
            q = skipWsAndComments(sv, q + 1);
            if (!readStringLiteral(sv, q, spec)) continue;
            q = skipWsAndComments(sv, q);
            if (q >= sv.size() || sv[q] != ',') continue;
            q = skipWsAndComments(sv, q + 1);
            if (sv.compare(q, 15, "import.meta.url") != 0) continue;
            relativeToFile = (spec.rfind("./", 0) == 0 || spec.rfind("../", 0) == 0);
        } else {
            if (!readStringLiteral(sv, p, spec)) continue;
            relativeToFile = false;  // plain new Worker(...) resolves against document base (appDir)
        }

        if (spec.empty() || spec.rfind("blob:", 0) == 0 || spec.rfind("data:", 0) == 0 ||
            spec.rfind("http:", 0) == 0 || spec.rfind("https:", 0) == 0) {
            continue;
        }

        std::string resolved;
        std::string err;
        std::string pathPart;
        if (!workerScriptPath(spec, pathPart, err)) continue;
        if (relativeToFile) {
            resolved = canonGeneric(filePath.parent_path() / u8path(pathPart));
        } else {
            resolved = workerScriptFile(spec, pathPart, u8str(appDir), u8str(appDir), mounts);
            if (!resolved.empty()) resolved = canonGeneric(u8path(resolved));
        }
        std::error_code ec;
        if (resolved.empty() || !fs::is_regular_file(u8path(resolved), ec)) continue;
        engine::CodeCacheWorkerUnit w;
        w.script = resolved;
        w.base = u8str(appDir);
        w.moduleScript = detectModuleOption(sv, argsStart);
        out.push_back(std::move(w));
    }
}

}  // namespace

bool codeCacheUnitRecordingEnabled(const std::string& appDir) {
    if (const char* env = std::getenv("BRO_CODE_CACHE_RECORD_UNITS"); env && *env) return true;
    const char* off = std::getenv("BRO_CODE_CACHE");
    if (off && (std::strcmp(off, "0") == 0 || std::strcmp(off, "false") == 0)) return false;
    return !appDir.empty();
}

void recordCodeCacheImport(const std::string& appDir, const std::string& referrer,
                           const std::string& specifier, const std::string& attributeType,
                           const std::vector<std::string>& runningModules) {
    if (referrer.empty() || specifier.empty()) return;
    std::string line = "import\t" + referrer + "\t" + specifier + "\t" + attributeType;
    if (!runningModules.empty()) line += "\t" + joinCsv(runningModules);
    appendRecordedLine(appDir, line);
}

void recordCodeCacheWorker(const std::string& appDir, const std::string& scriptPath,
                           const std::string& basePath, bool moduleScript) {
    if (scriptPath.empty()) return;
    const std::string line =
        "worker\t" + scriptPath + "\t" + (moduleScript ? "1" : "0") + "\t" + basePath;
    appendRecordedLine(appDir, line);
}

bool buildAppCodeCache(engine::Engine& engine,
                       const std::vector<engine::Engine::PageScriptUnit>& units,
                       const engine::CodeCacheBuildConfig& cfg) {
    HostEvalScope evalScope;
    if (!isWebHostGlobalsInstalled()) installWebHostGlobals(engine);

    std::error_code ec;
    fs::create_directories(u8path(cfg.outDir), ec);
    const fs::path appDir = u8path(engine.appDir());
    const size_t threads =
        cfg.jobs > 0 ? cfg.jobs : std::clamp<size_t>(std::thread::hardware_concurrency() / 2, 1, 8);

    std::vector<engine::CodeCacheImportUnit> importUnits;
    std::vector<engine::CodeCacheWorkerUnit> workerUnits;
    if (!cfg.unitsFile.empty()) loadUnitsFile(u8path(cfg.unitsFile), importUnits, workerUnits);
    const fs::path dotUnits = appDir / ".code-units";
    if (fs::is_regular_file(dotUnits, ec)) loadUnitsFile(dotUnits, importUnits, workerUnits);
    const std::string recorded = unitRecordFilePath(engine.appDir());
    if (!recorded.empty() && fs::is_regular_file(u8path(recorded), ec)) {
        loadUnitsFile(u8path(recorded), importUnits, workerUnits);
    }
    for (const auto& u : cfg.imports) importUnits.push_back(u);
    for (const auto& w : cfg.workers) workerUnits.push_back(w);

    std::vector<std::string> registry;
    std::vector<std::string> allFilesRead;
    std::vector<std::string> failures;
    int built = 0, current = 0, skipped = 0, failed = 0;

    auto recordStatus = [&](const std::string& label, const bronze::eval::CodeCacheBuildResult& res, double ms) {
        if (!res.success) {
            ++failed;
            const std::string msg = label + ": " + oneLine(res.errorMessage);
            failures.push_back(msg);
            std::fprintf(stderr, "code-cache: FAILED %s\n", msg.c_str());
        } else if (res.current) {
            ++current;
            std::fprintf(stdout, "code-cache: current %s -> %s\n", label.c_str(), res.keyHex.c_str());
        } else if (res.skippedNative) {
            ++skipped;
            std::fprintf(stdout, "code-cache: skipped-native %s -> %s\n", label.c_str(), res.keyHex.c_str());
        } else {
            ++built;
            std::fprintf(stdout, "code-cache: built %s -> %s (%.0f ms, %zu fns)\n",
                         label.c_str(), res.keyHex.c_str(), ms, res.functionCount);
        }
        std::fflush(stdout);
        std::fflush(stderr);
    };

    // 1. Page script units.
    for (const auto& unit : units) {
        bronze::eval::EvalOptions opts =
            scriptEvalOptions(engine, unit.name, unit.moduleFile, pageUnitGoal(unit.classicScripts));
        opts.livesForProcess = true;
        opts.codeCacheDir = cfg.outDir;
        opts.codeCacheBrought.clear();
        opts.codeCacheMaxBytes = std::numeric_limits<uint64_t>::max();
        opts.externalModules = registry;
        opts.runningModules = {};
        opts.externalModulesCaptured = true;
        opts.buildThreads = threads;
        const std::string execCode = scriptExecCode(unit.code, unit.name);

        const auto t0 = std::chrono::steady_clock::now();
        const auto res = bronze::eval::buildCodeCacheEntry(execCode, opts);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        recordStatus("page " + unit.name, res, ms);
        if (unit.moduleFile && fs::is_regular_file(u8path(unit.name), ec)) {
            mergeUnique(allFilesRead, {canonGeneric(u8path(unit.name))});
        }
        mergeUnique(allFilesRead, res.filesRead);
        mergeUnique(registry, res.publishedModules);
    }

    // 2. Runtime-path dynamic import() units.
    std::unordered_set<std::string> seenImports;
    for (const auto& u : importUnits) {
        const std::string refPath = resolveAgainstApp(u.referrer, appDir);
        std::string code, standIn;
        makeDynamicImportUnit(refPath, u.specifier, u.attributeType, code, standIn);
        std::vector<std::string> running;
        for (const std::string& r : u.runningModules) running.push_back(resolveAgainstApp(r, appDir));
        // Preserve recorded order: programKey() hashes runningModules in exact vector order.
        const std::string dedup = standIn + "\n" + u.attributeType + "\n" + joinCsv(running);
        if (!seenImports.insert(dedup).second) continue;

        bronze::eval::EvalOptions opts =
            scriptEvalOptions(engine, standIn, /*moduleFile=*/false, ScriptGoal::Module);
        opts.livesWithFunctions = true;
        opts.codeCacheDir = cfg.outDir;
        opts.codeCacheBrought.clear();
        opts.codeCacheMaxBytes = std::numeric_limits<uint64_t>::max();
        opts.externalModules = registry;
        opts.runningModules = running;
        opts.externalModulesCaptured = true;
        opts.buildThreads = threads;

        const auto t0 = std::chrono::steady_clock::now();
        const auto res = bronze::eval::buildCodeCacheEntry(code, opts);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        recordStatus("import " + u.specifier + " (from " + u.referrer + ")", res, ms);
        mergeUnique(allFilesRead, res.filesRead);
        mergeUnique(registry, res.publishedModules);
    }

    // 3. Workers (static discovery across all loaded JS files + explicit/recorded, transitive).
    std::vector<engine::CodeCacheWorkerUnit> queue;
    std::unordered_set<std::string> seenWorkers;
    auto enqueueWorker = [&](const engine::CodeCacheWorkerUnit& w) {
        const std::string script = resolveAgainstApp(w.script, appDir);
        if (script.empty()) return;
        const std::string base = w.base.empty() ? u8str(appDir) : resolveAgainstApp(w.base, appDir);
        const std::string dedup = script + (w.moduleScript ? "|module" : "|classic");
        if (!seenWorkers.insert(dedup).second) return;
        queue.push_back({script, base, w.moduleScript});
    };
    for (const auto& w : workerUnits) enqueueWorker(w);
    size_t scannedUpTo = 0;
    auto scanNewFiles = [&] {
        while (scannedUpTo < allFilesRead.size()) {
            const fs::path f = u8path(allFilesRead[scannedUpTo++]);
            std::vector<engine::CodeCacheWorkerUnit> found;
            scanWorkersInFile(f, appDir, &engine.assetMounts(), found);
            for (const auto& w : found) enqueueWorker(w);
        }
    };
    scanNewFiles();

    for (size_t wi = 0; wi < queue.size(); ++wi) {
        const auto& w = queue[wi];
        const std::string label = "worker " + w.script + (w.moduleScript ? " (module)" : " (classic)");
        if (!fs::is_regular_file(u8path(w.script), ec)) {
            ++failed;
            const std::string msg = label + ": script file not found";
            failures.push_back(msg);
            std::fprintf(stderr, "code-cache: FAILED %s\n", msg.c_str());
            continue;
        }
        WorkerCodeCacheBuild build;
        build.outDir = cfg.outDir;
        build.buildThreads = threads;
        const auto t0 = std::chrono::steady_clock::now();
        {
            WorkerInstance worker(w.script, w.base, &engine.assetMounts(), /*workerId=*/0, std::string(),
                                  w.moduleScript, std::string(), engine.appDir());
            worker.setCodeCacheBuild(&build);
            worker.start();
            worker.waitForExit();
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!build.scriptRead) {
            ++failed;
            const std::string msg = label + ": worker script could not be read";
            failures.push_back(msg);
            std::fprintf(stderr, "code-cache: FAILED %s\n", msg.c_str());
            continue;
        }
        recordStatus(label, build.result, ms);
        mergeUnique(allFilesRead, build.result.filesRead);
        scanNewFiles();
    }

    const int total = built + current + skipped + failed;
    std::fprintf(stdout,
                 "code-cache: %d unit(s) (%d built, %d current, %d skipped, %d failed) in %s\n",
                 total, built, current, skipped, failed, cfg.outDir.c_str());
    for (const std::string& f : failures) {
        std::fprintf(stderr, "  failed: %s\n", f.c_str());
    }
    std::fflush(stdout);
    std::fflush(stderr);
    return total > 0 && failed == 0;
}

}  // namespace bro::bronze_host
