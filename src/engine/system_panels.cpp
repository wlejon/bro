// System panels: SystemPanels (system_panels.h), and the Engine side of them —
// drawing them, the menu actions, and the splash's frame pump.

#include "engine/system_panels.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/inspector.h"
#include "engine/splash_status.h"
#include "engine/host_runtime_bridge.h"
#include "engine/default_styles.h"
#include "engine/app_loader.h"
#include "layout/box.h"
#include "layout/layout_node_adapter.h"
#include "engine/replaced_elements.h"
#include "engine/settings.h"
#include "engine/key_mapping.h"
#include "engine/overflow.h"
#include "platform/keys.h"
#include "platform/wheel.h"
#include "platform/window_system.h"
#include "render/renderer.h"
#include "render/recording_renderer.h"
#include "render/skia_backend.h"
#include "layout/draw_traversal.h"
#include "layout/skia_text_metrics.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "canvas/canvas_scene.h"
#include "platform/window.h"
#include "platform/event_loop.h"
#include "scene/scene_renderer.h"
#include "util/boot_trace.h"
#include "engine/layout_pipeline.h"
#include "render/skia_gpu.h"
#include "render/vulkan_context.h"
#include "render/vulkan_frames.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkImage.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkSurface.h>

#include "util/exe_dir.h"
#include "util/log.h"
#include "util/time.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <regex>
#include <thread>

namespace fs = std::filesystem;

namespace bro::engine {

SystemDocument::SystemDocument() = default;
SystemDocument::~SystemDocument() = default;
SystemDocument::SystemDocument(SystemDocument&&) noexcept = default;
SystemDocument& SystemDocument::operator=(SystemDocument&&) noexcept = default;

SystemPanels::SystemPanels(Engine& engine) : engine_(engine) {}
SystemPanels::~SystemPanels() = default;

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void SystemPanels::init() {
    // Load app-specific system panels first (app dir takes priority)
    std::string appSystemDir = engine_.manifest().basePath + "/system";
    loadDir(appSystemDir);

    // Load global system panels, skipping any already provided by the app:
    // the project's /system mount, else the one shipped with bro (beside the
    // executable, as the build tree mirrors it too, or in a macOS bundle's
    // Contents/Resources). Never the working directory's: an app launched from
    // a shell standing in bro's checkout, or in any folder with a system/ in
    // it, loaded those panels — a packaged ffmpeg-bro compiled bro's nine for
    // 5.4 s before its first frame.
    std::string globalSystemDir = engine_.assetMounts().resolve("/system");
    if (globalSystemDir.empty()) globalSystemDir = util::engineResourceDir() + "/system";
    loadDir(globalSystemDir);

    // Move the splash panel to the end so it renders on top of everything
    // (menu bar included) and receives hit-tests first during startup.
    std::stable_partition(docs_.begin(), docs_.end(),
        [](const SystemDocument& d) { return d.group != "splash"; });
}

void SystemPanels::destroy() {
    for (auto& doc : docs_) {
        if (doc.animations) doc.animations->clear();  // their records name its elements
        // Its compartment (realm, grants' view, membrane entries) goes first.
        if (doc.document) engine_.hostBridge().destroyCompartmentForDocument(doc.document.get());
        doc.document.reset();
        doc.animations.reset();
    }
    docs_.clear();
}

// ---------------------------------------------------------------------------
// Panel loading
// ---------------------------------------------------------------------------

void SystemPanels::loadDir(const std::string& systemDir) {
    std::error_code ec;
    if (!fs::is_directory(systemDir, ec)) {
        LOG_INFO("System panels: no system directory at '%s'", systemDir.c_str());
        return;
    }

    scanDir(systemDir, "");

    // Default: prefer "settings/video" as initial active, else first found
    for (auto& d : docs_) {
        if (!d.group.empty()) {
            d.active = false;
            if (activePanel_.empty() || d.name == "settings/video") {
                if (!activePanel_.empty()) {
                    for (auto& q : docs_) {
                        if (q.name == activePanel_) q.active = false;
                    }
                }
                activePanel_ = d.name;
                d.active = true;
            }
        }
    }

    LOG_INFO("System panels: found %zu panel(s)", docs_.size());
}

void SystemPanels::loadVisible() {
    for (auto& doc : docs_) {
        if (doc.loaded) continue;
        // The Profiles panel watches for the devices its rules name, shown
        // or not (profiles-panel.js): it is built as soon as there are rules.
        const bool watcher = doc.name == "settings/profiles" && engine_.settings() && [&] {
            const std::string rules = engine_.settings()->getString("profiles.rules");
            return !rules.empty() && rules != "[]";
        }();
        if (visible(doc) || watcher) load(doc);
    }
}

void SystemPanels::scanDir(const std::string& baseDir, const std::string& relPath) {
    std::error_code ec;
    std::string dirPath = relPath.empty() ? baseDir : baseDir + "/" + relPath;

    std::vector<fs::directory_entry> entries;
    for (const auto& entry : fs::directory_iterator(dirPath, ec)) {
        entries.push_back(entry);
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return a.path().filename().string() < b.path().filename().string();
    });

    for (const auto& entry : entries) {
        if (entry.is_directory()) {
            // A subdirectory containing its own bro.json is a self-contained
            // bro app shipped under system/ (e.g. system/projects/, the
            // built-in project manager, and system/skeletons/<name>/), not
            // an overlay panel. Skip it so its DOM is not loaded twice.
            if (fs::exists(entry.path() / "bro.json", ec)) continue;
            std::string subName = entry.path().filename().string();
            std::string subRel = relPath.empty() ? subName : relPath + "/" + subName;
            scanDir(baseDir, subRel);
            continue;
        }

        if (entry.path().extension() != ".html") continue;

        std::string stem = entry.path().stem().string();
        std::string fullRel = relPath.empty() ? stem : relPath + "/" + stem;

        // Skip if a panel with this name was already loaded (app override)
        bool duplicate = false;
        for (const auto& d : docs_) {
            if (d.name == fullRel) { duplicate = true; break; }
        }
        if (duplicate) continue;

        SystemDocument doc;
        doc.name = fullRel;
        doc.htmlPath = entry.path().string();
        doc.dirPath = dirPath;

        // Assign tab label and group based on panel path
        if (fullRel == "perf") {
            doc.tabLabel = "";
            doc.group = "perf";
        } else if (fullRel == "nav") {
            doc.tabLabel = "";
            doc.group = "nav";
        } else if (fullRel == "menu") {
            doc.tabLabel = "";
            doc.group = "menu";
        } else if (fullRel == "inspector") {
            doc.tabLabel = "";
            doc.group = "inspector";
        } else if (fullRel == "splash") {
            doc.tabLabel = "";
            doc.group = "splash";
        } else if (fullRel == "status") {
            doc.tabLabel = "";
            doc.group = "status";
        } else if (fullRel == "captions") {
            doc.tabLabel = "";
            doc.group = "captions";
        } else if (fullRel.rfind("settings/", 0) == 0) {
            doc.group = "settings";
            std::string leaf = stem;
            if (!leaf.empty()) leaf[0] = static_cast<char>(toupper(leaf[0]));
            doc.tabLabel = leaf;
            doc.active = false;
        } else {
            doc.tabLabel = fullRel;
            doc.group = "";
        }

        docs_.push_back(std::move(doc));
    }
}

void SystemPanels::load(SystemDocument& liveDoc) {
    liveDoc.loaded = true;
    const std::string& dirPath = liveDoc.dirPath;
    std::string html = AppLoader::loadFile(liveDoc.htmlPath);
    if (html.empty()) return;

    Engine& engine = engine_;
    const float vpW = static_cast<float>(engine.viewportWidth());
    const float vpH = static_cast<float>(engine.viewportHeight());

    // The author CSS: <link rel=stylesheet href> files (resolved like
    // <script src>, so panels share a stylesheet) and <style> blocks, in
    // document order.
    std::string authorStyles;
    {
        std::regex styleRe(R"(<style[^>]*>([\s\S]*?)</style>|<link([^>]*)>)",
                           std::regex_constants::icase);
        std::regex relRe(R"(rel\s*=\s*["']?stylesheet)", std::regex_constants::icase);
        std::regex hrefRe(R"(href\s*=\s*["']([^"']+)["'])", std::regex_constants::icase);
        auto begin = std::sregex_iterator(html.begin(), html.end(), styleRe);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it) {
            if ((*it)[1].matched) {
                authorStyles += (*it)[1].str() + "\n";
                continue;
            }
            const std::string attrs = (*it)[2].str();
            std::smatch href;
            if (!std::regex_search(attrs, relRe) || !std::regex_search(attrs, href, hrefRe)) continue;
            const std::string path = AppLoader::resolvePath(dirPath, href[1].str(), &engine_.assetMounts());
            std::string css = AppLoader::loadFile(path);
            if (css.empty()) LOG_WARN("System panel '%s': stylesheet %s not found", liveDoc.name.c_str(), path.c_str());
            authorStyles += css + "\n";
        }
    }

    // Parse HTML — UA defaults at UserAgent origin, inline styles at Author
    liveDoc.document = std::make_unique<dom::Document>();
    // Its transitions and animations, on the engine's clock, as a
    // sub-document's (engine/sub_doc_animations.h).
    liveDoc.animations = std::make_unique<SubDocAnimations>();
    liveDoc.animations->attach(liveDoc.document.get(), [&engine] { return engine.clock().now(); });
    liveDoc.document->setMediaViewport(vpW, vpH);
    liveDoc.document->setMediaColorScheme(engine.effectiveColorScheme());
    liveDoc.document->setViewerPrefs(engine.viewerPrefs(true));
    liveDoc.document->setMediaResolution(engine.displayScale());
    liveDoc.document->parse(html, authorStyles, kDefaultStyles);

    // Initial layout — shared engine text metrics (same renderer/fontManager
    // as the app document; system panels are just additional documents).
    liveDoc.document->resolveStyles();
    liveDoc.document->performLayout(vpW, vpH, *engine.textMetrics());

    LOG_INFO("System panels: loaded panel '%s'", liveDoc.name.c_str());

    // Initialize replaced elements
    ensureReplacedElements(liveDoc.document->documentElement(), engine.renderer(),
                           engine.audioEngineSource());

    // Stash base path on the document so drawing and script resolution can
    // use it.
    liveDoc.document->setBasePath(dirPath);

    // Extract and execute scripts, external (src=) and inline, in document order.
    std::vector<engine::ScriptEntry> scripts;
    {
        std::regex scriptRe(R"(<script([^>]*)>([\s\S]*?)</script>)",
                            std::regex_constants::icase);
        std::regex srcRe(R"(src\s*=\s*["']([^"']+)["'])",
                         std::regex_constants::icase);
        std::regex moduleRe(R"(type\s*=\s*["']module["'])",
                            std::regex_constants::icase);
        auto begin = std::sregex_iterator(html.begin(), html.end(), scriptRe);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it) {
            std::string attrs = (*it)[1].str();
            std::string body = (*it)[2].str();
            if (std::regex_search(attrs, moduleRe)) {
                LOG_WARN("System panel '%s': <script type=module> not supported, skipping",
                         liveDoc.name.c_str());
                continue;
            }

            std::smatch srcMatch;
            if (std::regex_search(attrs, srcMatch, srcRe)) {
                std::string resolved = AppLoader::resolvePath(dirPath, srcMatch[1].str(),
                                                               &engine.assetMounts());
                scripts.push_back({resolved, {}, false});
            } else if (!body.empty()) {
                scripts.push_back({{}, body, false});
            }
        }
    }

    if (!scripts.empty()) {
        engine.hostBridge().runHostSubDocScripts(engine, liveDoc.document.get(),
                                               scripts, dirPath, dirPath, false);
        ensureReplacedElements(liveDoc.document->documentElement(), engine.renderer(),
                               engine.audioEngineSource());
    }

    // Re-layout after replaced elements attach and scripts run
    liveDoc.document->resolveStyles();
    liveDoc.document->performLayout(vpW, vpH, *engine.textMetrics());

    // Every panel is listed from startup, so a script that queries the
    // panel list (the preferences nav building its tabs) sees the full set.
    engine.hostBridge().triggerPanelsReady(liveDoc.document.get());
}

// ---------------------------------------------------------------------------
// Visibility
// ---------------------------------------------------------------------------

bool SystemPanels::visible(const SystemDocument& doc) const {
    if (doc.group == "perf") return perfVisible_;
    if (doc.group == "nav") return settingsVisible_;
    if (doc.group == "settings") return settingsVisible_ && doc.active;
    if (doc.group == "menu") return engine_.menuBar().visible;
    if (doc.group == "inspector") return engine_.inspector().visible();
    if (doc.group == "splash") return engine_.splash().splashVisible();
    if (doc.group == "status") return engine_.splash().statusVisible();
    if (doc.group == "captions") return engine_.captionsShown();
    return false;
}

bool SystemPanels::isHidden(const dom::Document* doc) const {
    if (!doc) return false;
    for (const auto& d : docs_) {
        if (d.document.get() == doc) return !visible(d);
    }
    return false;
}

bool SystemPanels::anyVisible() const {
    const SplashStatus& splash = engine_.splash();
    return perfVisible_ || settingsVisible_ || engine_.menuBar().visible
        || engine_.inspector().visible() || splash.splashVisible() || splash.statusVisible()
        || engine_.captionsShown();
}

void SystemPanels::togglePerf() {
    perfVisible_ = !perfVisible_;
    dirty_ = true;
    LOG_INFO("System perf %s", perfVisible_ ? "visible" : "hidden");
}

void SystemPanels::toggleSettings() {
    settingsVisible_ = !settingsVisible_;
    dirty_ = true;
    LOG_INFO("System settings %s", settingsVisible_ ? "visible" : "hidden");
}

void SystemPanels::show(const std::string& name) {
    std::string targetGroup;
    for (auto& d : docs_) {
        if (d.name == name) {
            targetGroup = d.group;
            break;
        }
    }
    if (targetGroup.empty()) return;

    for (auto& d : docs_) {
        if (d.group == targetGroup) {
            d.active = (d.name == name);
            if (d.active && d.document) {
                d.document->markDirty();
            }
        }
    }
    activePanel_ = name;
    dirty_ = true;
}

// ---------------------------------------------------------------------------
// Tick, layout, resize
// ---------------------------------------------------------------------------

void SystemPanels::tick(double nowMs) {
    // A panel shown since the last frame is built here, at the top of a frame,
    // never from inside the script or input handler that asked for it.
    loadVisible();
    engine_.splash().tick(nowMs);

    // Each panel's transitions and animations, as a sub-document's
    // (tickSubDoc): a dirty shown one resolved and ticked with the frame even
    // when nothing lays it out (a headless advanceTime), and their events
    // delivered here, at the start of the frame.
    for (auto& doc : docs_) {
        if (!doc.document || !doc.animations) continue;
        if (anyVisible() && visible(doc) && doc.document->documentElement() && doc.document->isDirty()) {
            doc.document->resolveStyles();
            doc.animations->tick(doc.document.get(), doc.document->animationTime());
            doc.animations->markForNextPass();
        }
        doc.animations->deliverEvents();
    }

    if (!anyVisible()) return;

    for (auto& doc : docs_) {
        if (visible(doc) && doc.document && doc.document->isDirty()) {
            dirty_ = true;
            break;
        }
    }
}

void SystemPanels::stageCanvases() {
    if (!anyVisible()) return;
    for (auto& doc : docs_) {
        if (!visible(doc)) continue;
        for (auto& scene : doc.canvasScenes) {
            if (scene) scene->stageCommandsForRaster();
        }
    }
}

void SystemPanels::layout(layout::SkiaTextMetrics& metrics) {
    const float vpW = static_cast<float>(engine_.viewportWidth());
    const float vpH = static_cast<float>(engine_.viewportHeight());
    for (auto& doc : docs_) {
        if (!visible(doc) || !doc.document) continue;
        if (!doc.document->isDirty()) continue;
        engine_.impl().noteHoverRecheck();  // laid out again: what is under a still pointer
        // Controls a script added since (a <select> a panel builds) get theirs.
        if (doc.document->isStructureDirty())
            ensureReplacedElements(doc.document->documentElement(), engine_.renderer(), engine_.audioEngineSource());
        doc.document->resolveStyles();
        // Its transitions and animations, after the resolve that starts
        // them, at the time it resolved at (as a sub-document's record).
        if (doc.animations) doc.animations->tick(doc.document.get(), doc.document->animationTime());
        doc.document->performLayout(vpW, vpH, metrics);
        doc.document->clearDirty();
        // What is animating lays out again next frame, and what just
        // finished settles.
        if (doc.animations) doc.animations->markForNextPass();
    }
}

void SystemPanels::resize(int w, int h) {
    dirty_ = true;
    for (auto& doc : docs_) {
        if (doc.document) {
            doc.document->setMediaViewport(static_cast<float>(w), static_cast<float>(h));
            doc.document->resolveStyles();
            doc.document->performLayout(static_cast<float>(w), static_cast<float>(h),
                                        *engine_.textMetrics());
        }
    }
    notify("", "__onResize");
}

void SystemPanels::notify(const std::string& who, const char* hook) {
    for (auto& doc : docs_) {
        if (!doc.document) continue;
        if (!who.empty() && doc.name != who && doc.group != who) continue;
        engine_.hostBridge().triggerPanelHook(doc.document.get(), hook);
    }
    dirty_ = true;
}

// ---------------------------------------------------------------------------
// Engine: menu actions + re-render notification
// ---------------------------------------------------------------------------

void Engine::triggerMenuAction(const std::string& id) {
    if (id == "__system.preferences") { impl_->systemPanels_->toggleSettings(); return; }
    if (id == "__system.quit") { impl_->running_ = false; return; }
    if (id == "__system.inspector") { impl_->inspector_->toggle(); return; }
    if (id == "__system.togglePerf") {
        impl_->systemPanels_->togglePerf();
        // Debug → Perf HUD item shows a checkmark when the overlay is open.
        if (auto* item = impl_->menuBar_.find("__system.togglePerf")) {
            item->checked = impl_->systemPanels_->perfVisible();
            impl_->menuBar_.dirty = true;
            onMenuChanged();
        }
        return;
    }
    impl_->menuBar_.triggerHandler(id);
}

void Engine::onMenuChanged() {
    impl_->systemPanels_->markDirty();
    // Visibility may have flipped — the app doc's usable height depends on
    // contentTop(). Re-run the resize path so innerHeight, layout, scroll
    // clamp, and the resize event all update in lockstep.
    handleResize(impl_->viewportWidth_, impl_->viewportHeight_);
    impl_->systemPanels_->notify("menu", "__onMenuChanged");
    impl_->menuBar_.dirty = false;
}

// ---------------------------------------------------------------------------
// Engine: the splash's frame pump
// ---------------------------------------------------------------------------

void Engine::Impl::renderSplashImmediate(bool advanceFrame) {
    if (!renderer_ || !window_) return;
    auto* skia = dynamic_cast<render::SkiaRenderer*>(renderer_.get());
    if (!skia) return;

    render::CommandBuffer sysCmds;
    recordSystemPanelLayers(sysCmds, viewportWidth_, viewportHeight_);

    if (advanceFrame) beginGpuFrame();
    skia->beginFrame(viewportWidth_, viewportHeight_);
    skia->setDeviceScale(deviceScale_.render);
    std::vector<UILayer> systemLayers;
    replaySystemPanelLayers(skia, sysCmds,
                            raster_.screenshotSystemPool, raster_.screenshotSystemPoolW,
                            raster_.screenshotSystemPoolH,
                            deviceScale_.toDevice(viewportWidth_),
                            deviceScale_.toDevice(viewportHeight_),
                            systemLayers);
    skia->setDeviceScale(1.0f);
    skia->endFrame();

    beginFrameComposite();
    compositeLayers(systemLayers);
    presentWhat_ = "splash";
    nestedPresent_ = !advanceFrame;
    presentCurrentFrame();
    nestedPresent_ = false;
    presentWhat_ = "frame";
    if (advanceFrame) platform::pumpEvents();
}

const std::string& Engine::appTitle() const { return impl_->titleOverride_.empty() ? impl_->fallbackTitle_ : impl_->titleOverride_; }

bool Engine::runLoopRunning() const { return impl_->running_; }

// The window was resized while the page thread is busy: the panels are laid
// out at the new size now, and the page when it is next safe to (a boot
// frame, or the run loop's next frame), since its resize runs its listeners.
void Engine::Impl::syncBusyViewport() {
    int w = 0, h = 0;
    window_->getSize(w, h);
    if (w <= 0 || h <= 0 || (w == viewportWidth_ && h == viewportHeight_)) return;
    viewportWidth_ = w;
    viewportHeight_ = h;
    updateDeviceScale();
    systemPanels_->resize(w, h);
    pageResizePending_ = true;
    util::bootMark("busy resize", std::to_string(w) + "x" + std::to_string(h));
}

void Engine::presentBusySplash(bool advanceFrame) {
    if (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_ || !impl_->renderer_ || !impl_->splash_->splashVisible()) return;
    // The page's layout pass may be on its worker, with the text metrics and
    // the recording renderer the panels lay out and record with.
    if (impl_->layoutPipeline_ && !impl_->layoutPipeline_->isIdle()) return;
    // Not from inside a call into the Skia context (it would be re-entered
    // mid-operation); nothing waits holding it, so this is a guard.
    if (impl_->skiaGpu_ && impl_->skiaGpu_->heldByThisThread()) return;
    const double now = util::currentTimeMs();
    if (now - impl_->lastBusySplashMs_ < 15.0) return;
    impl_->lastBusySplashMs_ = now;
    // A frame needs a slot begun to draw within.
    if (impl_->vulkanContext_ && impl_->vulkanContext_->frames().frameSerial() == 0) advanceFrame = true;
    impl_->syncBusyViewport();
    impl_->splash_->tickText(now);
    impl_->renderSplashImmediate(advanceFrame);
    // The frame this one interrupted records the panels again before it ends,
    // not the panels as it last recorded them.
    impl_->systemPanels_->markDirty();
}

void Engine::pumpSplashFrame(double dtMs) {
    if (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_ || !impl_->renderer_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return;
    }
    double now = util::currentTimeMs();
    if (impl_->eventLoop_) {
        impl_->eventLoop_->pollEvents();
    } else {
        platform::pumpEvents();
    }
    impl_->fireFrameCallbacks(dtMs > 0.0 ? dtMs : 16.67);
    impl_->systemPanels_->tick(now);
    impl_->systemPanels_->stageCanvases();
    impl_->renderSplashImmediate();
}

void Engine::pumpEventsOnly() {
    if (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        return;
    }
    if (impl_->eventLoop_) {
        impl_->eventLoop_->pollEvents();
    } else {
        platform::pumpEvents();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
}

// ---------------------------------------------------------------------------
// Engine: drawing the panels
// ---------------------------------------------------------------------------

void Engine::Impl::drawSystemPanelDoc(render::Renderer* renderer,
                                layout::DrawTraversal& traversal,
                                SystemDocument& doc,
                                int vpW, int vpH) {
    if (!renderer || !doc.document) return;

    auto* recorder = dynamic_cast<render::RecordingRenderer*>(renderer);
    // Panels are one surface each: their canvases draw inline.
    traversal.setLayerBreakCallback([renderer, recorder](const layout::DrawTraversal::LayerBreak& lb) {
        if (!renderer || !std::holds_alternative<render::CanvasLayerSource>(lb.source)) return;
        auto* scene = static_cast<canvas::CanvasScene*>(lb.element->canvasScene());
        const float x = lb.quad.x, y = lb.quad.y, w = lb.quad.w, h = lb.quad.h;
        if (!scene || w <= 0 || h <= 0) return;
        if (recorder) {
            recorder->recordBlitCanvasInline(scene, x, y, w, h);
            return;
        }
        scene->flushStaged();
        auto img = scene->displayImage();
        if (!img) return;
        auto* c = renderer->getCanvas();
        if (!c) return;
        SkRect dst = SkRect::MakeXYWH(x, y, w, h);
        c->drawImageRect(img, dst, SkSamplingOptions(SkFilterMode::kLinear));
        scene->clearDirty();
    });

    traversal.setBasePath(doc.document->basePath());
    drawWithElementScrollbars(traversal, renderer, doc.document->documentElement(), 0.0f, 0.0f, 0.0f, nullptr, nullptr,
                              [&] {
                                  traversal.draw(doc.document->documentElement(), 0, 0,
                                                 static_cast<float>(vpW), static_cast<float>(vpH));
                              });

    traversal.setLayerBreakCallback(nullptr);
}

} // namespace bro::engine
