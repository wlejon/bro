#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "scene/scene_graph.h"
#include "engine/app_runtime.h"
#include "engine/audio_timeline.h"  // ~Engine destroys audioTimeline_
#include "engine/audio_emitter_manager.h"  // ~Engine destroys worldAudio_
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/engine_drm.h"
#include "engine/dom_undo.h"  // ~Engine destroys editUndo_
#include "engine/game_input.h"  // ~Engine destroys gameInput_
#include "engine/gizmo.h"  // ~Engine destroys gizmo_
#include "engine/hang_watchdog.h"
#include "engine/inspector.h"  // and inspector_
#include "engine/overlay.h"  // and overlayMgr_
#include "engine/title_tooltip.h"  // and titleTooltip_
#include "engine/frame_presenter.h"
#include "engine/video_output.h"
#include "engine/viewer_style.h"
#include "engine/locale_prefs.h"
#include "engine/power_saver.h"
#include "engine/window_host.h"
#include "engine/layout_pipeline.h"
#include "engine/scene_audio_sync.h"
#include "engine/terminal_layers.h"

#include "engine/host_runtime_bridge.h"
#include "engine/source_watcher.h"
#include "engine/splash_status.h"
#include "engine/touch_input.h"
#include "engine/frame_composite.h"

#include "canvas/canvas_scene.h"
#include "a11y/a11y_bridge.h"
#include <brocompositor/api.h>
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/box.h"
#include "layout/el_terminal.h"
#include "layout/element_ref_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "layout/svg_common.h"
#include "render/kernel_shader.h"
#include "render/system_fonts.h"
#include "render/recording_renderer.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "audio_inference/audio_inference.h"
#include "webgl/webgl2_context.h"
#include "webgl/client/webgl_thread.h"
#include "platform/desktop_hotkeys.h"
#include "platform/dialogs.h"
#include "platform/event_loop.h"
#include "platform/system_info.h"
#include "platform/window.h"
#include "render/renderer.h"
#include "layout/draw_traversal.h"
#include <broaudio/engine.h>
#include <brotensor/runtime.h>
#include "util/interrupt.h"
#include "util/log.h"
#include "video/vulkan_decoder.h"

#include "render/vulkan_context.h"
#include "render/vulkan_swapchain.h"
#include "render/vulkan_presenter.h"
#include "scene/camera_comfort.h"
#include "util/time.h"
#include <algorithm>
#include <cmath>

namespace bro::engine {

void Engine::stopBackgroundServices() {
    hostBridge().terminateAllWorkers();
    auto hooks = std::move(impl_->backgroundStopHooks_);
    impl_->backgroundStopHooks_.clear();
    for (auto& hook : hooks) hook();
}

void Engine::shutdown() {
    if (impl_->shutdownDone_) return;
    stopAnsweringInstances();
    // The page goes as a closed tab does: `pagehide` first, while everything
    // its handlers reach still runs (a recording saved, a session kept).
    // A server has no page to hide; its units' harvests are written all the
    // same, while its realm runs.
    if (impl_->displayMode_ != DisplayMode::Server) impl_->firePageHide();
    else impl_->writeAotHarvests();
    impl_->shutdownDone_ = true;
    hostBridge().flushHostStorage();
    if (impl_->displayMode_ == DisplayMode::Windowed && impl_->window_ && !impl_->window_->isHidden()) {
        impl_->keepWindowPlacement();
        impl_->window_->hide();
        impl_->window_->sync();
    }
    // All is written and the window is gone. The rest can take a while (a
    // compile to stop, gigabytes to give back), and an app opened again
    // meanwhile is not to be handed to this process.
    releaseSingleInstance();
    // Terminal sessions parked for a next page that will not come (the
    // pagehide just fired may have parked some) end now, as their elements'
    // would, while everything a TermSession's teardown reaches is still up.
    layout::ElTerminal::dropParked();

    util::beginShutdown();

    // Workers, before anything one may be using goes.
    constexpr double kWorkersStopMs = 1000.0;
    if (impl_->endsWithProcess_ && !hostBridge().stopWorkers(kWorkersStopMs)) {
        LOG_WARN("A Worker is still in a native call: the process ends without it");
        impl_->workerLeftRunning_ = true;
        return;
    }

    // Sibling async registries first: they join work threads that may still
    // be driving brotensor and hold rooted JS callbacks.
    for (auto& hook : impl_->shutdownHooks_) hook();
    impl_->shutdownHooks_.clear();
    impl_->framePumps_.clear();
    impl_->advanceEndHooks_.clear();

    // No JS compile may still be running on bronze's compile pool while the
    // engine tears down: queued ones are dropped, running ones finish.
    hostBridge().stopBackgroundCompiles();

    if (impl_->framePresenter_) impl_->framePresenter_->postShutdown();
    if (impl_->raster_.thread.joinable()) impl_->raster_.thread.join();

    if (impl_->gameInput_) impl_->gameInput_->closeAllGamepads();
    if (impl_->windowHosts_) impl_->windowHosts_->destroyAll();
    impl_->removeModalEventWatch();
    if (impl_->a11yBridge_) impl_->a11yBridge_->shutdown();
}

bool Engine::workerLeftRunning() const { return impl_->workerLeftRunning_; }

Engine::Impl::HostClaim::HostClaim(HostRuntimeBridge& b, const Engine& e, bool ends)
    : bridge(b), engine(e), endsWithProcess(ends) {
    bridge.beginEngine(engine);
    util::endShutdown();
}

Engine::Impl::HostClaim::~HostClaim() { bridge.endEngine(engine, endsWithProcess); }

Engine::Impl::Impl(Engine& engine, const EngineConfig& config)
    : engine_(engine)
    , hostBridge_(config.hostBridge)
    , hostClaim_(hostBridge(), engine, config.endsWithProcess)
    , graphicsConfig_(config.graphics)
    , displayMode_(config.displayMode)
    , desktopShell_(config.desktopShell)
    , viewportWidth_(config.graphics.width)
    , viewportHeight_(config.graphics.height)
    , layerScrollAbsorber_(&engine)
    , viewportScrollbar_(config.viewportScrollbar)
    , elementScrollbar_(config.elementScrollbar)
    , uiFrameIntervalMs_(config.graphics.maxFrameIntervalMs) {
    input_.config = config.input;
}

Engine::Impl::~Impl() = default;

Engine::~Engine() {
    if (impl_) {
        impl_->teardown();
        impl_.reset();
    }
}

void Engine::Impl::teardown() {
    // Headless (and an engine embedded without run()) ends here: the page's
    // pagehide before anything it could reach is stopped.
    if (!shutdownDone_) {
        stopAnsweringInstances();
        if (displayMode_ != DisplayMode::Server) firePageHide();
        else writeAotHarvests();
    }
    // No command may arrive for an engine on its way out.
    if (control_) control_->stop();
    clearActiveControlRecording(engine_);
    brocompositor::api::setWindowManager(nullptr);
    brocompositor::api::setCommandSink({});
    brocompositor::api::setPointerSource({});
    brocompositor::api::setActivationTokenSource({});
    brocompositor::api::setWindowIconSource({});
    hostBridge().stopScriptPumpWatchdog();
    stopHangWatchdog();
    engine_.removePagePump();
    scene::SceneRenderer::waitForBuiltinShaders();
    render::waitForSystemFonts();
    render::flushKernelCache();
    platform::Dialogs::setWindow(nullptr);
    if (platform::desktop::desktopShellKeyboard()) {
        platform::desktop::setDesktopShellKeyboard(false);
        platform::desktop::setShellKeySink({});
    }

    if (sourceWatcher_) sourceWatcher_->stop();
    // A launch that failed between starting the page's compile and running
    // it: the compile is waited out before anything it read goes away.
    hostBridge().discardAppScriptCompile();

    engine_.shutdown();

    // Join dedicated JS Workers, audio inference, and background pack services
    // BEFORE shutting down bro.tensor so no worker or neural-audio model uses
    // tensor/CUDA resources after teardown.
    hostBridge().terminateAllWorkers();
    if (audioInference_) audioInference_->shutdown();
    engine_.stopBackgroundServices();
    hostBridge().releaseDynamicsWorlds();

    brotensor::shutdown();

    raster_.screenshotHtmlPool.clear();
    raster_.screenshotSystemPool.clear();
    for (int i = 0; i < 2; ++i) {
        raster_.capturePool[i].clear();
        raster_.capturePoolState[i] = {};
    }
    if (iframes_) {
        for (auto& d : iframes_->docs()) {
            if (!d) continue;
            d->surface.reset();
            d->spare.reset();
            d->surfW = d->surfH = 0;
            d->published.clear();
        }
    }
    if (terminalLayers_) terminalLayers_->releaseAll();  // before the GPU context goes

    menuBar_.releaseHandlers();

    clearSceneGraphs();

    if (document_) {
        document_->forEachLiveElement(
            [](dom::Element* el) { el->setCanvasScene(nullptr); });
    }
    canvasScenes_.clear();

    if (gpuCanvases_) gpuCanvases_->shutdown();  // the WebGL thread joined with the contexts
    if (iframes_) iframes_->destroyAll();
    if (systemPanels_) systemPanels_->destroy();

    layout::ElementRefAdapter::clearCache();

    for (int i = 0; i < 2; ++i) {
        raster_.htmlSurfacePool[i].clear();
        raster_.htmlPoolState[i] = {};
        raster_.systemSurfacePool[i].clear();
    }
    raster_.baseScrollLayers.clear();
    raster_.captureScrollLayers.clear();
    // A transition's pictures may be textures, in the last recordings too.
    if (viewTransitions_) {
        viewTransitions_->drop();
        viewTransitions_.reset();
        for (render::CommandBuffer* b : {&raster_.baseCommands, &raster_.prevBaseCommands, &raster_.captureCommands,
                                         &raster_.capturePrevCommands})
            b->clear();
    }
    drawTraversal_.reset();

    if (gizmo_) gizmo_->clearCallbacks();
    clearSceneGraphs();

    audioInference_.reset();
    if (worldAudio_) worldAudio_->shutdown(audioEngine_.get());
    sceneAudioSync_.shutdown();
    hostBridge().hostCollectGarbage();
    if (a11yBridge_) a11yBridge_.reset();
    document_.reset();
    // A device opened at launch that nothing asked for: joined, then closed.
    if (audioWarm_.valid()) audioWarm_.get().reset();
    audioEngine_.reset();
    styleMetrics_.use(nullptr);
    renderer_.reset();

    engine_.unloadAppModules();
    hostBridge().hostCollectGarbage();

    // The drawing GPU goes once nothing draws with it or holds one of its
    // textures (the layer lists in the frame presenter do), and before
    // the device it lives on.
    if (composite_) composite_->releaseSubmitted();
    framePresenter_.reset();
    gpu_.reset();

    // The Vulkan device goes last: scene graphs, WebGL contexts and anything
    // a final GC finalized above release their Vulkan objects into it. Then
    // nothing may reach it through the default-context pointers any more.
    drmCtx_.reset();
    vulkanPresenter_.reset();
    vulkanSwapchain_.reset();
    scene::SceneRenderer::setDefaultVulkanContext(nullptr);
    video::setVideoDevice(nullptr);
    vulkanContext_.reset();
}

void Engine::Impl::tickAccessibility() {
    if (a11yBridge_) a11yBridge_->tick(util::currentTimeMs());
}

void Engine::handleResize(int w, int h) {
    // A script reaches this with its own numbers (headless resize(), a
    // headless bro.window.setSize): the viewport sizes every layer surface
    // and readback, so it stays within what one image can be. An OS
    // window never reports a size outside this.
    constexpr int kMaxViewportSide = 16384;
    w = std::clamp(w, 1, kMaxViewportSide);
    h = std::clamp(h, 1, kMaxViewportSide);
    impl_->viewportWidth_ = w;
    impl_->viewportHeight_ = h;
    impl_->updateDeviceScale();
    impl_->applyMediaResolution();
    impl_->uiDirty_ = true;
    impl_->hasRenderedOnce_ = false;
    impl_->drawTraversal_->setViewport(contentWidth(), contentHeight(), 0);
    impl_->systemPanels_->resize(w, h);

    int cw = contentWidth();
    int ch = contentHeight();
    if (impl_->document_) {
        if (impl_->document_->isStructureDirty())
            impl_->ensureReplacedElements(impl_->document_->documentElement());
        impl_->document_->setMediaViewport(static_cast<float>(cw), static_cast<float>(ch));
        layout::ElementRefAdapter::setHoveredElement(impl_->input_.hoveredElement.get());
        impl_->document_->resolveStyles();
        impl_->syncPageFonts();
        impl_->document_->performLayout(static_cast<float>(cw), static_cast<float>(ch), *impl_->textMetrics_);
        impl_->updateDocumentHeight();
        if (impl_->a11yBridge_) impl_->a11yBridge_->markStale();
        float maxScroll = std::max(0.0f, impl_->documentHeight_ - static_cast<float>(ch));
        impl_->setViewportScrollY(std::clamp(impl_->scrollY_, 0.0f, maxScroll));

        for (auto* el : impl_->document_->querySelectorAll("canvas")) {
            if (!el) continue;
            if (el->hasAttribute("width") || el->hasAttribute("height"))
                continue;
            auto* cs = static_cast<bro::canvas::CanvasScene*>(el->canvasScene());
            if (!cs) continue;
            cs->setIntrinsicWidth(cw);
            cs->setIntrinsicHeight(ch);
            cs->reset();
        }

        for (auto& sg : impl_->sceneGraphs_) {
            if (sg.graph) sg.graph->setDeviceScale(impl_->deviceScale_.render);
        }

        dom::Event resizeEvt("resize", /*bubbles=*/false, /*cancelable=*/false);
        resizeEvt.setIsTrusted(true);
        dom::dispatchWindowEvent(impl_->document_.get(), resizeEvt);
    }

    deliverMediaQueryChangesAllRealms();
}

void Engine::handleDisplayScaleChanged() {
    if (impl_->displayMode_ != DisplayMode::Windowed || !impl_->window_) return;
    const int oldW = impl_->deviceScale_.drawableW, oldH = impl_->deviceScale_.drawableH;
    // A new scale re-rasterizes everything at it and tells the realms: the
    // resize path does both (resize event, matchMedia change listeners).
    if (impl_->updateDeviceScale()) {
        LOG_INFO("Device scale now %.2f (devicePixelRatio %.2f), drawable %dx%d",
                 impl_->deviceScale_.render, impl_->deviceScale_.ratio,
                 impl_->deviceScale_.drawableW, impl_->deviceScale_.drawableH);
        handleResize(impl_->viewportWidth_, impl_->viewportHeight_);
    } else if (impl_->deviceScale_.drawableW != oldW || impl_->deviceScale_.drawableH != oldH) {
        impl_->uiDirty_ = true;
    }
}

bool Engine::Impl::updateDeviceScale() {
    const DeviceScale prev = deviceScale_;
    if (displayMode_ == DisplayMode::Windowed && window_) {
        deviceScale_.render = window_->getPixelDensity();
        deviceScale_.ratio = window_->getDevicePixelRatio();
    } else {
        // Headless follows the configured factor.
        deviceScale_.ratio = deviceScale_.configured;
        deviceScale_.render = deviceScale_.configured;
    }
    int pw = 0, ph = 0;
    if (displayMode_ == DisplayMode::Windowed && window_)
        window_->getSizeInPixels(pw, ph);
    deviceScale_.drawableW = pw > 0 ? pw : deviceScale_.toDevice(viewportWidth_);
    deviceScale_.drawableH = ph > 0 ? ph : deviceScale_.toDevice(viewportHeight_);
    return deviceScale_.render != prev.render || deviceScale_.ratio != prev.ratio;
}

void Engine::setDeviceScaleFactor(float scale) {
    impl_->deviceScale_.configured = std::clamp(scale, 0.25f, 8.0f);
    if (impl_->updateDeviceScale()) handleResize(impl_->viewportWidth_, impl_->viewportHeight_);
}

void Engine::Impl::applyMediaResolution() {
    const float dppx = deviceScale_.ratio;
    if (document_) document_->setMediaResolution(dppx);
    for (auto& doc : iframes_->docs()) {
        if (doc && doc->document) doc->document->setMediaResolution(dppx);
    }
    for (auto& doc : systemPanels_->docs()) {
        if (doc.document) doc.document->setMediaResolution(dppx);
    }
    for (auto& host : windowHosts_->all()) {
        if (host && host->document)
            host->document->setMediaResolution(static_cast<float>(host->displayScale));
    }
}

std::string Engine::effectiveColorScheme() const {
    if (impl_->settings_) {
        const std::string& pref = impl_->settings_->appearance().colorScheme;
        if (pref == "light" || pref == "dark") return pref;
    }
    return platform::systemInfo().theme() == platform::SystemTheme::Dark ? "dark" : "light";
}

void Engine::applyColorScheme() {
    const std::string scheme = effectiveColorScheme();
    if (impl_->document_) impl_->document_->setMediaColorScheme(scheme);
    for (auto& doc : impl_->iframes_->docs()) {
        if (doc && doc->document) doc->document->setMediaColorScheme(scheme);
    }
    for (auto& doc : impl_->systemPanels_->docs()) {
        if (doc.document) doc.document->setMediaColorScheme(scheme);
    }
    for (auto& host : impl_->windowHosts_->all()) {
        if (host && host->document) host->document->setMediaColorScheme(scheme);
    }
}

void Engine::applyVideoSettings() {
    if (!impl_->settings_) return;
    render::PictureAdjust picture = buildPicture(*impl_->settings_, impl_->videoOutputPolicy_);
    picture.dotSize *= std::max(impl_->deviceScale_.ratio, 1.0f);   // CSS px onto the drawable
    if (impl_->vulkanPresenter_) impl_->vulkanPresenter_->setPicture(picture);
    if (impl_->windowHosts_)
        for (auto& host : impl_->windowHosts_->all())
            if (host && host->presenter) host->presenter->setPicture(picture);
    scene::QualityOverride quality = buildQualityOverride(*impl_->settings_, impl_->videoOutputPolicy_);
    if (impl_->power_.saver) quality = applyPowerSaver(*impl_->settings_, quality);
    scene::setQualityOverride(quality);
    impl_->unfocusedFps_ = backgroundFps(*impl_->settings_);
    impl_->power_.saverFps = impl_->power_.saver ? powerSaverFps(*impl_->settings_) : 0.0;
    // Reduced motion is part of what every document is told.
    applyViewerPrefs();
}

// The 3D camera's motion for the presenters' motion comfort (vignette and
// centre mark, PictureAdjust), once per frame on the engine's clock.
void Engine::Impl::updatePresentComfort() {
    const double now = clock_.now();
    if (comfortLastMs_ >= 0.0 && now <= comfortLastMs_) return;   // the same frame
    // (All the time since the last present: a still spell eases it out fully.)
    const float dt = comfortLastMs_ < 0.0 ? 0.0f : static_cast<float>(std::min(now - comfortLastMs_, 10000.0) / 1000.0);
    comfortLastMs_ = now;
    const scene::CameraComfort c = scene::takeCameraComfort(dt);
    // (A scene's layer is volatile, so frames keep coming while it shows and
    // the vignette eases out on screen.)
    if (vulkanPresenter_) vulkanPresenter_->setComfort(c.drawing, c.motion);
    if (windowHosts_)
        for (auto& host : windowHosts_->all())
            if (host && host->presenter) host->presenter->setComfort(c.drawing, c.motion);
}

bool Engine::captionsShown() const { return impl_->captionsShown_; }

// The captions overlay shows while captions or sound indicators are on.
void Engine::Impl::applyCaptionSettings() {
    const bool shown = settings_ && (settings_->getString("captions.show") == "true" ||
                                     settings_->getString("captions.indicators") == "true");
    if (shown != captionsShown_) {
        captionsShown_ = shown;
        if (systemPanels_) systemPanels_->markDirty();
    }
}

// What the viewer asks of the app in the background (attention.*): its
// sound at the background volume, and its clock (and sound) stopped while
// unfocused if they ask, for an app that follows the viewer.
void Engine::applyAttention() {
    if (!impl_->settings_) return;
    const bool wasHalted = impl_->clock_.halted();
    impl_->clock_.setViewerPaused(!impl_->windowFocused_ && pauseInBackground(*impl_->settings_));
    if (impl_->clock_.halted() != wasHalted && impl_->audioEngine_) impl_->audioEngine_->setMasterPaused(impl_->clock_.halted());
    applyAudioSettings();
}

// The battery saver (power_saver.h): the battery read every 5 s (cheap, and
// a charge moves slowly), the saver turned on or off as power.* says, and
// the video settings applied again when it changes.
void Engine::updatePowerSaver(bool force) {
    if (!impl_->settings_) return;
    const double now = util::currentTimeMs();
    if (!force && now - impl_->power_.lastPollMs < 5000.0) return;
    impl_->power_.lastPollMs = now;
    if (!impl_->power_.overridden) impl_->power_.info = platform::systemInfo().power();
    const bool active = powerSaverActive(*impl_->settings_, impl_->power_.info);
    if (active != impl_->power_.saver || force) {
        const bool changed = active != impl_->power_.saver;
        impl_->power_.saver = active;
        applyVideoSettings();
        if (changed && impl_->systemPanels_) impl_->systemPanels_->markDirty();
    }
}

void Engine::setPowerOverride(const platform::PowerInfo* power) {
    impl_->power_.overridden = power != nullptr;
    if (power) impl_->power_.info = *power;
    updatePowerSaver(true);
}

// The viewer's language and region (locale_prefs.h): what every page formats
// in by default. A page hears of a change as window's languagechange.
void Engine::applyLocale(bool announce) {
    if (!impl_->settings_) return;
    ViewerLocale next = readViewerLocale(*impl_->settings_);
    auto cur = viewerLocale();
    const bool changed = next.tag != cur->tag || next.languages != cur->languages ||
                         next.overrides.hourCycle != cur->overrides.hourCycle ||
                         next.overrides.dateOrder != cur->overrides.dateOrder ||
                         next.overrides.firstDay != cur->overrides.firstDay ||
                         next.imperial != cur->imperial || next.fahrenheit != cur->fahrenheit;
    // What an SVG's systemLanguage is held against.
    std::string languages;
    for (const std::string& tag : next.languages) languages += (languages.empty() ? "" : ",") + tag;
    layout::svgcommon::setUserLanguages(languages);
    setViewerLocale(std::move(next));
    if (changed && announce) {
        dom::Event evt("languagechange", false, false);
        evt.setIsTrusted(true);
        dispatchWindowEvent(evt);
    }
}

bool Engine::reducedMotion() const {
    return impl_->settings_ && bro::engine::reducedMotion(*impl_->settings_, impl_->videoOutputPolicy_);
}

dom::ViewerPrefs Engine::viewerPrefs(bool overlay) const {
    if (!impl_->settings_) return {};
    dom::ViewerPrefs p = readViewerPrefs(*impl_->settings_, reducedMotion());
    p.userStyle.canvasRoot = !overlay;
    return p;
}

// What the viewer asks of every page (viewer_style.h), to every document:
// the app's, its iframes', the system panels' and other windows'.
void Engine::applyViewerPrefs() {
    const dom::ViewerPrefs prefs = viewerPrefs();
    if (impl_->document_) impl_->document_->setViewerPrefs(prefs);
    if (impl_->iframes_)
        for (auto& doc : impl_->iframes_->docs())
            if (doc && doc->document) doc->document->setViewerPrefs(prefs);
    if (impl_->systemPanels_) {
        const dom::ViewerPrefs over = viewerPrefs(true);
        for (auto& doc : impl_->systemPanels_->docs())
            if (doc.document) doc.document->setViewerPrefs(over);
    }
    if (impl_->windowHosts_)
        for (auto& host : impl_->windowHosts_->all())
            if (host && host->document) host->document->setViewerPrefs(prefs);
    impl_->uiDirty_ = true;
}

void Engine::allowVideoOutput(const VideoOutputPolicy& policy) {
    impl_->videoOutputPolicy_ = policy;
    applyVideoSettings();
}

void Engine::deliverMediaQueryChangesAllRealms() {
    if (impl_->document_ && impl_->document_->mediaRestylePending()) impl_->document_->resolveStyles();
    for (auto& d : impl_->iframes_->docs()) {
        if (d && d->document && d->document->mediaRestylePending()) d->document->resolveStyles();
    }
    for (auto& h : impl_->windowHosts_->all()) {
        if (h && h->document && h->document->mediaRestylePending()) h->document->resolveStyles();
    }
    hostBridge().deliverHostMediaQueryChanges();
}

} // namespace bro::engine
