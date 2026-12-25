#include "bronze_host/bronze_host.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_context.h"
#include "bronze_host/webgl_internal.h"
#include "bronze_host/webgpu_bindings.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_canvas_source.h"
#include "bronze_host/host_image_encode.h"
#include "bronze_host/host_canvas_wide.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_window_open.h"

#include "engine/engine.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "canvas/canvas_scene.h"
#include "webgl/webgl2_context.h"
#include "webgpu/gpu/canvas_context.h"
#include "broimage/encode.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "scene/scene_graph.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include "render/kernel_canvas.h"
#include "render/vulkan_compute.h"
#include <brokernel/api.h>
#include <brotensor/api.h>
#include <brotensor/tensor.h>

namespace bro::bronze_host {

Value createSceneGraphValue(scene::SceneGraph* sg, dom::Element* canvas);

namespace {

struct CanvasState {
    dom::Element* el = nullptr;
    webgl::WebGL2RenderingContext* glCtx = nullptr;
    bool hasGl = false;
    // The context type this canvas was first asked for. A canvas has ONE
    // context mode for its life (HTML: getContext with a different type on a
    // canvas already in a mode answers null). Without it `getContext('webgl') ||
    // getContext('2d')` gives one element both a WebGL drawing buffer and a
    // CanvasScene, and the compositor draws both.
    std::string contextType;
    // Cached GPU ComputeBuffer used when KernelCanvasContext.present() receives
    // a GpuTensor or host/shared KernelBuffer that needs upload into bro's Vulkan.
    std::shared_ptr<render::ComputeBuffer> presentStageBuf;
};

webgpu::GPUCanvasContext* webgpuContextOf(const dom::Element* el) {
    return static_cast<webgpu::GPUCanvasContext*>(el->webgpuContext());
}

// The drawing-buffer resize behind `canvas.width = w` / `canvas.height = h`
// and the width/height attributes. The bitmap of a 2D canvas follows the
// intrinsic size (a zero is a real, empty bitmap there); a WebGL drawing
// buffer keeps its size on a zero, because a 0x0
// drawing buffer is an error every following draw repeats.
void resizeBacking(CanvasState* cs, int w, int h, bool widthChanged) {
    if (!cs || !cs->el) return;
    // A bitmaprenderer canvas displays the ImageBitmap it was handed at that
    // bitmap's own size; its width/height attributes do not resize or clear
    // it.
    if (cs->contextType == "bitmaprenderer" || cs->contextType == "offscreen") return;
    if (auto* cScene = static_cast<canvas::CanvasScene*>(cs->el->canvasScene())) {
        if (widthChanged) cScene->setIntrinsicWidth(w); else cScene->setIntrinsicHeight(h);
        cScene->reset();
    }
    if (cs->glCtx) {
        const int curW = cs->glCtx->canvasWidth();
        const int curH = cs->glCtx->canvasHeight();
        if (widthChanged) {
            if (w > 0 && w != curW) cs->glCtx->resize(w, curH);
        } else {
            if (h > 0 && h != curH) cs->glCtx->resize(curW, h);
        }
    }
    // (Setting either to what it is blanks it too.)
    if (auto* gpu = webgpuContextOf(cs->el)) {
        const uint32_t size = static_cast<uint32_t>(std::max(widthChanged ? w : h, 0));
        gpu->resize(widthChanged ? size : gpu->width(), widthChanged ? gpu->height() : size);
    }
}

struct HostCanvasesState {
    std::unordered_map<dom::Element*, std::unique_ptr<CanvasState>> canvases;
};

auto& hostCanvases() {
    return hostContext().slot<HostCanvasesState>(HostSlot::Canvases).canvases;
}

HostCanvasesState* hostCanvasesIfPresent() {
    return hostContext().slotIfPresent<HostCanvasesState>(HostSlot::Canvases);
}

}  // namespace

// getContext('webgl2', attributes): the WebGLContextAttributes dictionary,
// each member its IDL default when absent. A value read from the dictionary
// may run a getter; each is converted before the next is read. False for a
// powerPreference that is not a WebGLPowerPreference (a TypeError).
bool contextAttributesOf(Value options, webgl::ContextAttributes& out) {
    out = {};
    if (!ev::isObject(options)) return true;
    ev::Persistent opts(options);
    auto flag = [&opts](const char* name, bool& member) {
        Value v = getOrThrow(opts.get(), name);
        if (!ev::isUndefined(v)) member = ev::toBool(v);
    };
    flag("alpha", out.alpha);
    flag("depth", out.depth);
    flag("stencil", out.stencil);
    flag("antialias", out.antialias);
    flag("premultipliedAlpha", out.premultipliedAlpha);
    flag("preserveDrawingBuffer", out.preserveDrawingBuffer);
    flag("failIfMajorPerformanceCaveat", out.failIfMajorPerformanceCaveat);
    flag("desynchronized", out.desynchronized);
    flag("xrCompatible", out.xrCompatible);
    Value pp = getOrThrow(opts.get(), "powerPreference");
    if (!ev::isUndefined(pp)) {
        const std::string name = ev::toUtf8(pp);
        using PP = webgl::ContextAttributes::PowerPreference;
        if (name == "low-power") out.powerPreference = PP::LowPower;
        else if (name == "high-performance") out.powerPreference = PP::HighPerformance;
        else if (name != "default") return false;
    }
    return true;
}

namespace {

CanvasState* canvasStateFor(dom::Element* el) {
    if (!el) return nullptr;
    auto* st = hostCanvasesIfPresent();
    if (!st) return nullptr;
    auto it = st->canvases.find(el);
    return it != st->canvases.end() ? it->second.get() : nullptr;
}

int attributeOr(dom::Element* el, const char* name, int fallback) {
    if (!el) return fallback;
    const std::string& v = el->getAttribute(name);
    return v.empty() ? fallback : std::atoi(v.c_str());
}

int canvasWidthOf(CanvasState* cs) {
    if (!cs || !cs->el) return 300;
    if (cs->glCtx) return cs->glCtx->canvasWidth();
    return attributeOr(cs->el, "width", 300);
}

int canvasHeightOf(CanvasState* cs) {
    if (!cs || !cs->el) return 150;
    if (cs->glCtx) return cs->glCtx->canvasHeight();
    return attributeOr(cs->el, "height", 150);
}

// The canvas's bitmap as it is displayed, at ITS size — which is not always
// the width/height attributes: a bitmaprenderer canvas shows the ImageBitmap
// it was handed at that bitmap's size, and an attribute-less 2D canvas
// follows its layout box. The CanvasScene's own size is the one its surface
// has, so the snapshot is taken at exactly that. False with no pixels.
bool readCanvasBitmap(CanvasState* cs, std::vector<uint8_t>& out, int& w, int& h) {
    w = h = 0;
    if (!cs || !cs->el) return false;
    if (cs->glCtx) {
        if (!cs->glCtx->readCanvasStraight(out)) return false;
        w = cs->glCtx->canvasWidth();
        h = cs->glCtx->canvasHeight();
        return w > 0 && h > 0;
    }
    if (webgpuContextOf(cs->el)) return readWebGPUCanvas(cs->el, out, w, h);
    if (cs->el->sceneGraph()) return readSceneCanvas(cs->el, out, w, h);
    auto* scene = static_cast<canvas::CanvasScene*>(cs->el->canvasScene());
    if (!scene) {
        // No context yet: its bitmap is transparent black at its size, which
        // toDataURL / toBlob encode (Chromium's answer; null only at 0 size).
        w = canvasWidthOf(cs);
        h = canvasHeightOf(cs);
        if (w <= 0 || h <= 0) return false;
        out.assign(static_cast<size_t>(w) * h * 4, 0);
        return true;
    }
    w = scene->width();
    h = scene->height();
    if (w <= 0 || h <= 0) return false;
    const uint8_t* p = scene->snapshotPixels(w, h);
    if (!p) return false;
    out.assign(p, p + static_cast<size_t>(w) * h * 4);
    return true;
}

// PNG, or JPEG (alpha composited onto black, as browsers do), WebP or AVIF
// when asked for; an unknown type is PNG (HTML: "image/png" is the fallback).
bool encodeCanvasBitmap(const std::vector<uint8_t>& px, int w, int h, const std::string& type,
                        double quality, std::vector<uint8_t>& bytes, std::string& outType) {
    if (encodeCanvasModern(px, w, h, type, quality, bytes)) {
        outType = type;
        return true;
    }
    bytes.clear();
    outType = "image/png";
    if (type == "image/jpeg" || type == "image/jpg") {
        std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
        for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) {
            const uint8_t alpha = px[i * 4 + 3];
            for (int c = 0; c < 3; ++c) {
                rgb[i * 3 + c] = static_cast<uint8_t>((px[i * 4 + c] * alpha + 127) / 255);
            }
        }
        int q = (quality > 0.0 && quality <= 1.0) ? static_cast<int>(quality * 100.0 + 0.5) : 92;
        if (q < 1) q = 1;
        if (broimage::encode_jpeg_memory(bytes, rgb.data(), w, h, 3, q)) {
            outType = "image/jpeg";
        }
    }
    if (outType == "image/png") {
        bytes.clear();
        if (!broimage::encode_png_memory(bytes, px.data(), w, h, 4)) bytes.clear();
    }
    return !bytes.empty();
}

// What toDataURL and toBlob make of the canvas. False with no pixels.
bool encodeCanvas(CanvasState* cs, const std::string& type, double quality, std::vector<uint8_t>& bytes, std::string& outType) {
    if (cs && cs->el && cs->contextType == "2d") {
        auto* scene = static_cast<canvas::CanvasScene*>(cs->el->canvasScene());
        if (wantsCanvasPng(scene, type)) {
            outType = "image/png";
            return scene->width() > 0 && scene->height() > 0 && encodeCanvasPng(*scene, bytes);
        }
    }
    std::vector<uint8_t> pixels;
    int w = 0, h = 0;
    return readCanvasBitmap(cs, pixels, w, h) && encodeCanvasBitmap(pixels, w, h, type, quality, bytes, outType);
}

// ImageBitmapRenderingContext — getContext('bitmaprenderer'). The canvas gets
// an ordinary CanvasScene, and transferFromImageBitmap replaces its whole
// bitmap with the ImageBitmap (recorded as a putImage, so it travels through
// the same command stream to the canvas worker as any 2D draw; the scene
// adopts the image rather than copying it into a surface of its size) and
// detaches the ImageBitmap, which is the "transfer".
HostClass g_bitmapRendererClass;

Value makeBitmapRendererContextValue(const ev::Persistent& canvasRoot, dom::Element* el) {
    if (firstInRealm(&g_bitmapRendererClass))
        g_bitmapRendererClass.install("ImageBitmapRenderingContext", 0, nullptr, nullptr);
    ObjectBuilder b;
    b.set("canvas", canvasRoot.get());
    b.def("transferFromImageBitmap", 1, [el](Value, std::span<const Value> a) -> Value {
        CanvasState* cs = canvasStateFor(el);
        if (!cs || !cs->el) return ev::undefined();
        auto* scene = static_cast<canvas::CanvasScene*>(cs->el->canvasScene());
        Value arg = a.empty() ? ev::undefined() : a[0];
        if (ev::isNull(arg) || ev::isUndefined(arg)) {
            // null: the output bitmap becomes transparent black at the
            // canvas's own size.
            if (scene) {
                scene->setIntrinsicSize(canvasWidthOf(cs), canvasHeightOf(cs));
                scene->reset();
            }
            return ev::undefined();
        }
        HostImageBitmap* bmp = hostImageBitmapOfMut(arg);
        if (!bmp) {
            return ev::throwTypeError(
                "ImageBitmapRenderingContext.transferFromImageBitmap: argument is not an ImageBitmap");
        }
        if (bmp->closed) {
            return ev::throwValue(hostMakeDomError("InvalidStateError",
                "ImageBitmapRenderingContext.transferFromImageBitmap: the ImageBitmap is detached"));
        }
        if (scene && bmp->width > 0 && bmp->height > 0 && bmp->image()) {
            scene->setIntrinsicSize(bmp->width, bmp->height);
            scene->reset();
            // The bitmap's own image, not a copy of its pixels; on the GPU the
            // replay copies from its texture, uploading since it arrived.
            scene->putImage(bmp->image(), bmp->upload);
        }
        bmp->detach();
        return ev::undefined();
    });
    Value proto = g_bitmapRendererClass.prototype();
    return ev::setPrototype(b.get(), proto);
}

// KernelCanvasContext — getContext('kernel') (docs/kernel-api.js): the
// canvas shows a KernelBuffer's texels, copied on the GPU into the image its
// layer composites (render::KernelCanvas), after the kernels that wrote them.
HostClass g_kernelCanvasClass;

Value makeKernelCanvasContextValue(const ev::Persistent& canvasRoot, dom::Element* el) {
    if (firstInRealm(&g_kernelCanvasClass)) g_kernelCanvasClass.install("KernelCanvasContext", 0, nullptr, nullptr);
    ObjectBuilder b;
    b.set("canvas", canvasRoot.get());
    b.def("present", 1, [el](Value, std::span<const Value> a) -> Value {
        CanvasState* cs = canvasStateFor(el);
        auto* eng = hostEngine();
        auto* display = cs && cs->el ? static_cast<render::KernelCanvas*>(cs->el->kernelCanvas()) : nullptr;
        if (!display || !eng) return ev::throwTypeError("KernelCanvasContext.present: the canvas has no display");
        render::KernelCanvas::Format format = render::KernelCanvas::Format::RGBA8;
        bool formatExplicit = false;
        double offset = 0.0;
        const Rooted srcVal(argAt(a, 0));
        const Rooted opts(argAt(a, 1));
        if (ev::isObject(opts)) {
            Value f = ev::getProperty(opts, "format");
            if (!ev::isUndefined(f)) {
                const std::string name = ev::toUtf8(f);
                if (name == "rgba32f") { format = render::KernelCanvas::Format::RGBA32F; formatExplicit = true; }
                else if (name == "rgba8") { format = render::KernelCanvas::Format::RGBA8; formatExplicit = true; }
                else
                    return ev::throwTypeError("KernelCanvasContext.present: format is 'rgba8' or 'rgba32f', not '" +
                                              name + "'");
            }
            Value o = ev::getProperty(opts, "byteOffset");
            if (!ev::isUndefined(o)) offset = ev::toDouble(o);
        }
        if (!(offset >= 0.0) || offset != static_cast<double>(static_cast<uint64_t>(offset)))
            return ev::throwRangeError("KernelCanvasContext.present: byteOffset is not a byte count");
        render::VulkanCompute* compute = engineCompute();
        if (compute && compute->inBackground())
            return ev::throwTypeError("KernelCanvasContext.present: inside bro.kernel.background");
        const int w = canvasWidthOf(cs), h = canvasHeightOf(cs);
        if (w <= 0 || h <= 0)
            return ev::throwRangeError("KernelCanvasContext.present: the canvas has no pixels");

        uint64_t byteOffset = static_cast<uint64_t>(offset);
        std::shared_ptr<render::ComputeBuffer> buffer = computeBufferWithOffset(srcVal.get(), byteOffset);
        if (!buffer) {
            if (!compute) return ev::throwTypeError("KernelCanvasContext.present: no GPU compute context");
            const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
            brotensor::Tensor* tensor = brotensor::api::getTensorFromHandle(srcVal.get());
            if (tensor) {
                if (!formatExplicit && tensor->dtype == brotensor::Dtype::FP32 && tensor->bytes() >= pixels * 16) {
                    format = render::KernelCanvas::Format::RGBA32F;
                }
                const size_t needBytes = pixels * (format == render::KernelCanvas::Format::RGBA32F ? 16u : 4u);
                if (tensor->bytes() < needBytes) {
                    return ev::throwRangeError("KernelCanvasContext.present: GpuTensor is smaller than canvas frame");
                }
                std::string err;
                if (!cs->presentStageBuf || static_cast<size_t>(cs->presentStageBuf->size()) < needBytes) {
                    cs->presentStageBuf = compute->createBuffer(needBytes, &err);
                    if (!cs->presentStageBuf) {
                        return ev::throwError("KernelCanvasContext.present: " + (err.empty() ? "staging allocation failed" : err));
                    }
                }
                if (!copyTensorToComputeBuffer(engineVulkanContext(), *tensor, *cs->presentStageBuf, 0, needBytes, &err)) {
                    return ev::throwError("KernelCanvasContext.present: " + (err.empty() ? "GPU tensor copy failed" : err));
                }
                buffer = cs->presentStageBuf;
                byteOffset = 0;
            } else if (auto kb = brokernel::api::bufferOf(srcVal.get())) {
                const size_t needBytes = pixels * (format == render::KernelCanvas::Format::RGBA32F ? 16u : 4u);
                if (kb->bytes() < byteOffset + needBytes) {
                    return ev::throwRangeError("KernelCanvasContext.present: buffer is smaller than canvas frame");
                }
                std::string err;
                if (!cs->presentStageBuf || static_cast<size_t>(cs->presentStageBuf->size()) < needBytes) {
                    cs->presentStageBuf = compute->createBuffer(needBytes, &err);
                    if (!cs->presentStageBuf) {
                        return ev::throwError("KernelCanvasContext.present: " + (err.empty() ? "staging allocation failed" : err));
                    }
                }
                std::vector<uint8_t> staging(needBytes);
                if (!kb->read(static_cast<size_t>(byteOffset), staging.data(), needBytes, &err)) {
                    return ev::throwError("KernelCanvasContext.present: " + (err.empty() ? "buffer read failed" : err));
                }
                if (!compute->write(*cs->presentStageBuf, 0, staging.data(), needBytes)) {
                    return ev::throwError("KernelCanvasContext.present: failed uploading pixels to canvas");
                }
                buffer = cs->presentStageBuf;
                byteOffset = 0;
            } else {
                return ev::throwTypeError("KernelCanvasContext.present: the buffer is not a KernelBuffer or GpuTensor");
            }
        }
        std::string err;
        if (!display->present(*buffer, byteOffset, static_cast<uint32_t>(w),
                              static_cast<uint32_t>(h), format, &err))
            return ev::throwRangeError("KernelCanvasContext.present: " + (err.empty() ? "the canvas has no pixels" : err));
        eng->requestPresent();
        return ev::undefined();
    });
    Value proto = g_kernelCanvasClass.prototype();
    return ev::setPrototype(b.get(), proto);
}

}  // namespace

void cleanupCanvasForElement(dom::Element* el) {
    if (!el) return;
    if (auto* st = hostCanvasesIfPresent()) st->canvases.erase(el);
}

canvas::CanvasScene* liveCanvasSceneFor(dom::Element* el) {
    CanvasState* cs = canvasStateFor(el);
    return (cs && cs->el) ? static_cast<canvas::CanvasScene*>(cs->el->canvasScene()) : nullptr;
}

dom::Element* liveCanvasElementFor(dom::Element* el) {
    CanvasState* cs = canvasStateFor(el);
    return cs ? cs->el : nullptr;
}

void clearHostCanvases() {
    if (auto* st = hostCanvasesIfPresent()) st->canvases.clear();
}

namespace {

// A canvas element's object: an element born on HTMLCanvasElement.prototype
// (decorateCanvasProto), with the drawing-buffer state its members read.
Value makeCanvasValue(dom::Element* el) {
    auto& slot = hostCanvases()[el];
    if (!slot) {
        slot = std::make_unique<CanvasState>();
        slot->el = el;
    }
    ObjectBuilder b(makeElementHandleObject(el));
    installElementCore(b, el);
    Value built = b.get();
    noteHostElementValue(el, built);
    return built;
}

}  // namespace

// HTMLCanvasElement.prototype: the members every canvas shares, each reading
// its element from the receiver (host_html_interfaces.cpp installs it).
void decorateCanvasProto(ObjectBuilder& b) {
    b.accessor("width",
               [](Value self, std::span<const Value>) {
                   dom::Element* el = hostElementOf(self);
                   CanvasState* cs = canvasStateFor(el);
                   return ev::fromDouble(canvasWidthOf(cs));
               },
               [](Value self, std::span<const Value> a) {
                   dom::Element* el = hostElementOf(self);
                   CanvasState* cs = canvasStateFor(el);
                   if (!cs || !cs->el) return ev::undefined();
                   int w = i32At(a, 0);
                   cs->el->setAttribute("width", std::to_string(w));
                   resizeBacking(cs, w, 0, /*widthChanged=*/true);
                   return ev::undefined();
               });
    b.accessor("height",
               [](Value self, std::span<const Value>) {
                   dom::Element* el = hostElementOf(self);
                   CanvasState* cs = canvasStateFor(el);
                   return ev::fromDouble(canvasHeightOf(cs));
               },
               [](Value self, std::span<const Value> a) {
                   dom::Element* el = hostElementOf(self);
                   CanvasState* cs = canvasStateFor(el);
                   if (!cs || !cs->el) return ev::undefined();
                   int h = i32At(a, 0);
                   cs->el->setAttribute("height", std::to_string(h));
                   resizeBacking(cs, 0, h, /*widthChanged=*/false);
                   return ev::undefined();
               });

    b.accessor("clientWidth",
               [](Value self, std::span<const Value>) {
                   dom::Element* el = hostElementOf(self);
                   CanvasState* cs = canvasStateFor(el);
                   if (!cs || !cs->el) return ev::fromDouble(0);
                   if (auto* eng = hostEngine()) {
                       eng->flushLayoutForRead(cs->el->document());
                   }
                   auto& box = cs->el->layoutBox();
                   double w = box.contentRect.width;
                   return ev::fromDouble(w > 0 ? w : canvasWidthOf(cs));
               },
               nullptr);
    b.accessor("clientHeight",
               [](Value self, std::span<const Value>) {
                   dom::Element* el = hostElementOf(self);
                   CanvasState* cs = canvasStateFor(el);
                   if (!cs || !cs->el) return ev::fromDouble(0);
                   if (auto* eng = hostEngine()) {
                       eng->flushLayoutForRead(cs->el->document());
                   }
                   auto& box = cs->el->layoutBox();
                   double h = box.contentRect.height;
                   return ev::fromDouble(h > 0 ? h : canvasHeightOf(cs));
               },
               nullptr);

    b.def("getBoundingClientRect", 0, [](Value self, std::span<const Value>) {
        dom::Element* el = hostElementOf(self);
        CanvasState* cs = canvasStateFor(el);
        if (!cs || !cs->el) return makeHostRectValue(0, 0, 0, 0);
        dom::AbsoluteRect r = borderBoxOf(cs->el);
        r.y -= viewportScrollOf(cs->el);   // client coordinates
        return makeHostRectValue(r.x, r.y, r.width, r.height);
    });
    b.def("setAttribute", 2, [](Value self, std::span<const Value> a) {
        dom::Element* el = hostElementOf(self);
        CanvasState* cs = canvasStateFor(el);
        if (!cs || !cs->el) return ev::undefined();
        Value nameV = argAt(a, 0);
        if (!ev::isObject(nameV) && !ev::isUndefined(nameV)) {
            std::string name = ev::toUtf8(nameV);
            // Read after the name's conversion, which allocates for a
            // non-string: the argument slot is current, a copy taken before
            // it would not be.
            Value valV = argAt(a, 1);
            std::string val = hostDomString(valV);
            if (!cs->el) return ev::undefined();  // the value's toString may have run script
            cs->el->setAttribute(name, val);
            if (name == "width") {
                resizeBacking(cs, std::atoi(val.c_str()), 0, /*widthChanged=*/true);
            } else if (name == "height") {
                resizeBacking(cs, 0, std::atoi(val.c_str()), /*widthChanged=*/false);
            }
        }
        return ev::undefined();
    });
    b.def("getContext", 1, [](Value thisVal, std::span<const Value> a) {
        dom::Element* el = hostElementOf(thisVal);
        // `thisVal` is a plain copy, current only at entry, and almost every
        // call below allocates: root it first. The canvas object and each
        // context value built here live in Persistents, read back with get()
        // right where they are used.
        ev::Persistent thisRoot(thisVal);
        if (!canvasStateFor(el)) return ev::null();
        std::string type = hostDomString(argAt(a, 0));
        // The legacy name of a WebGL 1 context, which browsers still answer.
        if (type == "experimental-webgl") type = "webgl";
        // The options are read whether or not they come to anything. Their
        // getters are script, which may give this very canvas a context: its
        // mode is looked at after them.
        Canvas2DSettings settings;
        webgl::ContextAttributes attributes;
        if (type == "2d") {
            settings = readCanvas2DSettings(argAt(a, 1));
        } else if (type == "bitmaprenderer") {
            if (ev::isObject(argAt(a, 1))) getOrThrow(argAt(a, 1), "alpha");
        } else if (type == "webgl" || type == "webgl2") {
            if (!contextAttributesOf(argAt(a, 1), attributes))
                return ev::throwTypeError("getContext: powerPreference is not a WebGLPowerPreference");
        } else if (type != "kernel" && type != "webgpu" && type != "scene") {
            return ev::null();
        }
        CanvasState* cs = canvasStateFor(el);
        if (!cs || !cs->el) return ev::null();
        if (cs->contextType == "offscreen")
            return ev::throwValue(hostMakeDomError("InvalidStateError", "getContext: the canvas's control was transferred to an OffscreenCanvas"));
        if (!cs->contextType.empty() && cs->contextType != type) return ev::null();
        ev::Persistent canvasRoot(ev::isObject(thisRoot.get()) ? thisRoot.get() : ev::undefined());
        if (!ev::isObject(canvasRoot.get())) canvasRoot.set(hostElementValue(cs->el));
        if (type == "2d") {
            Value existing = ev::getProperty(canvasRoot.get(), "__bro_ctx2d__");
            if (ev::isObject(existing)) return existing;
            if (auto* eng = hostEngine()) {
                eng->createCanvasContext(cs->el);
            }
            ev::Persistent ctxRoot(makeCanvas2DContextValue(canvasRoot.get(), cs->el, nullptr, settings));
            ev::setProperty(canvasRoot.get(), "__bro_ctx2d__", ctxRoot.get());
            cs->contextType = type;
            return ctxRoot.get();
        }
        if (type == "bitmaprenderer") {
            Value existing = ev::getProperty(canvasRoot.get(), "__bro_ctxbmp__");
            if (ev::isObject(existing)) return existing;
            if (auto* eng = hostEngine()) {
                eng->createCanvasContext(cs->el);
            }
            ev::Persistent ctxRoot(makeBitmapRendererContextValue(canvasRoot, cs->el));
            ev::setProperty(canvasRoot.get(), "__bro_ctxbmp__", ctxRoot.get());
            cs->contextType = type;
            return ctxRoot.get();
        }
        if (type == "kernel") {
            auto* eng = hostEngine();
            if (!eng || !mayDrawWithGpu()) return ev::null();
            Value existing = ev::getProperty(canvasRoot.get(), "__bro_ctxkernel__");
            if (ev::isObject(existing)) return existing;
            if (!eng->gpuCanvases().createKernel(cs->el)) return ev::null();
            ev::Persistent ctxRoot(makeKernelCanvasContextValue(canvasRoot, cs->el));
            ev::setProperty(canvasRoot.get(), "__bro_ctxkernel__", ctxRoot.get());
            cs->contextType = type;
            return ctxRoot.get();
        }
        if (type == "webgpu") {
            auto* eng = hostEngine();
            if (!eng || !mayDrawWithGpu()) return ev::null();
            Value existing = ev::getProperty(canvasRoot.get(), "__bro_ctxwebgpu__");
            if (ev::isObject(existing)) return existing;
            const std::shared_ptr<webgpu::GPUCanvasContext> context = eng->gpuCanvases().createWebGPU(cs->el);
            if (!context) return ev::null();
            ev::Persistent ctxRoot(makeWebGPUCanvasContext(context, canvasRoot.get()));
            ev::setProperty(canvasRoot.get(), "__bro_ctxwebgpu__", ctxRoot.get());
            cs->contextType = type;
            return ctxRoot.get();
        }
        if (type == "scene") {
            auto* eng = hostEngine();
            if (!eng || !mayDrawWithGpu()) return ev::null();
            Value existing = ev::getProperty(canvasRoot.get(), "__bro_scene__");
            if (cs->el->sceneGraph() != nullptr && ev::isObject(existing)) return existing;
            scene::SceneGraph* sg = eng->createSceneContext(cs->el);
            if (!sg) return ev::null();
            ev::Persistent scnRoot(createSceneGraphValue(sg, cs->el));
            ev::setProperty(canvasRoot.get(), "__bro_scene__", scnRoot.get());
            cs->contextType = type;
            return scnRoot.get();
        }
        auto* eng = hostEngine();
        if (!eng || !mayDrawWithGpu()) return ev::null();
        Value existing = ev::getProperty(canvasRoot.get(), "__bro_gl__");
        if (cs->hasGl && ev::isObject(existing)) return existing;
        webgl::WebGL2RenderingContext* ctx = eng->gpuCanvases().createWebGL(cs->el, attributes, type == "webgl" ? 1 : 2);
        if (!ctx) return ev::null();
        cs->glCtx = ctx;
        ev::Persistent glRoot(createWebGLContextValue(ctx, canvasRoot.get()));
        ev::setProperty(canvasRoot.get(), "__bro_gl__", glRoot.get());
        cs->hasGl = true;
        cs->contextType = type;
        return glRoot.get();
    });

    b.def("transferControlToOffscreen", 0, [](Value self, std::span<const Value>) -> Value {
        CanvasState* cs = canvasStateFor(hostElementOf(self));
        auto* eng = hostEngine();
        if (!cs || !cs->el || !eng) return ev::throwTypeError("Illegal invocation");
        if (!cs->contextType.empty())
            return ev::throwValue(hostMakeDomError("InvalidStateError", "transferControlToOffscreen: the canvas has a context, or was transferred"));
        const int w = canvasWidthOf(cs), h = canvasHeightOf(cs);
        eng->createCanvasContext(cs->el);
        cs->contextType = "offscreen";
        return transferCanvasControl(cs->el, w, h);
    });

    b.def("toDataURL", 2, [](Value self, std::span<const Value> a) -> Value {
        dom::Element* el = hostElementOf(self);
        CanvasState* cs = canvasStateFor(el);
        if (!cs || !cs->el) return ev::fromUtf8("data:,");
        std::string type = "image/png";
        double quality = -1.0;
        if (!a.empty() && ev::isString(a[0])) {
            type = util::toLower(ev::toUtf8(a[0]));
        }
        if (a.size() > 1 && ev::isNumber(a[1])) {
            quality = ev::toDouble(a[1]);
        }
        std::vector<uint8_t> bytes;
        std::string outType;
        if (!encodeCanvas(cs, type, quality, bytes, outType)) return ev::fromUtf8("data:,");
        std::string url = "data:" + outType + ";base64," + util::base64Encode(bytes.data(), bytes.size());
        return ev::fromUtf8(url);
    });

    b.def("toBlob", 3, [](Value self, std::span<const Value> a) -> Value {
        dom::Element* el = hostElementOf(self);
        CanvasState* cs = canvasStateFor(el);
        if (!cs || !cs->el) return ev::undefined();
        if (a.empty() || !ev::isFunction(a[0])) {
            return ev::throwTypeError("toBlob requires a callback function");
        }
        // Everything from the encode to the promise allocates; the callback
        // and each value built on the way live in Persistents.
        ev::Persistent callback(a[0]);
        std::string type = "image/png";
        double quality = -1.0;
        if (a.size() > 1 && ev::isString(a[1])) {
            type = util::toLower(ev::toUtf8(a[1]));
        }
        if (a.size() > 2 && ev::isNumber(a[2])) {
            quality = ev::toDouble(a[2]);
        }
        ev::Persistent blobVal(ev::null());
        std::vector<uint8_t> bytes;
        std::string outType;
        if (encodeCanvas(cs, type, quality, bytes, outType)) {
            blobVal.set(makeBlobOf(bytes, outType));
        }
        ev::Persistent promise(ev::createPromise());
        ev::resolvePromise(promise.get(), blobVal.get());
        Value thenFn = ev::getProperty(promise.get(), "then");
        if (ev::isFunction(thenFn)) {
            const Value thenArgs[1] = { callback.get() };
            ev::call(thenFn, promise.get(), std::span<const Value>(thenArgs, 1));
        }
        return ev::undefined();
    });
}

bool encodeCanvasPixels(const std::vector<uint8_t>& rgba, int w, int h, const std::string& type, double quality,
                        std::vector<uint8_t>& bytes, std::string& outType) {
    return encodeCanvasBitmap(rgba, w, h, type, quality, bytes, outType);
}

Value makeBlobOf(const std::vector<uint8_t>& bytes, const std::string& type) {
    ev::Persistent blobCtor(ev::globalValue("Blob").value);
    if (!ev::isFunction(blobCtor.get())) return ev::null();
    ev::Persistent ab(ev::createArrayBuffer(std::span<const uint8_t>(bytes.data(), bytes.size())));
    ev::Persistent parts(ev::makeArray(0));
    parts.set(ev::setElement(parts.get(), 0, ab.get()));
    ObjectBuilder opts;
    opts.set("type", ev::fromUtf8(type));
    const Value args[2] = {parts.get(), opts.get()};
    const auto made = ev::construct(blobCtor.get(), std::span<const Value>(args, 2));
    return made.thrown ? ev::null() : made.value;
}

Value makeCanvasElementValue(dom::Element* el) {
    return makeCanvasValue(el);
}

// SceneGraph.attachTo's half on the canvas (native_scene_attach.cpp): the
// canvas enters 'scene' mode and getContext('scene') answers `scene` from now
// on. An empty string when that is allowed; else why not (the canvas already
// holds another kind of context). Both values must be current at the call.
std::string adoptSceneContext(dom::Element* el, Value canvasValue, Value scene) {
    CanvasState* cs = canvasStateFor(el);
    if (!cs || !cs->el) return "the element is not a canvas";
    if (!cs->contextType.empty() && cs->contextType != "scene") {
        return "the canvas already has a '" + cs->contextType + "' context";
    }
    cs->contextType = "scene";
    ev::setProperty(canvasValue, "__bro_scene__", scene);
    return "";
}

}  // namespace bro::bronze_host
