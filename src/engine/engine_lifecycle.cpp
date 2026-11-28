#include "engine/engine.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/engine_drm.h"
#include "engine/dom_undo.h"  // ~Engine destroys editUndo_
#include "engine/gizmo.h"  // ~Engine destroys gizmo_
#include "engine/overlay.h"  // and overlayMgr_
#include "engine/frame_presenter.h"
#include "engine/layout_pipeline.h"
#include "engine/scene_audio_sync.h"
#include "engine/terminal_layers.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/script_pump.h"
#include "bronze_host/host_gc.h"
#include "embed/embed.h"
#include "api/fs_watch.h"

#include "canvas/canvas_scene.h"
#if BRO_WITH_A11Y
#include "a11y/a11y_bridge.h"
#endif
#if BRO_WITH_COMPOSITOR
#include <brocompositor/api.h>
#endif
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/box.h"
#include "layout/el_terminal.h"
#include "layout/element_ref_adapter.h"
#include "layout/skia_text_metrics.h"
#include "render/kernel_shader.h"
#include "render/system_font_mgr.h"
#include "render/skia_backend.h"
#include "render/recording_renderer.h"
#if BRO_WITH_3D
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#endif
#include "audio_inference/audio_inference.h"
#if BRO_WITH_NET
#include "net/net_service.h"
#endif
#if BRO_WITH_STEAM
#include "steam/steam_service.h"
#endif
#include "webgl/webgl2_context.h"
#include "webgl/client/webgl_thread.h"
#include "platform/desktop_hotkeys.h"
#include "platform/dialogs.h"
#include "platform/event_loop.h"
#include "platform/system_info.h"
#include "platform/window.h"
#include "render/renderer.h"
#include "layout/draw_traversal.h"
#if BRO_WITH_3D
#include "engine/gizmo.h"
#endif
#include <broaudio/engine.h>
#if BRO_WITH_TENSOR
#include <brotensor/runtime.h>
#endif
#include "util/interrupt.h"
#include "util/log.h"

#include "render/vulkan_context.h"
#include "render/vulkan_swapchain.h"
#include "render/vulkan_presenter.h"
#include <algorithm>
#include <cmath>

namespace bro::engine {

void Engine::stopBackgroundServices() {
    bro::bronze_host::terminateAllWorkers();
#if BRO_WITH_NET
    netService_.reset();
#endif
#if BRO_WITH_STEAM
    steamService_.reset();
#endif
}

void Engine::shutdown() {
    if (shutdownDone_) return;
    // The page goes as a closed tab does: `pagehide` first, while everything
    // its handlers reach still runs (a recording saved, a session kept).
    // A server has no page to hide; its units' harvests are written all the
    // same, while its realm runs.
    if (displayMode_ != DisplayMode::Server) firePageHide();
    else writeAotHarvests();
    shutdownDone_ = true;
    // Terminal sessions parked for a next page that will not come (the
    // pagehide just fired may have parked some) end now, as their elements'
    // would, while everything a TermSession's teardown reaches is still up.
    layout::ElTerminal::dropParked();

    util::beginShutdown();

    // Sibling async registries first: they join work threads that may still
    // be driving brotensor and hold rooted JS callbacks.
    for (auto& hook : shutdownHooks_) hook();
    shutdownHooks_.clear();
    framePumps_.clear();

    // No JS compile may still be running on bronze's compile pool while the
    // engine tears down: queued ones are dropped, running ones finish.
    bronze_host::stopBackgroundCompiles();
    bronze::embed::setAtomicsWaitWakeCallback(nullptr, nullptr);

    if (layoutPipeline_) layoutPipeline_->postShutdown();
    if (layoutThread_.joinable()) layoutThread_.join();

    if (framePresenter_) framePresenter_->postShutdown();
    if (rasterThread_.joinable()) rasterThread_.join();

    closeAllGamepads();
    destroyAllWindowHosts();
    removeModalEventWatch();
#if BRO_WITH_A11Y
    if (a11yBridge_) a11yBridge_->shutdown();
#endif
}

Engine::~Engine() { teardown(); }

void Engine::teardown() {
    // Headless (and an engine embedded without run()) ends here: the page's
    // pagehide before anything it could reach is stopped.
    if (!shutdownDone_) {
        if (displayMode_ != DisplayMode::Server) firePageHide();
        else writeAotHarvests();
    }
    // No command may arrive for an engine on its way out.
    if (control_) control_->stop();
    clearActiveControlRecording();
#if BRO_WITH_COMPOSITOR
    brocompositor::api::setWindowManager(nullptr);
    brocompositor::api::setCommandSink({});
    brocompositor::api::setPointerSource({});
    brocompositor::api::setActivationTokenSource({});
    brocompositor::api::setWindowIconSource({});
#endif
    bronze_host::stopScriptPumpWatchdog();
    removePagePump();
#if BRO_WITH_3D
    scene::SceneRenderer::waitForBuiltinShaders();
#endif
    render::waitForSystemFontMgr();
    render::flushKernelCache();
    platform::Dialogs::setWindow(nullptr);
    if (platform::desktop::desktopShellKeyboard()) {
        platform::desktop::setDesktopShellKeyboard(false);
        platform::desktop::setShellKeySink({});
    }

    appWatchers_.clear();
    // A launch that failed between starting the page's compile and running
    // it: the compile is waited out before anything it read goes away.
    bronze_host::discardAppScriptCompile();

    shutdown();

    // Join dedicated JS Workers before shutting down bro.tensor; workers may
    // hold or invoke tensor ops (e.g. bro.tensor in runBatch) until terminated.
    bro::bronze_host::terminateAllWorkers();
    bro::bronze_host::releaseDynamicsWorlds();

#if BRO_WITH_TENSOR
    brotensor::shutdown();
#endif

    screenshotHtmlPool_.clear();
    screenshotSystemPool_.clear();
    for (int i = 0; i < 2; ++i) {
        capturePool_[i].clear();
        capturePoolState_[i] = {};
    }
    for (auto& d : iframeDocs_) {
        if (!d) continue;
        d->surface.reset();
        d->spare.reset();
        d->surfW = d->surfH = 0;
        d->published.clear();
    }
    drainIframeSurfaceFrees(dynamic_cast<render::SkiaRenderer*>(renderer_.get()));
    if (terminalLayers_) terminalLayers_->releaseAll();  // before the GPU context goes

    menuBar_.releaseHandlers();

#if BRO_WITH_3D
    clearSceneGraphs();
#endif

    if (document_) {
        document_->forEachLiveElement(
            [](dom::Element* el) { el->setCanvasScene(nullptr); });
    }
    canvasScenesDetached_.clear();
    canvasScenes_.clear();
    canvasSceneRegistry_.clear();

    webglEntries_.clear();
    webglThread_.reset();  // joined: every context's backend is gone
    kernelCanvases_.clear();
    destroyAllIframes();
    destroySystemPanels();

    layout::ElementRefAdapter::clearCache();

    if (audioInference_) audioInference_->shutdown();

    stopBackgroundServices();

    for (int i = 0; i < 2; ++i) {
        htmlSurfacePool_[i].clear();
        htmlPoolState_[i] = {};
        systemSurfacePool_[i].clear();
    }
    baseScrollLayers_.clear();
    captureScrollLayers_.clear();
    drawTraversal_.reset();

#if BRO_WITH_3D
    if (gizmo_) gizmo_->clearCallbacks();
    clearSceneGraphs();
#endif

    audioInference_.reset();
    SceneAudioSync::shutdown();
    bro::bronze_host::hostCollectGarbage();
#if BRO_WITH_A11Y
    if (a11yBridge_) a11yBridge_.reset();
#endif
    document_.reset();
    audioEngine_.reset();
    renderer_.reset();

    unloadAppModules();
    bro::bronze_host::hostCollectGarbage();

    // Skia's context goes once nothing draws with it or holds one of its
    // surface images (the layer lists in the frame presenter do), and before
    // the device it lives on.
    frameSkiaImages_.clear();
    framePresenter_.reset();
    skiaGpu_.reset();

    // The Vulkan device goes last: scene graphs, WebGL contexts and anything
    // a final GC finalized above release their Vulkan objects into it. Then
    // nothing may reach it through the default-context pointers any more.
    drmCtx_.reset();
    vulkanPresenter_.reset();
    vulkanSwapchain_.reset();
    vulkanContext_.reset();
#if BRO_WITH_3D
    scene::SceneRenderer::setDefaultVulkanContext(nullptr);
#endif
}

void Engine::handleResize(int w, int h) {
    // A script reaches this with its own numbers (headless resize(), a
    // headless bro.window.setSize): the viewport sizes every layer surface
    // and readback, so it stays within what one image can be. An OS
    // window never reports a size outside this.
    constexpr int kMaxViewportSide = 16384;
    w = std::clamp(w, 1, kMaxViewportSide);
    h = std::clamp(h, 1, kMaxViewportSide);
    viewportWidth_ = w;
    viewportHeight_ = h;
    updateDeviceScale();
    applyMediaResolution();
    uiDirty_ = true;
    hasRenderedOnce_ = false;
    drawTraversal_->setViewport(contentWidth(), contentHeight(), 0);
    resizeSystemPanels(w, h);

    int cw = contentWidth();
    int ch = contentHeight();
    if (document_) {
        if (document_->isStructureDirty())
            ensureReplacedElements(document_->documentElement());
        document_->setMediaViewport(static_cast<float>(cw), static_cast<float>(ch));
        layout::ElementRefAdapter::setHoveredElement(hoveredElement_.get());
        document_->resolveStyles();
        document_->performLayout(static_cast<float>(cw), static_cast<float>(ch), *textMetrics_);
        updateDocumentHeight();
        float maxScroll = std::max(0.0f, documentHeight_ - static_cast<float>(ch));
        setViewportScrollY(std::clamp(scrollY_, 0.0f, maxScroll));

        for (auto* el : document_->querySelectorAll("canvas")) {
            if (!el) continue;
            if (el->hasAttribute("width") || el->hasAttribute("height"))
                continue;
            auto* cs = static_cast<bro::canvas::CanvasScene*>(el->canvasScene());
            if (!cs) continue;
            cs->setIntrinsicWidth(cw);
            cs->setIntrinsicHeight(ch);
            cs->reset();
        }

#if BRO_WITH_3D
        for (auto& sg : sceneGraphs_) {
            if (sg.graph) sg.graph->setDeviceScale(deviceScale_.render);
        }
#endif

        dom::Event resizeEvt("resize", /*bubbles=*/false, /*cancelable=*/false);
        resizeEvt.setIsTrusted(true);
        dom::dispatchWindowEvent(document_.get(), resizeEvt);
    }

    deliverMediaQueryChangesAllRealms();
}

void Engine::handleDisplayScaleChanged() {
    if (displayMode_ != DisplayMode::Windowed || !window_) return;
    const int oldW = deviceScale_.drawableW, oldH = deviceScale_.drawableH;
    // A new scale re-rasterizes everything at it and tells the realms: the
    // resize path does both (resize event, matchMedia change listeners).
    if (updateDeviceScale()) {
        LOG_INFO("Device scale now %.2f (devicePixelRatio %.2f), drawable %dx%d",
                 deviceScale_.render, deviceScale_.ratio,
                 deviceScale_.drawableW, deviceScale_.drawableH);
        handleResize(viewportWidth_, viewportHeight_);
    } else if (deviceScale_.drawableW != oldW || deviceScale_.drawableH != oldH) {
        uiDirty_ = true;
    }
}

bool Engine::updateDeviceScale() {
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
    deviceScale_.configured = std::clamp(scale, 0.25f, 8.0f);
    if (updateDeviceScale()) handleResize(viewportWidth_, viewportHeight_);
}

void Engine::applyMediaResolution() {
    const float dppx = deviceScale_.ratio;
    if (document_) document_->setMediaResolution(dppx);
    for (auto& doc : iframeDocs_) {
        if (doc && doc->document) doc->document->setMediaResolution(dppx);
    }
    for (auto& doc : systemDocs_) {
        if (doc.document) doc.document->setMediaResolution(dppx);
    }
    for (auto& host : windowHosts_) {
        if (host && host->document)
            host->document->setMediaResolution(static_cast<float>(host->displayScale));
    }
}

std::string Engine::effectiveColorScheme() const {
    if (settings_) {
        const std::string& pref = settings_->appearance().colorScheme;
        if (pref == "light" || pref == "dark") return pref;
    }
    return platform::systemInfo().theme() == platform::SystemTheme::Dark ? "dark" : "light";
}

void Engine::applyColorScheme() {
    const std::string scheme = effectiveColorScheme();
    if (document_) document_->setMediaColorScheme(scheme);
    for (auto& doc : iframeDocs_) {
        if (doc && doc->document) doc->document->setMediaColorScheme(scheme);
    }
    for (auto& doc : systemDocs_) {
        if (doc.document) doc.document->setMediaColorScheme(scheme);
    }
    for (auto& host : windowHosts_) {
        if (host && host->document) host->document->setMediaColorScheme(scheme);
    }
}

void Engine::deliverMediaQueryChangesAllRealms() {
    if (document_ && document_->mediaRestylePending()) document_->resolveStyles();
    for (auto& d : iframeDocs_) {
        if (d && d->document && d->document->mediaRestylePending()) d->document->resolveStyles();
    }
    for (auto& h : windowHosts_) {
        if (h && h->document && h->document->mediaRestylePending()) h->document->resolveStyles();
    }
    bro::bronze_host::deliverHostMediaQueryChanges();
}

} // namespace bro::engine
