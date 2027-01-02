#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_runtime.h"
#include "engine/default_styles.h"
#include "engine/page_source.h"
#include "engine/replaced_elements.h"

#include "a11y/a11y_bridge.h"
#include "engine/host_runtime_bridge.h"
#include "dom/declarative_shadow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/selected_content.h"
#include "layout/draw_traversal.h"
#include "layout/element_ref_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "platform/desktop_platform.h"
#include "platform/window.h"
#include "util/asset_path.h"
#include "util/boot_trace.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/subresource_access.h"

#include <broaudio/engine.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

namespace bro::engine {

void Engine::Impl::initAppRealm() {
    if (!isBuildOnly() && appHtmlOverride_.empty()) hostBridge().preparePage(engine_);
    // Read again on every reload and navigation; at launch, construct's read.
    if (!manifestFresh_) manifest_ = loadPageManifest();
    manifestFresh_ = false;
    util::setAssetPathContext(manifest_.basePath, &assetMounts_);
    std::string html;
    if (!appHtmlOverride_.empty()) {
        html = appHtmlOverride_;
        manifest_.scripts.clear();
        manifest_.stylePaths.clear();
    } else if (!manifest_.htmlPath.empty()) {
        html = AppLoader::loadFile(manifest_.htmlPath);
    }
    if (html.empty()) {
        if (!manifest_.scripts.empty()) {
            html = "<!DOCTYPE html><html><head><title>Bro</title></head><body></body></html>";
        } else {
            throw std::runtime_error("Failed to load index.html from " + appDir_);
        }
    }

    drawTraversal_->setBasePath(manifest_.basePath);
    drawTraversal_->setViewport(engine_.contentWidth(), engine_.contentHeight(), 0);

    // Each linked sheet stays its own sheet, based at its own directory, so
    // its relative url()s resolve against it rather than the document.
    std::vector<dom::Document::AuthorSheet> authorStyles;
    failedSheets_.clear();
    for (auto& cssPath : manifest_.stylePaths) {
        std::optional<std::string> fetched = AppLoader::readFile(cssPath);
        if (!fetched) failedSheets_.push_back(cssPath);
        // (An empty one too: the i-th is the i-th link's.)
        authorStyles.push_back({fetched.value_or(std::string()), AppLoader::folderOf(cssPath), cssPath});
    }

    // <template> elements parse like everything else: the tree
    // builder puts their children in the inert content fragment
    // (Document::appendParsed), so the app document needs no pre-pass.
    // Tear down any prior accessibility bridge before replacing document_ so it
    // never holds a dangling Document* during parsing or font loading.
    if (a11yBridge_) {
        a11yBridge_->shutdown();
        a11yBridge_.reset();
    }
    document_ = std::make_unique<dom::Document>();
    document_->setScrollAbsorber(&layerScrollAbsorber_);
    document_->enableScrollMotion();
    document_->setBasePath(manifest_.basePath);
    document_->setPageFile(appHtmlOverride_.empty() ? manifest_.htmlPath : std::string());
    document_->setImportMap(manifest_.importMap);
    document_->setMediaViewport(static_cast<float>(engine_.contentWidth()),
                                static_cast<float>(engine_.contentHeight()));
    document_->setMediaColorScheme(engine_.effectiveColorScheme());
    document_->setViewerPrefs(engine_.viewerPrefs());
    document_->setMediaResolution(deviceScale_.ratio);
    // A linked sheet's relative url()s name files beside the sheet: the
    // cascade rewrites them to the resolved path as it adds the sheet.
    document_->cascade().setUrlRebaser([this](const std::string& url, const std::string& base) {
        return AppLoader::resolvePath(base, url, &assetMounts_);
    });
    document_->cascade().setImportResolver(
        [this](const std::string& url, const std::string& base, std::string& importedBase) {
        // Relative to the importing sheet (its directory), else the document.
        std::string path = AppLoader::resolvePath(
            base.empty() ? document_->basePath() : base, url, &assetMounts_);
        importedBase = AppLoader::folderOf(path);
        // The sheet named the file or URL: the host's access gate decides
        // whether it may be read or fetched (util/subresource_access.h).
        if (const std::string refused = util::isInlineURL(path) ? std::string() : util::subresourceRefusal(path);
            !refused.empty()) {
            LOG_WARN("@import: %s", refused.c_str());
            return std::string();
        }
        std::string css = AppLoader::loadFile(path);
        if (css.empty()) {
            LOG_WARN("@import: failed to load '%s' (resolved to '%s')",
                     url.c_str(), path.c_str());
        }
        return css;
    });
    if (const std::string type = xmlPageType(manifest_.htmlPath); appHtmlOverride_.empty() && !type.empty()) {
        document_->setXml(true);
        document_->setContentType(type);
    }
    document_->parse(html, authorStyles, kDefaultStyles);
    dom::attachDeclarativeShadowRoots(document_.get());
    dom::fillSelectedContents(document_.get());
    document_->setReadyState("loading");
    document_->setUrl(pageUrl_);

    if (window_) {
        // bro.json's "title" fixes the title; otherwise the window follows
        // the page's title, live, and shows the app's name while it has none.
        auto apply = [this](const std::string& t) {
            if (window_) window_->setTitle(t.empty() ? fallbackTitle_ : t);
        };
        if (!titleOverride_.empty()) {
            window_->setTitle(titleOverride_);
        } else {
            apply(document_->title());
            document_->setTitleListener(apply);
        }
    }

    loadCustomFonts();
    if (document_) {
        ensureReplacedElements(document_->documentElement());
        layout::ElementRefAdapter::setHoveredElement(input_.hoveredElement.get());
        document_->setTransitionManager(&transitionManager_, clock_.now());
        animationManager_.setKeyframes(&document_->cascade().keyframes());
        document_->setAnimationManager(&animationManager_);
        document_->setWebAnimationManager(&webAnimationManager_);
        document_->resolveStyles();
        document_->performLayout(static_cast<float>(engine_.contentWidth()),
                                 static_cast<float>(engine_.contentHeight()), *textMetrics_);
        updateDocumentHeight();
        util::bootMark("page laid out");
        a11yBridge_ = std::make_unique<a11y::AccessibilityBridge>();
        void* a11yNativeWin = nullptr;
#if defined(_WIN32)
        if (window_) a11yNativeWin = platform::desktop::hwndOf(window_.get());
#endif
        a11yBridge_->initialize(document_.get(), a11yNativeWin);
    }

    // bro-server runs its server script, not the page: index.html's scripts
    // are written for a renderer the server does not have, and a throw there
    // is no failure of the server's. The server script (loadPageManifest) or
    // a script-entry app's own (no index.html; its server.js / main.js, so
    // htmlPath is empty) runs here, as the app's unit.
    const bool serverSkipsPage = displayMode_ == DisplayMode::Server &&
                                 !manifest_.htmlPath.empty();
    if (serverSkipsPage && !manifest_.scripts.empty()) {
        LOG_INFO("bro-server: not running the %zu page script(s) of '%s'",
                 manifest_.scripts.size(), manifest_.htmlPath.c_str());
    }
    if (!manifest_.scripts.empty() && !serverSkipsPage) {
        const std::vector<PageScriptUnit> units = engine_.pageScriptUnits();
        if (!aotBuildDir_.empty()) {
            // `bro-headless --aot-build`: this realm is the one the units are
            // compiled against, and none of them runs.
            if (!hostBridge().buildAppAot(engine_, units, aotBuildDir_)) engine_.setTestFailure(true);
        } else if (!codeCacheBuild_.outDir.empty()) {
            // `--build-code-cache`: compile every unit's `.bzc` + `.mod` with
            // launch-identical keys without running any script.
            if (!hostBridge().buildAppCodeCache(engine_, units, codeCacheBuild_)) engine_.setTestFailure(true);
        } else {
            hostBridge().beginAotUnitRuns();
            // The classic scripts run while the document is loading; parsing
            // is then over (readiness "interactive"), and the module scripts,
            // deferred on the web, run before DOMContentLoaded.
            for (const auto& unit : units) {
                if (!unit.classicScripts.empty()) {
                    runClassicScripts(unit.code, unit.name);
                    continue;
                }
                if (document_) dom::advanceDocumentReadiness(document_.get(), "interactive");
                if (!hostBridge().evalAppScript(engine_, unit.code, unit.name, unit.moduleFile,
                                                  ScriptGoal::Module)) {
                    engine_.setTestFailure(true);
                }
            }
        }
    }

    // A compile begun at launch that no run took (nothing should be left).
    hostBridge().discardAppScriptCompile();
    fireLinkedSheetEvents();

    engine_.dispatchDocumentReadyEvents();
}

// Only the FIRST unit compiles ahead: it is compiled against the realm as it
// stands before any of the page's scripts ran, which is the realm its compile
// at run time would see too. A later unit may import a module an earlier one
// published, so its compile has to wait for that run.
void Engine::Impl::beginPageCompile() {
    if (!appHtmlOverride_.empty()) return;
    // The page's scripts are fetched here, before any realm installs the
    // access policy: install it now, so a script over http is asked of the
    // app's `net` like every later load rather than fetched unasked.
    hostBridge().installAccessPolicy();
    if (!isBuildOnly() && hostBridge().pageWaitsForRealm(engine_)) return;
    manifest_ = loadPageManifest();
    manifestFresh_ = true;
    util::setAssetPathContext(manifest_.basePath, &assetMounts_);
    // Before the script's globals and compile: the device takes ~90 ms, and
    // the page's first <video> asks for it as soon as the GPU is up.
    beginAudioWarmup();
    if (isBuildOnly()) return;
    const std::vector<PageScriptUnit> units = engine_.pageScriptUnits();
    if (units.empty()) return;
    hostBridge().startAppScriptCompile(engine_, units[0].code, units[0].name, units[0].moduleFile,
                                       pageUnitGoal(units[0].classicScripts));
}

// A page that plays sound opens the audio device on its first <video> or
// <audio>, as ensureReplacedElements meets it before the script runs: about
// 90 ms on macOS (CoreAudio), and every millisecond of it before the first
// frame of a player opened with a file. So a windowed page whose markup has
// one opens the device on a thread as soon as the page is known (beginPageCompile),
// while the script's globals are installed and the GPU comes up,
// and audioEngine() takes what it made. After the window, so the window system and
// events are up and the audio subsystem's init has nothing on this thread to
// race. A page that makes its media from script opens the device when it
// first asks, as before; a page with none never opens it.
void Engine::Impl::beginAudioWarmup() {
    if (displayMode_ != DisplayMode::Windowed || audioEngine_ || audioWarm_.valid()) return;
    if (!appHtmlOverride_.empty() || manifest_.htmlPath.empty()) return;
    std::string html = AppLoader::loadFile(manifest_.htmlPath);
    for (char& c : html) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (html.find("<video") == std::string::npos && html.find("<audio") == std::string::npos) return;
    audioWarm_ = std::async(std::launch::async, [cfg = audioDeviceConfig()] {
        auto engine = std::make_unique<broaudio::Engine>();
        if (!engine->init(cfg)) engine->initHeadless();
        return engine;
    });
}

// Each <link rel=stylesheet> of the page fires `load`, or `error` when its
// sheet could not be read or fetched (refused included), as HTML fires them
// once the fetch is over; the page goes on without the sheet. Each <style>
// that has a sheet fires `load`.
void Engine::Impl::fireLinkedSheetEvents() {
    if (!document_) return;
    std::vector<dom::ElementHandle> links;
    for (dom::Element* el : document_->querySelectorAll("link[href], style")) {
        if (el->tagName() == "STYLE") {
            if (document_->hasOwnedSheet(el)) links.emplace_back(document_.get(), el);
            continue;
        }
        std::string rel = " " + el->getAttribute("rel") + " ";
        for (char& c : rel) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (char& c : rel) if (c == '\t' || c == '\n' || c == '\r' || c == '\f') c = ' ';
        if (rel.find(" stylesheet ") == std::string::npos) continue;
        links.emplace_back(document_.get(), el);
    }
    for (auto& handle : links) {
        dom::Element* el = handle.get();
        if (!el) continue;
        const std::string path = AppLoader::resolvePath(manifest_.basePath, el->getAttribute("href"), &assetMounts_);
        const bool failed = std::find(failedSheets_.begin(), failedSheets_.end(), path) != failedSheets_.end();
        const bool linked = failed || el->tagName() == "STYLE" ||
            std::find(manifest_.stylePaths.begin(), manifest_.stylePaths.end(), path) != manifest_.stylePaths.end();
        if (!linked) continue;
        dom::Event evt(failed ? "error" : "load", false, false);
        evt.setIsTrusted(true);
        engine_.dispatchElementEvent(el, evt);
    }
}

const std::string& Engine::documentReadyState() const {
    static const std::string kLoading = "loading";
    return impl_->document_ ? impl_->document_->readyState() : kLoading;
}

void Engine::dispatchDocumentReadyEvents() {
    if (!impl_->document_ || impl_->document_->readyState() == "complete") return;
    dom::completeDocumentLoad(impl_->document_.get(), [this] {
        if (impl_->isBuildOnly()) return;
        hostBridge().runQueuedTasks();
        if (impl_->document_) impl_->iframes_->syncDocument(impl_->document_.get());
    });
    noteDocumentLoaded();  // the next presented frame is the page's first

    impl_->mediaEventsArmed_ = true;
}

} // namespace bro::engine
