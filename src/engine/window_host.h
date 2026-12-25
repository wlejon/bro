#pragma once

#include "engine/engine_config.h"
#include "render/surface.h"
#include "engine/published_frame.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/sub_doc_animations.h"
#include "dom/node_handle.h"
#include "render/command_buffer.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::platform { class Window; }
namespace bro::render { class VulkanSwapchain; class VulkanPresenter; }
namespace bro::dom { class Document; class Element; }
namespace bro::canvas { class CanvasScene; }

namespace bro::engine {

class TouchInput;     // engine/touch_input.h
struct SubDocRef;     // engine/sub_document.h
struct SubDocSource;  // engine/sub_document.h

/// Options for bro.window.open (geometry/flags feed the secondary
/// window; `display` is a display INDEX like bro.json's, -1 = OS default).
struct WindowHostOptions {
    std::string src;
    std::string title = "bro";
    int width = 800;
    int height = 600;
    int x = kWindowPosUnset;
    int y = kWindowPosUnset;
    int display = -1;
    bool resizable = true;
    bool borderless = false;
    bool alwaysOnTop = false;
    bool hidden = false;   // forced true in headless (deterministic tests)
    int minWidth = 0, minHeight = 0;   // 0 = unconstrained
    int maxWidth = 0, maxHeight = 0;
    /// A folder the window's pages keep their storage and cookies in, apart
    /// from the app's; empty: with the app's.
    std::string storageFolder;
    /// `src` may be a data: URL, which runs as a page of the app: for a DevTools
    /// client, never for what a page asks to open.
    bool dataPages = false;

    /// Which of the above the CALLER passed explicitly.
    struct Provided {
        bool width = false, height = false, title = false;
        bool resizable = false, borderless = false, alwaysOnTop = false;
        bool minWidth = false, minHeight = false;
        bool maxWidth = false, maxHeight = false;
    } provided;
};

/// One secondary window host: a real OS window plus the isolated document
/// realm rendered into it.
struct WindowHost {
    uint64_t id = 0;        // bro-side handle id (stable across lifetime)
    uint32_t windowId = 0;     // the platform's window id, for event routing (0 until created)
    std::unique_ptr<platform::Window> window;
    WindowHostOptions opts; // requested state; geometry queried live once created
    bool pendingCreate = true;
    bool pendingClose = false;
    bool pendingLoad = false;   // opts.src is another page now
    bool focused = false;
    bool minimized = false;
    bool occluded = false;
    bool pageVisible = true;
    int width = 0, height = 0;  // client size in window coords
    float clearColor[4] = {0.07f, 0.07f, 0.09f, 1.0f};

    // Document realm
    double displayScale = 1.0;
    bool loadFired = false;
    std::vector<std::unique_ptr<canvas::CanvasScene>> canvasScenes;
    SubDocAnimations animations;      // its transitions and animations (before `document`: outlives it)
    std::unique_ptr<dom::Document> document;

    // Per-window input state
    MouseDispatchState mouseState;
    // A handle: the document frees its removed nodes (drainSubDocFrees), and
    // this then reads null rather than a freed element.
    dom::ElementHandle hoveredElement;
    float lastMouseX = 0.0f, lastMouseY = 0.0f;
    int pressedButtons = 0;
    // The pointer is in this window (moved in, not left): its hover is hit
    // tested again after its document changes (Engine::recheckHover).
    bool pointerIn = false;
    dom::ElementHandle controlDragElement;
    std::unique_ptr<TouchInput> touch;  // its fingers, once one has touched it (Engine::hostTouch)
    std::string resolvedCursor = "default";
    int boxW = 0, boxH = 0;

    // Render target. renderScale (device px per CSS px, the window's pixel
    // density) is written by the main thread at record time and read by the
    // raster thread at replay, ordered by the frame handshake like boxW/boxH.
    float renderScale = 1.0f;
    render::CommandBuffer cmdBuffer;
    // Drawn by the raster thread: `surface` this replay, `spare` the last
    // one's (a GPU image the compositor may still be sampling), swapped after.
    render::LayerSurface surface;
    render::LayerSurface spare;
    int surfW = 0, surfH = 0;
    PublishedFrame published;                  // what WindowHosts::present presents
    SubDocRecord recorded;                     // recordHostedDoc / replaySubDoc

    // Presentation (windowed): the window's own swapchain and presenter,
    // which draw the published frame over clearColor. Declared after
    // `window` so they are destroyed before it.
    std::unique_ptr<render::VulkanSwapchain> swapchain;
    std::unique_ptr<render::VulkanPresenter> presenter;

    SubDocRef subDoc();

    WindowHost();
    ~WindowHost();
};

class Engine;

/// Every secondary window host: opened and closed at the raster-idle drain
/// (processPending), looked up by id, platform window, or document, told of what
/// the OS does to their windows, and presented. Their input is Engine's
/// (window_host_input.cpp), which reaches them through here.
class WindowHosts {
public:
    using Hosts = std::vector<std::unique_ptr<WindowHost>>;

    explicit WindowHosts(Engine& engine);
    ~WindowHosts();
    WindowHosts(const WindowHosts&) = delete;
    WindowHosts& operator=(const WindowHosts&) = delete;

    const Hosts& all() const { return hosts_; }
    bool empty() const { return hosts_.empty(); }
    WindowHost* byId(uint64_t id) const;
    WindowHost* byWindowId(uint32_t windowId) const;
    WindowHost* forDocument(const dom::Document* doc) const;
    bool isDocument(const dom::Document* doc) const { return forDocument(doc) != nullptr; }
    // Every host whose OS window exists, closing ones included: the window system counts
    // them when it decides a main-window close is the last window's.
    bool anyLive() const;
    bool anyPresentable() const;
    bool anyOnScreen() const;  // neither minimized nor hidden
    bool anyFocused() const;
    // The host the keyboard, text input and IME follow; 0 for none.
    uint64_t focusedId() const { return focusedId_; }

    // Queued: the window and its document are made (or torn down) at the
    // next processPending, the raster-idle point.
    uint64_t open(const WindowHostOptions& opts);
    void close(uint64_t id);
    // Queued too: the window's document goes, and `src`'s is made in its
    // place, in the same window. One that does not load leaves it as it is.
    void navigate(uint64_t id, const std::string& src);
    void processPending();
    void destroyAll();

    // Present each host's last published frame on its own window.
    void present();
    // Advance each document's timers and animations; true while any is active.
    bool tick(double nowMs);
    // The window's size becomes the document's viewport, firing its 'resize'.
    void syncBox(WindowHost& h);
    // The hosts the raster thread replays: rebuilt only while it is idle, as
    // script may open a host at any time.
    void rebuildRasterHosts();
    const std::vector<WindowHost*>& rasterHosts() const { return rasterHosts_; }

    // What the OS did to a host's window (by platform window id).
    void resized(uint32_t windowId, int w, int h);
    void focusChanged(uint32_t windowId, bool focused);
    void minimizedChanged(uint32_t windowId, bool minimized);
    void occludedChanged(uint32_t windowId, bool occluded);
    void displayScaleChanged(uint32_t windowId);

private:
    void setVisibility(WindowHost& h, bool visible);
    void applyChildManifestDefaults(WindowHost& h, const std::string& appDir);
    void createPresenter(WindowHost& h);
    SubDocSource loadSource(const WindowHost& h) const;
    void createDoc(WindowHost& h, SubDocSource& source);
    void teardownDoc(WindowHost& h);
    void release(WindowHost& h);

    Engine& engine_;
    Hosts hosts_;
    uint64_t nextId_ = 1;
    uint64_t focusedId_ = 0;
    std::vector<WindowHost*> rasterHosts_;
};

} // namespace bro::engine
