#pragma once

#include "bronze_host/host_class.h"
#include "bronze_host/host_worker_listeners.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::canvas { class CanvasScene; }
namespace bro::dom { class Element; }
namespace bro::engine { class Engine; }
namespace bro::webgpu { class GPUCanvasContext; }

namespace bro::bronze_host {

/// Between a canvas on the page and the OffscreenCanvas that draws it, on
/// whichever thread that is (transferControlToOffscreen).
struct OffscreenLink;

/// An OffscreenCanvas on its way to another thread (host_worker_msg.h).
struct OffscreenTransfer {
    std::shared_ptr<OffscreenLink> link;   // null: it draws no canvas of the page
    int width = 0, height = 0;
};

struct OffscreenWebGL;   // host_offscreen_webgl.h

struct HostOffscreenCanvas {
    int width = 0, height = 0;
    // What getContext('2d') draws on; or, of a WebGL or WebGPU one, its picture
    // for whatever takes the canvas as an image.
    std::shared_ptr<canvas::CanvasScene> scene;
    std::unique_ptr<OffscreenWebGL> gl;
    std::shared_ptr<webgpu::GPUCanvasContext> gpu;   // on the page only
    std::shared_ptr<OffscreenLink> link;
    bool has2d = false;
    bool detached = false;                        // transferred away
    WorkerListeners events;

    HostOffscreenCanvas();
    ~HostOffscreenCanvas();
    void resize(int w, int h);
};

/// On the page and on each worker's thread.
void installOffscreenCanvasGlobals();
/// The page's canvases are put down before the engine's renderer goes.
void installOffscreenCanvasHooks(engine::Engine& engine);

HostOffscreenCanvas* offscreenCanvasOf(bronze::embed::Value v);
/// Its bitmap's scene, transparent black when nothing has drawn yet; null for
/// anything else, or for one of no size.
canvas::CanvasScene* offscreenSceneOf(bronze::embed::Value v);

bronze::embed::Value wrapOffscreenCanvas(const OffscreenTransfer& t);
/// Empty when `v` may go, and has; else why it may not.
std::string takeOffscreenCanvas(bronze::embed::Value v, OffscreenTransfer& out);

/// canvas.transferControlToOffscreen(): `el`'s scene shows what the result draws.
bronze::embed::Value transferCanvasControl(dom::Element* el, int width, int height);

/// The end of a thread's turn: what its OffscreenCanvases have drawn goes to
/// the canvases they draw, and their WebGL contexts' events are told.
void commitOffscreenCanvases();
/// Once a frame on the page: the same, and those canvases take it.
void showOffscreenCanvases();
/// A worker runs no more script: its WebGL contexts go, before the device can.
void releaseOffscreenCanvases();
/// What a listener of a canvas threw, to the realm's `error`.
void reportOffscreenThrow(bronze::embed::Value thrown);

/// PNG or JPEG bytes of straight RGBA pixels, and a Blob of bytes (dom_canvas.cpp).
bool encodeCanvasPixels(const std::vector<uint8_t>& rgba, int w, int h, const std::string& type, double quality,
                        std::vector<uint8_t>& bytes, std::string& outType);
bronze::embed::Value makeBlobOf(const std::vector<uint8_t>& bytes, const std::string& type);

}  // namespace bro::bronze_host
