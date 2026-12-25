#include "engine/gpu_canvases.h"
#include "engine/engine.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "layout/box.h"
#include "render/kernel_canvas.h"
#include "render/vulkan_context.h"
#include "webgl/webgl2_context.h"
#include "webgl/client/webgl_thread.h"
#include "webgpu/gpu/canvas_context.h"
#include "util/log.h"

#include <algorithm>
#include <cstdlib>
#include <string>

namespace bro::engine {

GpuCanvases::GpuCanvases(Engine& engine) : engine_(engine) {}
GpuCanvases::~GpuCanvases() = default;

dom::Element* GpuCanvases::liveElement(dom::Element* element, dom::Document* document,
                                       uint32_t elementId) {
    if (!element || !document) return nullptr;
    if (!dom::Document::isLiveDocument(document)) return nullptr;
    auto* node = document->resolveNode(element, elementId);
    return node ? static_cast<dom::Element*>(node) : nullptr;
}

webgl::WebGL2RenderingContext* GpuCanvases::createWebGL(dom::Element* canvas,
                                                        const webgl::ContextAttributes& attributes,
                                                        int version) {
    render::VulkanContext* vk = engine_.vulkanContext();
    if (!vk) return nullptr;

    if (canvas && canvas->webglContext()) {
        return static_cast<webgl::WebGL2RenderingContext*>(canvas->webglContext());
    }

    // The drawing buffer is the canvas's width/height attributes when it has
    // them (what syncSizes keeps it at every frame after), else its laid-out
    // box, else the viewport for a canvas in the document and the web's
    // 300x150 for one outside it (a capability probe's
    // createElement('canvas'), which xeokit then reads back as a size).
    // Starting from the box or viewport when the attributes say otherwise
    // left a `canvas.width = 64` canvas with a 1920x1080 buffer until the
    // next frame, so a draw + readPixels in the same turn saw a 64-pixel
    // corner of a stretched image.
    int cw = engine_.viewportWidth(), ch = engine_.viewportHeight();
    if (canvas) {
        const dom::Node* root = canvas;
        while (root->parentNode()) root = root->parentNode();
        const bool inDocument =
            root->nodeType() == dom::NodeType::Document ||
            (root->nodeType() == dom::NodeType::Element &&
             (static_cast<const dom::Element*>(root)->tagName() == "html" ||
              static_cast<const dom::Element*>(root)->tagName() == "HTML"));
        if (!inDocument) {
            cw = 300;
            ch = 150;
        }
        auto& box = canvas->layoutBox();
        if (box.contentRect.width > 0) cw = static_cast<int>(box.contentRect.width);
        if (box.contentRect.height > 0) ch = static_cast<int>(box.contentRect.height);
        const auto attrInt = [canvas](const char* name, int fallback) {
            const std::string& v = canvas->getAttribute(name);
            const int n = v.empty() ? 0 : std::atoi(v.c_str());
            return n > 0 ? n : fallback;
        };
        cw = attrInt("width", cw);
        ch = attrInt("height", ch);
    }
    if (!webglThread_) webglThread_ = std::make_shared<webgl::WebGLThread>();
    auto ctx = std::make_unique<webgl::WebGL2RenderingContext>(cw, ch, *vk, attributes, webglThread_,
                                                                version);
    auto* out = ctx.get();
    if (canvas) {
        canvas->setWebglContext(out);
        canvas->markPaintDirty();  // it is a layer now, in a document that may be still
    }
    webgl_.push_back({std::move(ctx), canvas, canvas ? canvas->document() : nullptr,
                      canvas ? canvas->nodeId() : 0u});
    return out;
}

render::KernelCanvas* GpuCanvases::createKernel(dom::Element* canvas) {
    render::VulkanContext* vk = engine_.vulkanContext();
    if (!vk || !canvas) return nullptr;
    if (canvas->kernelCanvas()) return static_cast<render::KernelCanvas*>(canvas->kernelCanvas());
    std::shared_ptr<render::KernelCanvasBlit> blit = kernelBlit_.lock();
    if (!blit) {
        blit = std::make_shared<render::KernelCanvasBlit>(*vk);
        if (!blit->valid()) LOG_ERROR("kernel canvas: %s", blit->error().c_str());
        kernelBlit_ = blit;
    }
    auto display = std::make_unique<render::KernelCanvas>(*vk, std::move(blit));
    render::KernelCanvas* out = display.get();
    canvas->setKernelCanvas(out);
    canvas->markPaintDirty();
    kernels_.push_back({std::move(display), canvas, canvas->document(), canvas->nodeId()});
    return out;
}

std::shared_ptr<webgpu::GPUCanvasContext> GpuCanvases::createWebGPU(dom::Element* canvas) {
    render::VulkanContext* vk = engine_.vulkanContext();
    if (!vk || !canvas) return nullptr;
    for (const WebGPU& e : webgpu_)
        if (e.context.get() == canvas->webgpuContext()) return e.context;
    const auto size = [canvas](const char* name, uint32_t otherwise) {
        const std::string& v = canvas->getAttribute(name);
        const int n = v.empty() ? -1 : std::atoi(v.c_str());
        return n >= 0 ? static_cast<uint32_t>(n) : otherwise;
    };
    auto context = std::make_shared<webgpu::GPUCanvasContext>(*vk, size("width", 300), size("height", 150));
    canvas->setWebgpuContext(context.get());
    canvas->markPaintDirty();
    webgpu_.push_back({context, canvas, canvas->document(), canvas->nodeId()});
    return context;
}

webgl::WebGL2RenderingContext* GpuCanvases::webglFor(uint32_t elementId) const {
    for (auto& e : webgl_)
        if (e.context && e.element && e.elementId == elementId) return e.context.get();
    return nullptr;
}

render::KernelCanvas* GpuCanvases::kernelFor(uint32_t elementId) const {
    for (auto& e : kernels_)
        if (e.canvas && e.elementId == elementId && liveElement(e.element, e.document, e.elementId))
            return e.canvas.get();
    return nullptr;
}

webgpu::GPUCanvasContext* GpuCanvases::webgpuFor(uint32_t elementId) const {
    for (auto& e : webgpu_)
        if (e.elementId == elementId && liveElement(e.element, e.document, e.elementId)) return e.context.get();
    return nullptr;
}

void GpuCanvases::prune() {
    webgl_.erase(std::remove_if(webgl_.begin(), webgl_.end(),
                                [](const WebGL& e) {
                                    return e.element && !liveElement(e.element, e.document, e.elementId);
                                }),
                 webgl_.end());
    // A kernel canvas's display goes with its canvas the same way.
    kernels_.erase(std::remove_if(kernels_.begin(), kernels_.end(),
                                  [](const Kernel& e) {
                                      return !liveElement(e.element, e.document, e.elementId);
                                  }),
                   kernels_.end());
    std::erase_if(webgpu_, [](const WebGPU& e) { return !liveElement(e.element, e.document, e.elementId); });
}

void GpuCanvases::syncSizes() {
    for (auto& entry : webgl_) {
        if (!entry.context) continue;
        dom::Element* el = liveElement(entry.element, entry.document, entry.elementId);
        // Out of the document a canvas has no box: its drawing buffer stays
        // as it is (a resize would clear it) until it is laid out again.
        if (!el) continue;
        const dom::Node* root = el;
        while (root->parentNode()) root = root->parentNode();
        const auto* rootEl = static_cast<const dom::Element*>(root);
        if (rootEl->tagName() != "html" && rootEl->tagName() != "HTML") continue;
        auto& box = el->layoutBox();
        int elemW = static_cast<int>(box.contentRect.width);
        int elemH = static_cast<int>(box.contentRect.height);

        int cw = elemW > 0 ? elemW : 300;
        int ch = elemH > 0 ? elemH : 150;
        if (el->hasAttribute("width")) {
            try { cw = std::stoi(el->getAttribute("width")); } catch (...) {}
        }
        if (el->hasAttribute("height")) {
            try { ch = std::stoi(el->getAttribute("height")); } catch (...) {}
        }
        if (cw > 0 && ch > 0 &&
            (cw != entry.context->canvasWidth() || ch != entry.context->canvasHeight())) {
            entry.context->resize(cw, ch);
        }
    }
}

void GpuCanvases::pumpContextEvents() {
    // A turn of the event loop: query availability WebGL latched for the
    // tasks before may change from here (WebGLClient::queryStatus).
    webgl::webglEventLoopTurn();
    // Indexed: a listener may create another context, growing the vector.
    for (size_t i = 0; i < webgl_.size(); ++i) {
        webgl::WebGL2RenderingContext* ctx = webgl_[i].context.get();
        dom::Element* canvas = liveElement(webgl_[i].element, webgl_[i].document, webgl_[i].elementId);
        if (!ctx || !canvas) continue;
        switch (ctx->takeContextEvent()) {
            case webgl::WebGL2RenderingContext::ContextEvent::Lost: {
                // Only a cancelled lost event lets the page restore the context.
                dom::Event lost("webglcontextlost", /*bubbles=*/false, /*cancelable=*/true);
                dom::dispatchDomEvent(canvas, lost);
                if (!lost.defaultPrevented()) ctx->forbidRestore();
                break;
            }
            case webgl::WebGL2RenderingContext::ContextEvent::Restored: {
                dom::Event restored("webglcontextrestored", /*bubbles=*/false, /*cancelable=*/false);
                dom::dispatchDomEvent(canvas, restored);
                break;
            }
            default: break;
        }
    }
    if (webgpuHooks_.turn) webgpuHooks_.turn();
}

void GpuCanvases::release(const dom::Document* doc) {
    if (!doc) return;
    for (WebGL& e : webgl_) {
        if (e.document != doc || !e.context) continue;
        if (dom::Element* el = liveElement(e.element, e.document, e.elementId)) el->setWebglContext(nullptr);
        e.context->retire();
        retired_.push_back(std::move(e.context));
    }
    std::erase_if(webgl_, [doc](const WebGL& e) { return e.document == doc; });
    std::erase_if(kernels_, [doc](const Kernel& e) {
        if (e.document != doc) return false;
        if (dom::Element* el = liveElement(e.element, e.document, e.elementId)) el->setKernelCanvas(nullptr);
        return true;
    });
    std::erase_if(webgpu_, [doc](const WebGPU& e) {
        if (e.document != doc) return false;
        if (dom::Element* el = liveElement(e.element, e.document, e.elementId)) el->setWebgpuContext(nullptr);
        return true;
    });
}

void GpuCanvases::clear() {
    webgl_.clear();
    retired_.clear();
    kernels_.clear();
    // The canvases hold textures of the page's devices: they go first.
    webgpu_.clear();
    if (webgpuHooks_.end) webgpuHooks_.end();
}

void GpuCanvases::shutdown() {
    clear();
    webglThread_.reset();  // joined: every context's backend is gone
}

} // namespace bro::engine
