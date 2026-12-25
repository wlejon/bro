#include "engine/app_loader.h"
#include "engine/page_source.h"
#include "util/asset_mounts.h"
#include "util/json_in.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/remote_asset.h"
#include "util/load_timing.h"
#include "util/resource_interceptor.h"
#include "util/string_utils.h"
#include "util/subresource_access.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace bro::engine {

namespace {

/// Does this `<script type>` name JavaScript? The HTML spec's "JavaScript MIME
/// type essence match", minus the parameters no page in practice writes. An
/// empty type means JavaScript — that is the common case, an ordinary
/// `<script>` with no type at all.
bool isExecutableScriptType(const std::string& type) {
    if (type.empty()) return true;
    static const char* kJavaScriptTypes[] = {
        "text/javascript",       "application/javascript",
        "text/ecmascript",       "application/ecmascript",
        "text/javascript1.0",    "text/javascript1.1",
        "text/javascript1.2",    "text/javascript1.3",
        "text/javascript1.4",    "text/javascript1.5",
        "text/jscript",          "text/livescript",
        "text/x-ecmascript",     "text/x-javascript",
        "application/x-ecmascript", "application/x-javascript",
    };
    for (const char* t : kJavaScriptTypes) {
        if (type == t) return true;
    }
    return false;
}

// The folder a `<base href>` makes the page's base: `href` resolved against
// the page's folder, its last segment dropped unless it ends in '/'. Empty
// for none, or a base that is a URL (the app's files are not under it).
std::string baseFolderOf(std::string href, const std::string& pageDir, const util::AssetMounts* mounts) {
    const size_t cut = href.find_first_of("?#");
    if (cut != std::string::npos) href.erase(cut);
    if (href.empty() || util::hasUrlScheme(href)) return {};
    if (href.back() != '/') {
        const size_t slash = href.find_last_of('/');
        href = slash == std::string::npos ? std::string() : href.substr(0, slash + 1);
        if (href.empty()) return {};
    }
    return AppLoader::resolvePath(pageDir, href, mounts);
}

// <script type="importmap">'s JSON into `out`: "imports", then the entries of
// "scopes" no top-level import names. A scope's mapping is for importers under
// its URL alone, which module resolution here cannot tell apart, so one that
// would remap a top-level key is left out, and said. Targets resolve as a
// script's src does; a target on the network, or a key that is a URL or path
// rather than a bare specifier, is skipped.
void readImportMap(const std::string& text, const std::string& baseDir, const util::AssetMounts* mounts,
                   std::vector<std::pair<std::string, std::string>>& out) {
    util::JsonValue root;
    std::string err;
    if (!util::parseJson(text, root, &err) || !root.isObject()) {
        LOG_ERROR("AppLoader: <script type=\"importmap\"> is not a JSON object: %s", err.c_str());
        return;
    }
    auto known = [&out](const std::string& key) {
        for (const auto& [k, v] : out) {
            if (k == key) return true;
        }
        return false;
    };
    auto add = [&](const util::JsonValue& imports, const char* where) {
        if (!imports.isObject()) return;
        for (const auto& [key, target] : imports.object) {
            if (!target.isString() || key.empty()) continue;
            if (key[0] == '.' || key[0] == '/' || util::hasUrlScheme(key)) {
                LOG_WARN("AppLoader: import map key '%s' is not a bare specifier; skipped", key.c_str());
                continue;
            }
            if (util::isHttpUrl(target.string)) {
                LOG_WARN("AppLoader: import map maps '%s' to '%s', on the network; skipped", key.c_str(),
                         target.string.c_str());
                continue;
            }
            if (known(key)) {
                if (where) LOG_WARN("AppLoader: import map scope %s remaps '%s'; only the top-level mapping is used", where, key.c_str());
                continue;
            }
            out.emplace_back(key, AppLoader::resolvePath(baseDir, target.string, mounts));
        }
    };
    add(root.get("imports"), nullptr);
    const util::JsonValue& scopes = root.get("scopes");
    if (scopes.isObject()) {
        for (const auto& [scope, imports] : scopes.object) add(imports, scope.c_str());
    }
}

} // namespace

bool AppLoader::isClassicScriptType(const std::string& type) {
    return type != "module" && isExecutableScriptType(type);
}

std::string AppLoader::loadFile(const std::string& path) {
    return readFile(path).value_or(std::string());
}

static std::optional<std::string> readTextFile(const std::string& path);

std::optional<std::string> AppLoader::readFile(const std::string& path) {
    // Bytes the page holds already: no file, no connection, nothing to gate.
    if (util::isInlineURL(path)) {
        std::vector<uint8_t> bytes;
        if (!util::inlineURLBytes(path, bytes)) {
            LOG_ERROR("AppLoader::loadFile: nothing behind '%s' (revoked?)", path.substr(0, 80).c_str());
            return std::nullopt;
        }
        return std::string(bytes.begin(), bytes.end());
    }
    util::LoadTimer timer(path, util::textResourceKind(path));
    auto text = readTextFile(path);
    if (text) timer.loaded(text->size());
    return text;
}

static std::optional<std::string> readTextFile(const std::string& path) {
    // An absolute URL is a resource on the network, not a file. Everything the
    // manifest carries — stylesheets, external scripts — funnels through here,
    // so this one branch is what makes `<script src="https://cdn/…">` mean what
    // the web says it means. Cached on disk; see util/remote_asset.h.
    if (util::isHttpUrl(path)) {
        // A connection, so the host's access gate decides from the app's
        // `net`, without asking (util/subresource_access.h).
        if (const std::string refused = util::subresourceRefusal(path); !refused.empty()) {
            LOG_ERROR("AppLoader::loadFile: %s", refused.c_str());
            return std::nullopt;
        }
        if (auto answer = util::interceptResource(path, util::textResourceKind(path))) {
            if (answer->failed) return std::nullopt;
            return std::move(answer->bytes);
        }
        std::string body = util::fetchRemoteCached(path);
        if (body.empty()) {
            LOG_ERROR("AppLoader::loadFile: cannot fetch '%s'", path.c_str());
            return std::nullopt;
        }
        return body;
    }

    if (auto answer = util::interceptResource(path, util::textResourceKind(path))) {
        if (answer->failed) return std::nullopt;
        return std::move(answer->bytes);
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        LOG_ERROR("AppLoader::loadFile: cannot open '%s'", path.c_str());
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

std::string AppLoader::resolvePath(const std::string& base,
                                   const std::string& path,
                                   const util::AssetMounts* mounts)
{
    if (path.empty()) return base;

    // An absolute URL resolves to itself. It must also skip the lexical
    // normalization below, which would collapse the "//" after the scheme and
    // turn separators around on Windows — leaving a string that is neither a
    // URL nor a path.
    if (util::hasUrlScheme(path) || util::isInlineURL(path)) return path;

    std::string result;
    bool driveAbsolute = path.size() >= 2 && path[1] == ':';
    if (driveAbsolute) {
        // Drive-letter absolute (Windows) — pass through.
        result = path;
    } else if (path[0] == '/' || path[0] == '\\') {
        // `/`-prefixed: try engine mounts first; otherwise treat as filesystem
        // absolute. Mounts take precedence so `/lib/foo.js` resolves through
        // the mount table even when `/lib` exists on disk.
        std::string m = mounts ? mounts->resolve(path) : std::string();
        result = m.empty() ? path : m;
    } else {
        // Bare relative — append to base.
        result = base;
        if (!result.empty() && result.back() != '/' && result.back() != '\\') {
            result += '/';
        }
        result += path;
    }

    // Canonicalize lexically. Without this, a
    // `<script type="module" src="/app/app.js">` tag and an `import ... from
    // "/app/app.js"` statement resolve to different-looking strings (this
    // function leaves mount-resolved paths with forward slashes, while
    // lexically_normal() rewrites them to the platform separator on
    // Windows), so module caches could treat the same file as distinct modules.
    if (result.find('/') != std::string::npos || result.find('\\') != std::string::npos) {
        std::error_code ec;
        std::string normalized = std::filesystem::path(result).lexically_normal().string();
        if (!normalized.empty()) result = normalized;
    }
    return result;
}

std::string AppLoader::folderOf(const std::string& path) {
    return util::isInlineURL(path) ? std::string() : std::filesystem::path(path).parent_path().string();
}

// A page's stylesheets, scripts and import map into `manifest`, in document
// order, their URLs resolved against `baseDir`.
//
// A <script>'s `type` decides whether it is code at all. Only a JavaScript
// MIME type (or none) is executable; `module` is executable as an ES
// module; `importmap` is *data* that steers module resolution; and
// everything else — `application/json`, `text/x-template`,
// `speculationrules` — is a data block the HTML spec says a browser must
// not run. Running one is not a harmless no-op: an import map is JSON, and
// JSON evaluated as JavaScript is a SyntaxError on the first `:`, which is
// exactly what the page's real content looks like when it fails.
static void addPageItems(AppManifest& manifest, PageSource& page, const std::string& baseDir,
                         const util::AssetMounts* mounts) {
    for (PageItem& item : page.items) {
        if (item.kind == PageItem::Kind::StyleLink) {
            // One for each link, the same file twice too: a sheet is its
            // link's (Document::parse).
            manifest.stylePaths.push_back(AppLoader::resolvePath(baseDir, item.url, mounts));
            continue;
        }
        if (item.kind != PageItem::Kind::Script) continue;
        if (item.type == "importmap") {
            readImportMap(item.text, baseDir, mounts, manifest.importMap);
            continue;
        }
        const bool isModule = item.type == "module";
        if (!isModule && !isExecutableScriptType(item.type)) {
            // A data block. Skipped deliberately, and said out loud, so a
            // page whose <script type="text/x-template"> never ran does not
            // have to be discovered by its absence.
            LOG_INFO("AppLoader: skipping <script type=\"%s\"> (not executable)", item.type.c_str());
            continue;
        }
        if (util::isInlineURL(item.url)) {
            // Read now, as text of the page: it has no file to be known by.
            // One that cannot be read stays, empty, for the page's classic
            // scripts are counted (document.currentScript).
            manifest.scripts.push_back({{}, AppLoader::loadFile(item.url), isModule});
        } else if (!item.url.empty()) {
            manifest.scripts.push_back({AppLoader::resolvePath(baseDir, item.url, mounts), {}, isModule});
        } else {
            manifest.scripts.push_back({{}, std::move(item.text), isModule, item.line});
        }
    }
}

AppManifest AppLoader::pageManifest(const std::string& html, const std::string& basePath, bool xml,
                                    const util::AssetMounts* mounts) {
    AppManifest manifest;
    manifest.basePath = basePath;
    PageSource page = xml ? readXmlPageSource(html) : readPageSource(html);
    if (std::string base = baseFolderOf(page.base, basePath, mounts); !base.empty()) manifest.basePath = base;
    const std::string baseDir = manifest.basePath;
    addPageItems(manifest, page, baseDir, mounts);
    return manifest;
}

AppManifest AppLoader::loadApp(const std::string& appDir, const util::AssetMounts* mounts) {
    AppManifest manifest;
    std::error_code ec;
    const std::string ext = std::filesystem::path(appDir).extension().string();
    if ((ext == ".js" || ext == ".mjs" || ext == ".cjs" || ext == ".ts" || ext == ".mts" || ext == ".cts" ||
         ext == ".jsx" || ext == ".tsx") &&
        std::filesystem::is_regular_file(appDir, ec)) {
        std::filesystem::path p(appDir);
        manifest.basePath = p.has_parent_path() ? p.parent_path().string() : std::string(".");
        const bool isMod = (ext == ".mjs" || ext == ".mts");
        manifest.scripts.push_back({appDir, {}, /*isModule=*/isMod});
        manifest.htmlPath.clear();
        LOG_INFO("AppLoader: loaded standalone script '%s'", appDir.c_str());
        return manifest;
    }

    // A page file (a navigation's target, an <iframe src="page.html">) is
    // that page, based at its folder; a folder is its index.html.
    if (isPageFile(appDir) && std::filesystem::is_regular_file(appDir, ec)) {
        std::filesystem::path p(appDir);
        manifest.basePath = p.has_parent_path() ? p.parent_path().string() : std::string(".");
        manifest.htmlPath = appDir;
    } else {
        manifest.basePath = appDir;
        manifest.htmlPath = resolvePath(appDir, "index.html", mounts);
    }
    const std::string& baseDir = manifest.basePath;

    std::string html;
    PageSource page;
    if (std::filesystem::exists(manifest.htmlPath, ec)) {
        html = loadFile(manifest.htmlPath);
        page = xmlPageType(manifest.htmlPath).empty() ? readPageSource(html) : readXmlPageSource(html);
        // <base href>: every relative URL of the page resolves against it.
        if (std::string base = baseFolderOf(page.base, manifest.basePath, mounts); !base.empty()) manifest.basePath = base;
    }

    if (html.empty()) {
        std::string entryJs;
        for (const char* candidate : {"server.js", "server.ts", "main.js", "main.ts"}) {
            std::string resolved = resolvePath(baseDir, candidate, mounts);
            if (std::filesystem::exists(resolved, ec)) {
                entryJs = std::move(resolved);
                break;
            }
        }
        if (!entryJs.empty()) {
            manifest.scripts.push_back({entryJs, {}, /*isModule=*/true});
            manifest.htmlPath.clear();
            LOG_INFO("AppLoader: loaded script entry '%s' for '%s'", entryJs.c_str(), appDir.c_str());
            return manifest;
        }
        LOG_ERROR("AppLoader::loadApp: no index.html or server/main script found in '%s'", appDir.c_str());
        return manifest;
    }

    addPageItems(manifest, page, baseDir, mounts);

    LOG_INFO("AppLoader: loaded manifest from '%s' (%zu styles, %zu scripts)",
             appDir.c_str(), manifest.stylePaths.size(), manifest.scripts.size());

    return manifest;
}

} // namespace bro::engine
