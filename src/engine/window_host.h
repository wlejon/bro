#pragma once

#include "engine/engine_config.h"
#include "engine/published_frame.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/sub_doc_animations.h"
#include "dom/node_handle.h"
#include "render/command_buffer.h"
#include "render/skia_backend.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::platform { class Window; }
namespace bro::render { class VulkanSwapchain; class VulkanPresenter; }
namespace bro::dom { class Document; class Element; }
namespace bro::canvas { class CanvasScene; }

namespace bro::engine {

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
    uint32_t sdlId = 0;     // SDL windowID for event routing (0 until created)
    std::unique_ptr<platform::Window> window;
    WindowHostOptions opts; // requested state; geometry queried live once created
    bool pendingCreate = true;
    bool pendingClose = false;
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
    PublishedFrame published;                  // what compositeWindowHosts presents
    SubDocRecord recorded;                     // recordSubDoc / replaySubDoc

    // Presentation (windowed): the window's own swapchain and presenter,
    // which draw the published frame over clearColor. Declared after
    // `window` so they are destroyed before it.
    std::unique_ptr<render::VulkanSwapchain> swapchain;
    std::unique_ptr<render::VulkanPresenter> presenter;

    WindowHost();
    ~WindowHost();
};

} // namespace bro::engine
