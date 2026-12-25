// A document's URL and its navigation (location.href = ..., assign, replace).
// The app's pages are its folder's files under `bro://app/`: the app document
// shows one of them (pageUrl_, the folder's index.html at first), and
// navigating it loads another in its place, as a reload of the app realm.
// An iframe's document navigates its frame alone, a secondary window's its
// window.

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_loader.h"
#include "platform/system_info.h"
#include "util/asset_path.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/remote_asset.h"

#include <filesystem>

namespace bro::engine {

namespace fs = std::filesystem;

namespace {

constexpr const char* kAppUrlRoot = "bro://app/";

std::string percentEncodePath(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (c <= 0x20 || c == '%' || c == '?' || c == '#' || c >= 0x7F) {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

// Whether `path` (lexically normal) lies in `root` (lexically normal).
bool isWithin(const fs::path& path, const fs::path& root) {
    const fs::path rel = path.lexically_relative(root);
    return !rel.empty() && *rel.begin() != "..";
}

}  // namespace

std::string Engine::appUrlForPath(const std::string& path) const {
    if (impl_->appDir_.empty() || path.empty()) return {};
    // Resolved on disk, so both are spelled alike: `d:/x` and `D:\x` are one
    // folder on Windows, as is a symlink and its target.
    auto resolve = [](const std::string& s) {
        std::error_code ec;
        fs::path r = fs::weakly_canonical(fs::absolute(fs::path(std::u8string(s.begin(), s.end())), ec), ec);
        return ec ? fs::absolute(s, ec).lexically_normal() : r;
    };
    std::error_code ec;
    const fs::path root = resolve(impl_->appDir_);
    fs::path p = resolve(path);
    if (p == root) return kAppUrlRoot;
    if (!isWithin(p, root)) return {};
    bool folder = fs::is_directory(p, ec);
    if (!folder && p.filename() == "index.html") {
        p = p.parent_path();
        folder = true;
    }
    if (p == root) return kAppUrlRoot;
    std::string rel = p.lexically_relative(root).generic_string();
    if (folder) rel += '/';
    return kAppUrlRoot + percentEncodePath(rel);
}

std::string Engine::pathForAppUrl(const std::string& url) const {
    return util::pathForAppUrl(url);
}

const std::vector<std::pair<std::string, std::string>>& Engine::pageImportMap() const {
    return impl_->manifest_.importMap;
}

std::string Engine::Impl::pageSource() const {
    if (pageUrl_ == kAppUrlRoot) return appDir_;
    const std::string path = engine_.pathForAppUrl(pageUrl_);
    return path.empty() ? appDir_ : path;
}

AppManifest Engine::Impl::loadPageManifest() const {
    AppManifest manifest = AppLoader::loadApp(pageSource(), &assetMounts_);
    if (displayMode_ != DisplayMode::Server || server_.script.empty()) return manifest;
    // bro-server runs its server script, not the page: index.html's scripts
    // are written for a renderer the server does not have. The script is the
    // app's one unit, a module as a script entry is (AppLoader::loadApp), so
    // it compiles, is harvested and is built as a page unit is.
    manifest.htmlPath.clear();
    manifest.stylePaths.clear();
    manifest.importMap.clear();
    manifest.scripts.clear();
    manifest.scripts.push_back({server_.script, {}, /*isModule=*/true});
    return manifest;
}

bool Engine::navigateDocument(dom::Document* doc, const std::string& url) {
    if (!doc) return false;
    if (util::isHttpUrl(url)) {
        // A folder app is not a browser: the web page goes to the one the
        // system has, and this document stays.
        std::string err;
        if (!platform::systemInfo().openUrl(url, &err)) {
            LOG_WARN("navigation to '%s' failed: %s", url.c_str(), err.c_str());
            return false;
        }
        LOG_INFO("navigation to '%s' opened in the system browser", url.c_str());
        return true;
    }
    // A page of a frame's own making, or a blank one (iframe.cpp); the app's
    // own document is a file of its folder.
    const bool made = util::isObjectURL(url) || url.compare(0, 11, "about:blank") == 0;
    if (IframeDoc* frame = made ? impl_->iframes_->forDocument(doc) : nullptr) {
        dom::Element* frameEl = frame->element.get();
        if (frameEl) impl_->iframes_->navigate(frameEl, url);
        return frameEl != nullptr;
    }
    WindowHost* const host = impl_->windowHosts_->forDocument(doc);
    if (host && made) {
        impl_->windowHosts_->navigate(host->id, url);
        return true;
    }
    const std::string path = pathForAppUrl(url);
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) {
        LOG_WARN("navigation to '%s': not a page of the app", url.c_str());
        return false;
    }
    if (doc == impl_->document_.get()) {
        impl_->pageUrl_ = url;
        requestAppReload();
        return true;
    }
    if (host) {
        impl_->windowHosts_->navigate(host->id, path + url.substr(std::min(url.size(), url.find_first_of("?#"))));
        return true;
    }
    if (IframeDoc* frame = impl_->iframes_->forDocument(doc)) {
        if (dom::Element* frameEl = frame->element.get()) {
            impl_->iframes_->navigate(frameEl, path + url.substr(std::min(url.size(), url.find_first_of("?#"))));
            return true;
        }
    }
    LOG_WARN("navigation to '%s': this document cannot navigate", url.c_str());
    return false;
}

}  // namespace bro::engine
