// Secondary window hosts — the engine side of secondary windows.
//
// Each host owns a real OS window (platform::createWindow, with
// the primary window's graphics backend) AND the isolated document rendered
// into it: its own DOM tree and 2D canvas scenes, built from
// `opts.src` by the shared sub-document core (engine/sub_document.h) that also
// backs <iframe>. Per frame the host document records on the main thread,
// replays into a window-sized surface on the raster thread, which publishes
// a snapshot of it (WindowHost::published).
//
// Presentation: every host has its own VulkanSwapchain + VulkanPresenter on
// the one shared VulkanContext. WindowHosts::present() draws the published
// frame over the host's clear color and presents it, without vsync — the main
// window keeps the frame's one paced present. All of them submit through the
// context's queue owner within the same frame of its frame ring.
//
// Lifecycle discipline: creation and destruction are QUEUED and drained at
// the raster-idle point (WindowHosts::processPending — beside
// Iframes::processPendingReloads in the frame loop, and in headless flush()).
// That is the one point where a host's document and GPU surfaces can be torn
// down without racing the raster thread.

#include "engine/window_host.h"
#include "gfx/gpu.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/config_loader.h"
#include "engine/sub_document.h"
#include "engine/host_runtime_bridge.h"

#include "dom/document.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "canvas/canvas_scene.h"
#include "platform/event_loop.h"
#include "platform/window.h"
#include "render/command_buffer.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "render/vulkan_swapchain.h"
#include "util/interrupt.h"
#include "util/log.h"

#include <exception>


#include <algorithm>
#include <cstddef>

namespace bro::engine {

WindowHost::WindowHost() = default;
WindowHost::~WindowHost() = default;

SubDocRef WindowHost::subDoc() {
    return SubDocRef{canvasScenes, document, hoveredElement, boxW, boxH, cmdBuffer,
                     surface, spare, surfW, surfH, published, recorded, animations};
}

WindowHosts::WindowHosts(Engine& engine) : engine_(engine) {}
WindowHosts::~WindowHosts() = default;

WindowHost* WindowHosts::byId(uint64_t id) const {
    for (auto& h : hosts_)
        if (h->id == id) return h.get();
    return nullptr;
}

WindowHost* WindowHosts::byWindowId(uint32_t windowId) const {
    if (windowId == 0) return nullptr;
    for (auto& h : hosts_)
        if (h->windowId == windowId) return h.get();
    return nullptr;
}

WindowHost* WindowHosts::forDocument(const dom::Document* doc) const {
    if (!doc) return nullptr;
    for (auto& h : hosts_)
        if (h && h->document.get() == doc) return h.get();
    return nullptr;
}

bool WindowHosts::anyLive() const {
    for (auto& h : hosts_)
        if (h->window) return true;
    return false;
}

bool WindowHosts::anyPresentable() const {
    for (auto& h : hosts_)
        if (h->window && !h->pendingClose && !h->minimized) return true;
    return false;
}

bool WindowHosts::anyOnScreen() const {
    for (auto& h : hosts_)
        if (h->window && !h->pendingClose && !h->minimized && !h->window->isHidden()) return true;
    return false;
}

bool WindowHosts::anyFocused() const {
    for (auto& h : hosts_)
        if (h->window && h->focused) return true;
    return false;
}

uint64_t WindowHosts::open(const WindowHostOptions& opts) {
    // No primary window (Server mode, or a headless run whose hidden window
    // could not be made) — there is nothing to share a swap chain with.
    if (!engine_.window()) return 0;

    auto host = std::make_unique<WindowHost>();
    host->id = nextId_++;
    host->opts = opts;
    // Headless policy: secondary windows are always hidden so a test can
    // never pop OS windows over the desk the suite runs on (and their scale
    // stays pinned with the rest of the headless pipeline).
    if (engine_.displayMode() == DisplayMode::Headless) host->opts.hidden = true;
    host->width = host->opts.width;
    host->height = host->opts.height;
    uint64_t id = host->id;
    hosts_.push_back(std::move(host));
    // Reach the raster-idle drain even if the app is otherwise idle.
    engine_.requestPresent();
    return id;
}

void WindowHosts::close(uint64_t id) {
    WindowHost* host = byId(id);
    if (!host || host->pendingClose) return;  // unknown or double-close: no-op
    host->pendingClose = true;
    // Make sure a frame actually reaches the drain point even if the app is
    // otherwise idle.
    engine_.requestPresent();
}

void WindowHosts::navigate(uint64_t id, const std::string& src) {
    WindowHost* host = byId(id);
    if (!host || host->pendingClose) return;
    host->opts.src = src;
    // One not made yet simply starts with it.
    host->pendingLoad = !host->pendingCreate;
    engine_.requestPresent();
}

SubDocSource WindowHosts::loadSource(const WindowHost& h) const {
    const std::string& base = engine_.manifest().basePath;
    if (h.opts.src.compare(0, 11, "about:blank") == 0) return blankSource(base);
    if (h.opts.dataPages && h.opts.src.compare(0, 5, "data:") == 0)
        return dataSource(base, h.opts.src, &engine_.assetMounts(), "bro.window");
    return loadSubDocSource(base, h.opts.src, &engine_.assetMounts(), "bro.window.open");
}

// Document first (frees DOM state the raster thread replays), then the
// surfaces. The window goes with the host.
void WindowHosts::release(WindowHost& h) {
    teardownDoc(h);
    h.surface.reset();
    h.spare.reset();
    h.surfW = h.surfH = 0;
    h.published.clear();
}

void WindowHosts::processPending() {
    // Closes first: an open() + close() issued before any drain never
    // materializes an OS window — the handle just closes cleanly.
    for (size_t i = 0; i < hosts_.size();) {
        WindowHost* h = hosts_[i].get();
        if (!h->pendingClose) { ++i; continue; }
        uint64_t id = h->id;
        // The keyboard cannot stay pointed at a window that is going away.
        if (focusedId_ == id) focusedId_ = 0;
        release(*h);
        h->presenter.reset();  // the swapchain's surface must go before its window
        h->swapchain.reset();
        h->window.reset();
        hosts_.erase(hosts_.begin() + static_cast<ptrdiff_t>(i));
        engine_.hostBridge().windowHostNotifyClosed(id);
    }

    platform::Window* mainWindow = engine_.window();
    const bool headless = engine_.displayMode() == DisplayMode::Headless;

    // Creates. A create that fails closes the handle the same way an OS
    // close would (registry entry removed), so no forever-pending window.
    std::vector<uint64_t> failed;
    // By index: createDoc runs the child's scripts, and one that calls
    // window.open appends to hosts_ (its host is created in this same pass).
    // Each host is its own allocation, so `h` stays valid.
    for (size_t i = 0; i < hosts_.size(); ++i) {
        WindowHost* h = hosts_[i].get();
        if (!h->pendingCreate) continue;
        h->pendingCreate = false;

        // Load the child app BEFORE opening its OS window: a src that doesn't
        // resolve should never flash an empty window, and the app's own
        // bro.json is what fills in the window options open() left unset.
        SubDocSource source = loadSource(*h);
        if (!source.ok) {
            failed.push_back(h->id);
            continue;
        }
        applyChildManifestDefaults(*h, source.appDir);

        platform::WindowConfig cfg;
        cfg.vsync = false;
        cfg.title = h->opts.title;
        cfg.width = static_cast<uint32_t>(h->opts.width);
        cfg.height = static_cast<uint32_t>(h->opts.height);
        cfg.hidden = h->opts.hidden;
        cfg.resizable = h->opts.resizable;
        cfg.borderless = h->opts.borderless;
        cfg.alwaysOnTop = h->opts.alwaysOnTop;
        cfg.x = h->opts.x;  // kWindowPosUnset == WindowConfig::kPosUnset (INT_MIN)
        cfg.y = h->opts.y;
        if (mainWindow) cfg.backend = mainWindow->backend();
        if (h->opts.display >= 0 && mainWindow) {
            auto displays = mainWindow->getDisplays();
            if (h->opts.display < static_cast<int>(displays.size())) {
                cfg.displayId = displays[static_cast<size_t>(h->opts.display)].id;
            } else {
                LOG_WARN("bro.window.open: display=%d, but only %zu display(s) attached",
                         h->opts.display, displays.size());
            }
        }

        auto tryCreate = [](const platform::WindowConfig& c) -> std::unique_ptr<platform::Window> {
            try {
                return platform::createWindow(c);
            } catch (const std::exception& e) {
                LOG_ERROR("bro.window.open: %s", e.what());
                return nullptr;
            }
        };
        h->window = tryCreate(cfg);
        if (!h->window) {
            LOG_ERROR("bro.window.open: secondary window creation failed (id=%llu)",
                      static_cast<unsigned long long>(h->id));
            failed.push_back(h->id);
            continue;
        }
        h->windowId = h->window->windowId();
        // Resize limits (bro.json minWidth/… or explicit opts) — applied after
        // creation, like bro.window.setMinSize does for the primary window.
        if (h->opts.minWidth > 0 || h->opts.minHeight > 0)
            h->window->setMinimumSize(h->opts.minWidth, h->opts.minHeight);
        if (h->opts.maxWidth > 0 || h->opts.maxHeight > 0)
            h->window->setMaximumSize(h->opts.maxWidth, h->opts.maxHeight);
        int w = 0, ht = 0;
        h->window->getSize(w, ht);
        h->width = w;
        h->height = ht;
        // Headless pins the scale like the rest of the pipeline; windowed
        // hosts get the scale of the display they actually opened on.
        h->displayScale = headless ? 1.0 : static_cast<double>(h->window->getDevicePixelRatio());
        h->boxW = w;
        h->boxH = ht;
        createPresenter(*h);
        LOG_INFO("bro.window: opened secondary window id=%llu window=%u (%dx%d%s)",
                 static_cast<unsigned long long>(h->id), h->windowId, w, ht,
                 h->opts.hidden ? ", hidden" : "");
        createDoc(*h, source);
        if (!h->document) failed.push_back(h->id);
    }
    // Another page in a window that stays.
    for (size_t i = 0; i < hosts_.size(); ++i) {
        WindowHost* h = hosts_[i].get();
        if (!h->pendingLoad || h->pendingClose || !h->window) continue;
        h->pendingLoad = false;
        SubDocSource source = loadSource(*h);
        if (!source.ok) continue;
        teardownDoc(*h);
        h->canvasScenes.clear();
        h->cmdBuffer.clear();
        h->recorded = {};
        h->controlDragElement.reset();
        h->pressedButtons = 0;
        createDoc(*h, source);
    }
    for (uint64_t id : failed) {
        for (size_t i = 0; i < hosts_.size(); ++i) {
            if (hosts_[i]->id == id) {
                release(*hosts_[i]);
                hosts_.erase(hosts_.begin() + static_cast<ptrdiff_t>(i));
                engine_.hostBridge().windowHostNotifyClosed(id);
                break;
            }
        }
    }
    // The raster thread is idle here: drop the hosts just destroyed from what
    // it replays.
    rebuildRasterHosts();
}

void WindowHosts::rebuildRasterHosts() {
    rasterHosts_.clear();
    for (auto& h : hosts_)
        if (!h->pendingClose) rasterHosts_.push_back(h.get());
}

// A windowed host on the Vulkan context gets its own swapchain and presenter.
// Headless hosts are never presented (capture() renders them on demand).
void WindowHosts::createPresenter(WindowHost& h) {
    render::VulkanContext* vk = engine_.vulkanContext();
    if (engine_.displayMode() != DisplayMode::Windowed || !vk || !h.window ||
        h.window->backend() != platform::GraphicsBackend::Vulkan)
        return;
    auto swapchain = std::make_unique<render::VulkanSwapchain>(*vk, h.window.get(),
                                                               /*vsync=*/false);
    if (!swapchain->init()) {
        LOG_ERROR("bro.window: no swapchain for secondary window id=%llu; it will stay blank",
                  static_cast<unsigned long long>(h.id));
        return;
    }
    auto presenter = std::make_unique<render::VulkanPresenter>(*vk, *swapchain);
    if (!presenter->init()) {
        LOG_ERROR("bro.window: no presenter for secondary window id=%llu; it will stay blank",
                  static_cast<unsigned long long>(h.id));
        return;
    }
    presenter->setCapturePresents(Engine::capturePresentsRequested());
    // (The viewer's picture, as the main window has it: Engine::applyVideoSettings.)
    if (engine_.vulkanPresenter()) presenter->setPicture(engine_.vulkanPresenter()->picture());
    h.swapchain = std::move(swapchain);
    h.presenter = std::move(presenter);
}

// Present each host's last published frame over its clear color. Runs on the
// main thread after the frame's raster handshake; the published frame is the
// only thing it reads of the raster thread's work.
void WindowHosts::present() {
    if (!engine_.window() || engine_.displayMode() != DisplayMode::Windowed) return;
    if (!anyPresentable()) return;

    for (auto& h : hosts_) {
        if (!h->window || h->pendingClose || h->minimized) continue;
        if (!h->presenter) continue;
        int pw = 0, ph = 0;
        h->window->getSizeInPixels(pw, ph);
        if (pw <= 0 || ph <= 0) continue;

        // The published frame is sampled in place over the clear color — in
        // device px at the host's render scale, like the drawable: 1:1.
        render::PresentFrame frame;
        if (gfx::TextureRef image = h->published.surface().texture) {
            render::PresentImage& layer = frame.images.emplace_back(render::PresentImage::at1to1(
                image->image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, uint32_t(image->width()),
                uint32_t(image->height())));
            layer.view = image->view();
        }
        std::copy(std::begin(h->clearColor), std::end(h->clearColor), std::begin(frame.clearColor));
        h->presenter->present(frame);
    }
}

void WindowHosts::destroyAll() {
    if (hosts_.empty()) return;
    for (auto& h : hosts_) {
        uint64_t id = h->id;
        release(*h);
        engine_.hostBridge().windowHostNotifyClosed(id);
    }
    rasterHosts_.clear();
    hosts_.clear();  // destroys each host's presenter, swapchain, then window
    focusedId_ = 0;
}

void Engine::handleWindowCloseRequested(uint32_t windowId) {
    if (impl_->window_ && windowId == impl_->window_->windowId()) {
        // Main window. With ONLY the main window alive, the window system follows this
        // event with a quit and the event loop's quit path
        // (requestInterrupt + quit) handles it exactly as it always has —
        // acting here too would call requestInterrupt twice, and its second
        // call hard-exits the process. With secondary windows open it sends
        // no QUIT (the main window isn't the last one), so the close request
        // itself must run the quit path.
        if (impl_->windowHosts_->anyLive()) {
            if (!pageAllowsClose()) return;
            ::bro::util::requestInterrupt();
            if (impl_->eventLoop_) impl_->eventLoop_->requestQuit();
            impl_->running_ = false;
        }
        return;
    }
    if (WindowHost* host = impl_->windowHosts_->byWindowId(windowId)) {
        // OS close button on a secondary window: same path as handle.close()
        // — the window destroys and the handle's 'close' event fires at the
        // next drain.
        impl_->windowHosts_->close(host->id);
    }
}

bool Engine::pageAllowsClose() {
    // Already on the way out (bro.quit(), a signal, a close the page let
    // through): nothing is asked twice, so a second close still hard-exits.
    if (::bro::util::interrupted() || !impl_->document_) return true;
    // Electron's rule rather than the browser's: a listener that cancels it
    // cancels the close, and nothing is shown — the app asks its own question
    // (save / don't save / cancel) and quits with bro.quit() when it is
    // answered. No listener, or none that cancels, closes as it always has.
    dom::Event evt("beforeunload", /*bubbles=*/false, /*cancelable=*/true);
    evt.setIsTrusted(true);
    dom::dispatchWindowEvent(impl_->document_.get(), evt);
    if (!evt.defaultPrevented()) return true;
    LOG_INFO("Close refused by the page's beforeunload: it quits itself once its work is saved");
    requestPresent();  // the page probably put its question up
    return false;
}

void WindowHosts::resized(uint32_t windowId, int w, int h) {
    if (WindowHost* host = byWindowId(windowId)) {
        host->width = w;
        host->height = h;
        // The document's media viewport and 'resize' event follow at the
        // next record (syncBox).
        engine_.requestPresent();  // repaint the host at its new size
    }
}

void WindowHosts::focusChanged(uint32_t windowId, bool focused) {
    WindowHost* host = byWindowId(windowId);
    if (!host) return;
    host->focused = focused;
    // focusedId_ is what keyboard / text input / IME follow. Only clear it
    // for the window that actually held it: focus moving A → B delivers B's
    // gain and A's loss in an unspecified order, and clearing on A's loss
    // after B's gain would strand the keyboard on no window at all.
    if (focused) focusedId_ = host->id;
    else if (focusedId_ == host->id) focusedId_ = 0;
    // Web semantics per realm: an unfocused window is not a hidden document,
    // but bro treats focus loss as backgrounding for the app realm already
    // (engine_frame.cpp), so hosts follow the same rule for consistency —
    // document.hidden flips and visibilitychange fires in THAT realm only.
    setVisibility(*host, focused);
    if (!focused) {
        // Dropping the pointer state avoids a stuck :hover / half-finished
        // click streak when the pointer leaves with the focus.
        if (host->hoveredElement.held()) {
            if (dom::Element* prev = host->hoveredElement.get()) prev->markDirty();
            host->hoveredElement.reset();
            engine_.requestPresent();
        }
        host->pressedButtons = 0;
        host->controlDragElement.reset();
    }
}

void WindowHosts::minimizedChanged(uint32_t windowId, bool minimized) {
    if (WindowHost* host = byWindowId(windowId)) {
        host->minimized = minimized;
        // A minimized window is a hidden document in that realm; restoring
        // makes it visible again. Timers keep ticking either way.
        setVisibility(*host, !minimized);
        if (!minimized) engine_.requestPresent();  // present a fresh frame on restore
    }
}

void WindowHosts::occludedChanged(uint32_t windowId, bool occluded) {
    if (WindowHost* host = byWindowId(windowId)) host->occluded = occluded;
}

void WindowHosts::displayScaleChanged(uint32_t windowId) {
    WindowHost* host = byWindowId(windowId);
    if (!host || !host->window) return;
    int w = 0, ht = 0;
    host->window->getSize(w, ht);
    if (w > 0 && ht > 0) {
        host->width = w;
        host->height = ht;
    }
    const double newScale = (engine_.displayMode() == DisplayMode::Headless)
                                ? 1.0
                                : static_cast<double>(host->window->getDevicePixelRatio());
    if (newScale != host->displayScale) {
        host->displayScale = newScale;
        if (host->document) {
            host->document->setMediaResolution(static_cast<float>(newScale));
            host->document->markDirty();
            engine_.deliverMediaQueryChangesAllRealms();
        }
    }
    engine_.requestPresent();
}

void WindowHosts::setVisibility(WindowHost& h, bool visible) {
    if (h.pageVisible == visible) return;
    h.pageVisible = visible;
    if (!h.document) return;
    dom::Event evt("visibilitychange", /*bubbles=*/true, /*cancelable=*/false);
    evt.setIsTrusted(true);
    dom::dispatchDocumentEvent(h.document.get(), evt);
}

bool Engine::documentPageVisible(const dom::Document* doc) const {
    if (const WindowHost* h = impl_->windowHosts_->forDocument(doc)) return h->pageVisible;
    return impl_->pageVisible_;
}

// ---------------------------------------------------------------------------
// The host's document realm
// ---------------------------------------------------------------------------

// Seed the window options the open() caller left unset from the child app's
// own bro.json — a palette app that declares `{"width":320,"borderless":true}`
// opens that way with a bare bro.window.open('palette'). Precedence:
// explicit open() options > the child's bro.json > the built-in defaults.
//
// Absence is detected by seeding an EngineConfig with the SAME defaults
// WindowHostOptions carries and letting parseConfig overwrite only the keys
// the file actually contains.
void WindowHosts::applyChildManifestDefaults(WindowHost& h, const std::string& appDir) {
    if (appDir.empty()) return;
    EngineConfig cfg;
    cfg.title = "bro";
    cfg.graphics.width = 800;
    cfg.graphics.height = 600;
    cfg.graphics.resizable = true;
    cfg.graphics.borderless = false;
    cfg.graphics.alwaysOnTop = false;
    cfg.graphics.minWidth = cfg.graphics.minHeight = 0;
    cfg.graphics.maxWidth = cfg.graphics.maxHeight = 0;
    if (!parseConfig(appDir + "/bro.json", cfg)) return;

    const auto& p = h.opts.provided;
    if (!p.width)       h.opts.width       = cfg.graphics.width;
    if (!p.height)      h.opts.height      = cfg.graphics.height;
    if (!p.title)       h.opts.title       = cfg.title;
    if (!p.resizable)   h.opts.resizable   = cfg.graphics.resizable;
    if (!p.borderless)  h.opts.borderless  = cfg.graphics.borderless;
    if (!p.alwaysOnTop) h.opts.alwaysOnTop = cfg.graphics.alwaysOnTop;
    if (!p.minWidth)    h.opts.minWidth    = cfg.graphics.minWidth;
    if (!p.minHeight)   h.opts.minHeight   = cfg.graphics.minHeight;
    if (!p.maxWidth)    h.opts.maxWidth    = cfg.graphics.maxWidth;
    if (!p.maxHeight)   h.opts.maxHeight   = cfg.graphics.maxHeight;
    if (h.opts.width < 1) h.opts.width = 1;
    if (h.opts.height < 1) h.opts.height = 1;
    h.width = h.opts.width;
    h.height = h.opts.height;
}

// Build one host's document from the already-loaded `source`. Runs at the
// raster-idle drain only (processPending).
void WindowHosts::createDoc(WindowHost& h, SubDocSource& source) {
    Engine& engine = engine_;
    SubDocRef ref = h.subDoc();
    buildSubDocDocument(ref, source, engine.effectiveColorScheme(), engine.viewerPrefs(),
                        static_cast<float>(h.displayScale), [&engine] { return engine.clock().now(); });
    if (h.document->url().empty()) {
        if (const std::string url = engine.appUrlForPath(source.resolvedSrc); !url.empty())
            h.document->setUrl(url + source.urlSuffix);
    }

    runSubDocScripts(ref, source, &engine, /*isChild=*/true);

    finishSubDocLoad(ref, source, engine.renderer(), engine.audioEngineSource(),
                     *engine.textMetrics());

    LOG_INFO("bro.window: loaded document '%s' (%dx%d, id=%llu)",
             source.appDir.c_str(), h.boxW, h.boxH,
             static_cast<unsigned long long>(h.id));

    h.loadFired = true;
    engine_.hostBridge().windowHostNotifyLoaded(h.id);
}

void WindowHosts::teardownDoc(WindowHost& h) {
    if (!h.document) return;
    h.hoveredElement.reset();
    if (h.touch) h.touch->reset();
    std::erase_if(engine_.impl_->input_.pointerCaptures, [&](const auto& held) {
        const dom::Element* el = held.second.get();
        return !el || el->document() == h.document.get();
    });
    engine_.iframes().removeFramesOf(h.document.get());
    engine_.impl_->releaseCanvasesOf(h.document.get());
    teardownSubDoc(h.subDoc());
}

void WindowHosts::syncBox(WindowHost& h) {
    int w = std::max(1, h.width);
    int ht = std::max(1, h.height);
    if (w == h.boxW && ht == h.boxH) return;
    h.boxW = w;
    h.boxH = ht;
    engine_.hostBridge().windowHostNotifyResized(h.id, w, ht);
    if (h.document) {
        h.document->setMediaViewport(static_cast<float>(w), static_cast<float>(ht));
        h.document->markDirty();
    }
    dom::Event resizeEvt("resize", /*bubbles=*/false, /*cancelable=*/false);
    resizeEvt.setIsTrusted(true);
    dom::dispatchWindowEvent(h.document.get(), resizeEvt);
}

bool WindowHosts::tick(double nowMs) {
    if (hosts_.empty()) return false;
    bool active = false;
    for (auto& h : hosts_) {
        if (!h->document || h->pendingClose) continue;
        if (tickSubDoc(h->subDoc(), nowMs)) active = true;
    }
    return active;
}

} // namespace bro::engine
