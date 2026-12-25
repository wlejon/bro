#pragma once

// An OffscreenCanvas's WebGL context, on the page or in a worker. It is the
// page canvas's own (webgl::WebGL2RenderingContext and the binding over it);
// what differs is that no compositor samples its drawing buffer: what it drew
// is read back into a picture, for the canvas of the page it draws
// (host_offscreen_canvas.cpp) and for whatever takes the canvas as an image.
//
// Each JS thread that makes one has a WebGL thread of its own for them, which
// goes with the last. All of these are for the canvas's own thread.

#include "bronze_host/host_builder.h"
#include "gfx/paint.h"
#include "webgl/webgl_types.h"

#include <cstdint>
#include <memory>

namespace bro::webgl { class WebGL2RenderingContext; }

namespace bro::bronze_host {

struct HostOffscreenCanvas;

struct OffscreenWebGL {
    std::unique_ptr<webgl::WebGL2RenderingContext> context;
    ev::Persistent canvas;      // a WeakRef to the OffscreenCanvas, for its events
    gfx::ImageRef picture;      // what was last read, at `readAt`
    uint64_t readAt = 0;

    OffscreenWebGL();
    ~OffscreenWebGL();
};

/// Whether this worker's script may draw with the GPU: what its maker might
/// (mayDrawWithGpu). False until said, on every thread but the page's.
void allowOffscreenWebGL(bool allowed);

/// The context object, kept in oc.gl; null where there is no GPU to draw with.
/// `canvas` is oc's own object, and `version` 1 or 2.
Value makeOffscreenWebGL(HostOffscreenCanvas& oc, Value canvas, const webgl::ContextAttributes& attributes, int version);

/// What its drawing buffer holds, transparent where the context is lost.
gfx::ImageRef offscreenWebGLPicture(HostOffscreenCanvas& oc);
/// The same, when it was drawn on since the last frame end; else null.
gfx::ImageRef drawnOffscreenWebGL(HostOffscreenCanvas& oc);
/// Its picture was taken: the drawing buffer starts again, unless it is preserved.
void endOffscreenWebGLFrame(HostOffscreenCanvas& oc);
/// What it encoded reaches the GPU.
void settleOffscreenWebGL(HostOffscreenCanvas& oc);
/// webglcontextlost and webglcontextrestored, where one is due.
void tellOffscreenWebGLEvents(HostOffscreenCanvas& oc);

/// The canvas is going, or its thread is: the context is lost for good.
void retireOffscreenWebGL(std::unique_ptr<OffscreenWebGL> gl);
/// The thread runs no more script: what extension objects still named goes.
void releaseRetiredOffscreenWebGL();

}  // namespace bro::bronze_host
