#pragma once

// The canvases the GPU draws for script: getContext('webgl' / 'webgl2') and
// getContext('webgpu') contexts and getContext('kernel') displays. Each is the
// engine's, kept as long as its canvas lives, in the document or out of it.

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::dom { class Document; class Element; }
namespace bro::render { class KernelCanvas; class KernelCanvasBlit; }
namespace bro::webgl { class WebGL2RenderingContext; class WebGLThread; struct ContextAttributes; }
namespace bro::webgpu { class GPUCanvasContext; }

namespace bro::engine {

class Engine;

class GpuCanvases {
public:
    /// A canvas's context or display. `element` may dangle once the canvas is
    /// freed, so it is reached only through liveElement (the document and
    /// elementId resolve it safely).
    struct WebGL {
        std::unique_ptr<webgl::WebGL2RenderingContext> context;
        dom::Element* element = nullptr;  // non-owning
        dom::Document* document = nullptr;
        uint32_t elementId = 0;
    };
    struct Kernel {
        std::unique_ptr<render::KernelCanvas> canvas;
        dom::Element* element = nullptr;  // non-owning
        dom::Document* document = nullptr;
        uint32_t elementId = 0;
    };

    struct WebGPU {
        std::shared_ptr<webgpu::GPUCanvasContext> context;
        dom::Element* element = nullptr;  // non-owning
        dom::Document* document = nullptr;
        uint32_t elementId = 0;
    };
    /// What the script side of WebGPU is called for, once a page has touched it.
    struct WebGPUHooks {
        void (*turn)() = nullptr;      // a turn of the event loop: its promises, errors and events
        bool (*waiting)() = nullptr;   // something of its is under way, so turns are wanted
        void (*end)() = nullptr;       // the page is going, and its devices with it
    };

    explicit GpuCanvases(Engine& engine);
    ~GpuCanvases();
    GpuCanvases(const GpuCanvases&) = delete;
    GpuCanvases& operator=(const GpuCanvases&) = delete;

    /// The canvas's context, made on first call. `version` 1 is a
    /// getContext('webgl') context (WebGLRenderingContext). Null without a GPU.
    webgl::WebGL2RenderingContext* createWebGL(dom::Element* canvas,
                                               const webgl::ContextAttributes& attributes,
                                               int version = 2);
    /// The canvas's kernel display, made on first call. Null without a GPU.
    render::KernelCanvas* createKernel(dom::Element* canvas);
    /// The canvas's 'webgpu' context, made on first call at the size its
    /// width and height attributes give. Null without a GPU.
    std::shared_ptr<webgpu::GPUCanvasContext> createWebGPU(dom::Element* canvas);

    void setWebGPUHooks(const WebGPUHooks& hooks) { webgpuHooks_ = hooks; }
    bool webgpuWaiting() const { return webgpuHooks_.waiting && webgpuHooks_.waiting(); }

    // The context or display drawn for a layer's canvas, while it lives.
    webgl::WebGL2RenderingContext* webglFor(uint32_t elementId) const;
    render::KernelCanvas* kernelFor(uint32_t elementId) const;
    webgpu::GPUCanvasContext* webgpuFor(uint32_t elementId) const;

    // Drop the contexts whose canvas is gone. A canvas out of the document
    // keeps its context, as in a browser: put back, it shows what it drew.
    void prune();
    // Each in-document WebGL canvas's drawing buffer follows its width and
    // height attributes, else its box.
    void syncSizes();
    // Fire the webglcontextlost / webglcontextrestored events a context owes
    // its canvas (WEBGL_lose_context), a task after the call that caused them,
    // and give WebGPU its turn.
    void pumpContextEvents();

    // The composite under way is the live loop's frame (not a capture, a
    // compile or a headless step): a WebGL canvas may show the frame before
    // the one its script just ended while the WebGL thread finishes
    // replaying it (WebGL2RenderingContext::frameEnd's mayLag).
    bool framesMayLag() const { return framesMayLag_; }
    void setFramesMayLag(bool mayLag) { framesMayLag_ = mayLag; }

    // The contexts and displays of `doc`'s canvases go: the document is about
    // to (a frame's, a secondary window's).
    void release(const dom::Document* doc);

    // Every context and display goes (a reload).
    void clear();
    // And the WebGL thread with them, joined (shutdown, before the device).
    void shutdown();

private:
    static dom::Element* liveElement(dom::Element* element, dom::Document* document,
                                     uint32_t elementId);

    Engine& engine_;
    std::vector<WebGL> webgl_;
    // Lost with their documents (release), without a backend: another page's
    // script may hold their objects, which name them, until a reload.
    std::vector<std::unique_ptr<webgl::WebGL2RenderingContext>> retired_;
    std::vector<Kernel> kernels_;
    std::vector<WebGPU> webgpu_;
    WebGPUHooks webgpuHooks_;
    bool framesMayLag_ = false;
    // The thread every WebGL context's backend lives on: made with the first
    // context, kept until shutdown (after the contexts, before the device).
    std::shared_ptr<webgl::WebGLThread> webglThread_;
    // The kernel canvases' shared store pipelines: alive while one is.
    std::weak_ptr<render::KernelCanvasBlit> kernelBlit_;
};

} // namespace bro::engine
