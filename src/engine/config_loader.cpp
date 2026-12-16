#include "engine/config_loader.h"
#include "engine/app_manifest.h"
#include "util/json_in.h"
#include "util/log.h"
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace bro::engine {

bool parseConfig(const std::string& path, EngineConfig& config,
                 bool* outIsProjectManifest)
{
    const std::filesystem::path fpath(std::u8string(path.begin(), path.end()));
    std::ifstream file(fpath, std::ios::binary);
    if (!file.is_open()) return false;

    std::ostringstream ss;
    ss << file.rdbuf();
    std::string content = ss.str();

    util::JsonValue root;
    const bool parsed = util::parseJson(content, root) && root.isObject();

    auto getString = [&](const char* key) -> std::string {
        if (!parsed) return {};
        const util::JsonValue* v = root.find(key);
        return (v && v->isString()) ? v->string : std::string{};
    };

    auto getInt = [&](const char* key, int defaultVal) -> int {
        if (!parsed) return defaultVal;
        const util::JsonValue* v = root.find(key);
        if (!v || !v->isNumber() || !std::isfinite(v->number)) return defaultVal;
        if (v->number < static_cast<double>(std::numeric_limits<int>::min()) ||
            v->number > static_cast<double>(std::numeric_limits<int>::max())) {
            return defaultVal;
        }
        return static_cast<int>(v->number);
    };

    auto getBool = [&](const char* key) -> int {
        if (!parsed) return -1;
        const util::JsonValue* v = root.find(key);
        if (!v || v->type != util::JsonValue::Type::Bool) return -1;
        return v->boolean ? 1 : 0;
    };

    auto getFloat = [&](const char* key, float defaultVal) -> float {
        if (!parsed) return defaultVal;
        const util::JsonValue* v = root.find(key);
        if (!v || !v->isNumber() || !std::isfinite(v->number)) return defaultVal;
        return static_cast<float>(v->number);
    };

    std::string app = getString("app");
    if (!app.empty()) config.appDir = app;

    std::string title = getString("title");
    if (!title.empty()) config.title = title;

    // Where crash reports go: a project root's key reaches every app in it.
    std::string crashReports = getString("crashReports");
    if (!crashReports.empty()) config.crashReportUrl = crashReports;

    // Project-root keys.
    std::string defaultApp = getString("default_app");
    if (!defaultApp.empty() && config.appDir.empty()) config.appDir = defaultApp;

    std::string libName = getString("lib");
    if (!libName.empty()) config.libDirName = libName;

    std::string systemName = getString("system");
    if (!systemName.empty()) config.systemDirName = systemName;

    // An app pointing upward at a shared lib/system (e.g. "lib": "../../lib")
    // is a child app inside a project, not a project root itself — only treat
    // local lib/system or default_app as a project-root manifest.
    auto isLocalDirRef = [](const std::string& s) {
        return !s.empty() && s.find("..") == std::string::npos && !std::filesystem::path(s).is_absolute();
    };
    const bool isProject = !defaultApp.empty() || isLocalDirRef(libName) || isLocalDirRef(systemName);
    if (outIsProjectManifest) *outIsProjectManifest = isProject;

    // An app manifest's identity and desktop keys (engine/app_manifest.h).
    // A project root that names a default app has no app of its own: that
    // app's bro.json, parsed after it, does. An app that only points at a
    // project's lib or system dir is still an app, and its permissions,
    // id and name have to be read.
    if (defaultApp.empty()) {
        AppDescriptor m;
        std::string err;
        if (parseAppManifest(path, m, &err)) {
            config.manifest = std::move(m);
        } else {
            // The Engine refuses to start on it (engine_init.cpp). Run without
            // its manifest, the app would run without its identity and the
            // capabilities it declares, and fail far from the mistake.
            LOG_ERROR("bro.json: %s", err.c_str());
            config.manifestError = err;
        }
    }

    int w = getInt("width", 0);
    if (w > 0) config.graphics.width = w;

    int h = getInt("height", 0);
    if (h > 0) config.graphics.height = h;

    int vsync = getBool("vsync");
    if (vsync >= 0) config.graphics.vsync = (vsync == 1);

    int resizable = getBool("resizable");
    if (resizable >= 0) config.graphics.resizable = (resizable == 1);

    int splash = getBool("splash");
    if (splash >= 0) config.showSplash = (splash == 1);

    // `"watch": false` — this app dir is not to be watched for source changes
    // (docs/hot-reload.md).
    int watch = getBool("watch");
    if (watch >= 0) config.watchSources = (watch == 1);

    // Startup window management (runtime control lives in bro.window.*).
    int borderless = getBool("borderless");
    if (borderless >= 0) config.graphics.borderless = (borderless == 1);

    int alwaysOnTop = getBool("alwaysOnTop");
    if (alwaysOnTop >= 0) config.graphics.alwaysOnTop = (alwaysOnTop == 1);

    // A transparent window (fixed at creation) and click-through (also
    // bro.window.clickThrough at run time): docs/apps.md.
    int transparent = getBool("transparent");
    if (transparent >= 0) config.graphics.transparent = (transparent == 1);

    int clickThrough = getBool("clickThrough");
    if (clickThrough >= 0) config.graphics.clickThrough = (clickThrough == 1);

    int minW = getInt("minWidth", 0);
    if (minW > 0) config.graphics.minWidth = minW;

    int minH = getInt("minHeight", 0);
    if (minH > 0) config.graphics.minHeight = minH;

    int maxW = getInt("maxWidth", 0);
    if (maxW > 0) config.graphics.maxWidth = maxW;

    int maxH = getInt("maxHeight", 0);
    if (maxH > 0) config.graphics.maxHeight = maxH;

    // Explicit position — negative values are legal on multi-monitor desktops,
    // so the "missing" default is the kWindowPosUnset sentinel, not 0/-1.
    config.graphics.windowX = getInt("windowX", config.graphics.windowX);
    config.graphics.windowY = getInt("windowY", config.graphics.windowY);

    int display = getInt("display", -1);
    if (display >= 0) config.graphics.display = display;

    float maxFps = getFloat("maxFps", 0);
    if (maxFps > 0) {
        config.graphics.maxFps = maxFps;              // present-rate cap
        config.graphics.maxFrameIntervalMs = 1000.0 / maxFps;  // + raster throttle
    }

    float scrollSpeed = getFloat("scrollSpeed", 0);
    if (scrollSpeed > 0) config.input.scrollSpeed = scrollSpeed;

    float dblClickTime = getFloat("doubleClickThreshold", 0);
    if (dblClickTime > 0) config.input.doubleClickThresholdMs = static_cast<double>(dblClickTime);

    float dblClickDist = getFloat("doubleClickDistance", 0);
    if (dblClickDist > 0) config.input.doubleClickDistancePx = dblClickDist;

    return true;
}

std::string findAncestorProjectRoot(const std::string& appDir)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::absolute(appDir, ec);
    if (ec) return {};
    // Through any symlink to where the app really lives: a linked install
    // sits in the apps root, its project beside the real folder.
    if (fs::path real = fs::weakly_canonical(dir, ec); !ec && !real.empty()) dir = real;
    ec.clear();

    for (int depth = 0; depth < 8; ++depth) {
        fs::path parent = dir.parent_path();
        if (parent.empty() || parent == dir) break;

        std::string candidateJson = (parent / "bro.json").string();
        if (std::ifstream probe(candidateJson); probe.is_open()) {
            EngineConfig scratch;
            bool isProject = false;
            if (parseConfig(candidateJson, scratch, &isProject) && isProject) {
                return parent.string();
            }
        }
        dir = parent;
    }
    return {};
}

std::string inheritedProjectRoot(const std::string& appDir)
{
    namespace fs = std::filesystem;
    const char* env = std::getenv("BRO_PROJECT_ROOT");
    if (!env || !*env || appDir.empty()) return {};
    std::error_code ec;
    fs::path root = fs::weakly_canonical(fs::absolute(env, ec), ec);
    if (ec) return {};
    fs::path app = fs::weakly_canonical(fs::absolute(appDir, ec), ec);
    if (ec) return {};
    // Component-wise prefix: /a/proj contains /a/proj/x, not /a/project.
    auto r = root.begin(), a = app.begin();
    for (; r != root.end(); ++r, ++a) {
        if (r->empty()) continue;   // a trailing separator's empty element
        if (a == app.end() || *a != *r) return {};
    }
    return env;
}

void applyProjectDirNames(const std::string& projectRoot, EngineConfig& config)
{
    if (projectRoot.empty()) return;
    EngineConfig scratch;
    if (!parseConfig(projectRoot + "/bro.json", scratch)) return;
    config.libDirName = scratch.libDirName;
    config.systemDirName = scratch.systemDirName;
}

std::string projectLibDir(const std::string& projectRoot)
{
    namespace fs = std::filesystem;
    if (projectRoot.empty()) return {};
    EngineConfig names;
    applyProjectDirNames(projectRoot, names);
    std::error_code ec;
    fs::path lib = fs::path(projectRoot) / (names.libDirName.empty() ? std::string("lib") : names.libDirName);
    return fs::is_directory(lib, ec) ? lib.string() : std::string();
}

void populateAssetMounts(const EngineConfig& config, util::AssetMounts& mounts,
                         std::vector<std::string>& trustedReadRoots)
{
    namespace fs = std::filesystem;
    auto canonDir = [](const fs::path& p) -> fs::path {
        std::error_code ec;
        fs::path a = fs::absolute(p, ec);
        if (ec) return {};
        fs::path c = fs::weakly_canonical(a, ec);
        return ec ? a.lexically_normal() : c;
    };
    auto withinDir = [](const fs::path& child, const fs::path& root) -> bool {
        if (child.empty() || root.empty()) return false;
        auto r = root.begin(), c = child.begin();
        for (; r != root.end(); ++r, ++c) {
            if (r->empty()) continue;
            if (c == child.end() || *c != *r) return false;
        }
        return true;
    };
    const fs::path appCanon = config.appDir.empty() ? fs::path{} : canonDir(fs::path(config.appDir));
    const fs::path projectCanon =
        config.projectRoot.empty() ? fs::path{} : canonDir(fs::path(config.projectRoot));
    const char* homeEnv = std::getenv("HOME");
#ifdef _WIN32
    if (!homeEnv || !*homeEnv) homeEnv = std::getenv("USERPROFILE");
#endif
    const fs::path homeCanon = (homeEnv && *homeEnv) ? canonDir(fs::path(homeEnv)) : fs::path{};
    auto isSafeSiblingOfApp = [&](const fs::path& p) -> bool {
        if (appCanon.empty() || p.empty()) return false;
        const fs::path parent = appCanon.parent_path();
        if (parent.empty() || parent == appCanon || parent == parent.root_path()) return false;
        if (!homeCanon.empty() && parent == homeCanon) return false;
        if (!withinDir(p, parent) || p == parent) return false;
        const std::string leaf = p.filename().string();
        return !leaf.empty() && leaf[0] != '.';
    };
    // The project the app lies in, above it (an app's own bro.json naming a
    // `lib` makes it a project of its own): its lib is the app's to name,
    // `"lib": "../../lib"` from a workshop's demo. Not a home or root folder.
    const fs::path enclosingCanon = [&]() -> fs::path {
        if (config.appDir.empty()) return {};
        const std::string root = findAncestorProjectRoot(config.appDir);
        if (root.empty()) return {};
        const fs::path c = canonDir(fs::path(root));
        if (c.empty() || c == c.root_path() || (!homeCanon.empty() && c == homeCanon)) return {};
        return c;
    }();
    auto isTrustedMount = [&](const fs::path& p) -> bool {
        return withinDir(p, appCanon) || (!projectCanon.empty() && withinDir(p, projectCanon)) ||
               (!enclosingCanon.empty() && withinDir(p, enclosingCanon)) || isSafeSiblingOfApp(p);
    };

    auto tryMount = [&](const std::string& prefix, const std::string& dirName) {
        if (dirName.empty() || dirName.find('\0') != std::string::npos || fs::path(dirName).is_absolute()) {
            LOG_WARN("bro.json: ignoring unsafe %s directory \"%s\"", prefix.c_str(), dirName.c_str());
            return;
        }
        if (!appCanon.empty()) {
            fs::path appLocal = canonDir(appCanon / dirName);
            std::error_code ec;
            if (isTrustedMount(appLocal) && fs::is_directory(appLocal, ec)) {
                mounts.addMount("/" + prefix, appLocal.string());
                trustedReadRoots.push_back(appLocal.string());
                return;
            }
        }
        if (!projectCanon.empty()) {
            fs::path rootLocal = canonDir(projectCanon / dirName);
            std::error_code ec;
            if (withinDir(rootLocal, projectCanon) && fs::is_directory(rootLocal, ec)) {
                mounts.addMount("/" + prefix, rootLocal.string());
                trustedReadRoots.push_back(rootLocal.string());
            }
        }
    };
    tryMount("lib",    config.libDirName.empty()    ? "lib"    : config.libDirName);
    tryMount("system", config.systemDirName.empty() ? "system" : config.systemDirName);
    tryMount("std", "std");
    if (!appCanon.empty()) {
        mounts.addMount("/app", appCanon.string());
        trustedReadRoots.push_back(appCanon.string());
        for (const auto& [name, dir] : config.manifest.mounts) {
            if (dir.find('\0') != std::string::npos || fs::path(dir).is_absolute()) {
                LOG_WARN("bro.json: mount \"%s\": absolute paths are not allowed", name.c_str());
                continue;
            }
            std::error_code ec;
            fs::path p = canonDir(appCanon / dir);
            if (p.empty() || !fs::is_directory(p, ec)) {
                LOG_WARN("bro.json: mount \"%s\": %s is not a directory", name.c_str(), p.string().c_str());
                continue;
            }
            mounts.addMount("/" + name, p.string());
            if (isTrustedMount(p)) trustedReadRoots.push_back(p.string());
        }
    }
}

} // namespace bro::engine
