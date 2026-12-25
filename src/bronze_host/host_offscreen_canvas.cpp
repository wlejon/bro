// OffscreenCanvas: a canvas with no element, on the page or in a Worker.
//
// Its 2D context is the page canvas's own (host_canvas2d.cpp) over a
// CanvasScene it holds itself. On the page that draws with the engine's
// renderer; in a worker there is none, and it draws in memory, on that thread.
// Its WebGL contexts are host_offscreen_webgl.h's, on the GPU on both; its
// WebGPU one is a canvas's own (webgpu_canvas.cpp), on the page alone.
//
// canvas.transferControlToOffscreen() gives one that draws a canvas of the
// page. The two share an OffscreenLink: at the end of each of its thread's
// turns the OffscreenCanvas leaves its picture there, and the page's canvas
// takes the newest at its next frame. A picture is immutable, so neither side
// waits for the other's drawing.

#include "bronze_host/host_offscreen_canvas.h"

#include "bronze_host/host_offscreen_webgl.h"
#include "bronze_host/webgl_internal.h"
#include "bronze_host/webgpu_bindings.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_canvas_path2d.h"
#include "bronze_host/host_canvas_wide.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "engine/engine.h"
#include "gfx/paint.h"
#include "render/image_store.h"
#include "webgpu/gpu/canvas_context.h"
#include "util/log.h"
#include "util/main_loop_wake.h"
#include "util/string_utils.h"

#include <api/api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

namespace bro::bronze_host {

struct OffscreenLink {
    std::mutex mutex;
    gfx::ImageRef latest;   // null once the page has taken it
    int width = 0, height = 0;
    bool fresh = false;
};

namespace {

HostClass g_offscreenCanvasClass;

// This thread's.
std::vector<HostOffscreenCanvas*>& mine() {
    static thread_local std::vector<HostOffscreenCanvas*> all;
    return all;
}

// The canvases of the page that are drawn from elsewhere. The page's thread's.
struct Shown {
    dom::ElementHandle el;
    std::shared_ptr<OffscreenLink> link;
};
std::vector<Shown>& shown() {
    static std::vector<Shown> all;
    return all;
}

// What a WebGPU one shows, read back from the GPU; transparent while it is blank.
gfx::ImageRef webgpuPicture(webgpu::GPUCanvasContext& gpu) {
    const size_t row = size_t{gpu.width()} * 4;
    std::vector<uint8_t> px;
    if (!gpu.readPixels(px)) px.assign(row * gpu.height(), 0);
    return gfx::Image::copy(px.data(), static_cast<int>(gpu.width()), static_cast<int>(gpu.height()), row,
                            /*premultiplied=*/true);
}

canvas::CanvasScene* sceneOf(HostOffscreenCanvas* oc) {
    if (!oc || oc->detached) return nullptr;
    if (!oc->scene) {
        oc->scene = onHostImageMainThread() && hostEngine() ? hostEngine()->makeOffscreenScene()
                                                            : std::make_shared<canvas::CanvasScene>(nullptr);
        oc->scene->setIntrinsicSize(oc->width, oc->height);
    }
    if ((oc->gl || oc->gpu) && oc->width > 0 && oc->height > 0) {
        oc->scene->reset();
        oc->scene->putImage(oc->gl ? offscreenWebGLPicture(*oc) : webgpuPicture(*oc->gpu), nullptr);
    }
    return oc->scene.get();
}

// getContext('webgpu'). The WebGPU core runs on the page's thread alone.
Value webgpuContextOf(HostOffscreenCanvas* oc, const ev::Persistent& canvas) {
    if (oc->has2d || oc->gl) return ev::null();
    if (oc->gpu) return ev::getProperty(canvas.get(), "__bro_gpu__");
    if (!onHostImageMainThread()) {
        LOG_WARN("OffscreenCanvas.getContext('webgpu') is null: a worker has no WebGPU");
        return ev::null();
    }
    engine::Engine* eng = hostEngine();
    render::VulkanContext* vk = eng ? eng->vulkanContext() : nullptr;
    if (!vk || !mayDrawWithGpu()) return ev::null();
    oc->gpu = std::make_shared<webgpu::GPUCanvasContext>(*vk, static_cast<uint32_t>(oc->width),
                                                         static_cast<uint32_t>(oc->height));
    const ev::Persistent ctx(makeWebGPUCanvasContext(oc->gpu, canvas.get()));
    ev::setProperty(canvas.get(), "__bro_gpu__", ctx.get());
    return ctx.get();
}

// getContext('webgl' or 'webgl2'), its attributes read.
Value webglContextOf(HostOffscreenCanvas* oc, const ev::Persistent& canvas, int version,
                     const webgl::ContextAttributes& attributes) {
    if (oc->has2d || oc->gpu) return ev::null();
    if (oc->gl) return oc->gl->context->version() == version ? ev::getProperty(canvas.get(), "__bro_gl__") : ev::null();
    const ev::Persistent ctx(makeOffscreenWebGL(*oc, canvas.get(), attributes, version));
    if (ev::isObject(ctx.get())) ev::setProperty(canvas.get(), "__bro_gl__", ctx.get());
    return ctx.get();
}

int sizeArg(Value v) {
    const double d = ev::toDouble(v);
    return std::isfinite(d) ? static_cast<int>(std::clamp(d, 0.0, 32767.0)) : 0;
}

Value stateError(const std::string& what) {
    return ev::throwValue(hostMakeDomError("InvalidStateError", what));
}

// Its pixels, straight alpha. False for one of no size.
bool pixelsOf(HostOffscreenCanvas* oc, std::vector<uint8_t>& out) {
    if (oc->width <= 0 || oc->height <= 0) return false;
    const uint8_t* px = sceneOf(oc)->snapshotPixels(oc->width, oc->height);
    if (!px) return false;
    out.assign(px, px + static_cast<size_t>(oc->width) * oc->height * 4);
    return true;
}

void decorate(ObjectBuilder& b) {
    b.accessor("width",
        [](Value self, std::span<const Value>) -> Value {
            const auto* oc = offscreenCanvasOf(self);
            return ev::fromDouble(oc ? oc->width : 0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* oc = offscreenCanvasOf(self)) oc->resize(sizeArg(argAt(a, 0)), oc->height);
            return ev::undefined();
        });
    b.accessor("height",
        [](Value self, std::span<const Value>) -> Value {
            const auto* oc = offscreenCanvasOf(self);
            return ev::fromDouble(oc ? oc->height : 0);
        },
        [](Value self, std::span<const Value> a) -> Value {
            if (auto* oc = offscreenCanvasOf(self)) oc->resize(oc->width, sizeArg(argAt(a, 0)));
            return ev::undefined();
        });
    b.def("getContext", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* oc = offscreenCanvasOf(self);
        if (!oc) return ev::throwTypeError("Illegal invocation");
        const Rooted root(self);
        std::string type = hostDomString(argAt(a, 0));
        if (type == "experimental-webgl") type = "webgl";
        const bool isWebGL = type == "webgl" || type == "webgl2";
        // (Read before anything is decided: its getters are script.)
        const Canvas2DSettings settings = type == "2d" ? readCanvas2DSettings(argAt(a, 1)) : Canvas2DSettings{};
        webgl::ContextAttributes attributes;
        if (isWebGL && !contextAttributesOf(argAt(a, 1), attributes))
            return ev::throwTypeError("OffscreenCanvas.getContext: powerPreference is not a WebGLPowerPreference");
        if (oc->detached) return stateError("OffscreenCanvas.getContext: it was transferred to another thread");
        ev::Persistent canvas(root.get());
        if (type == "webgpu") return webgpuContextOf(oc, canvas);
        if (isWebGL) return webglContextOf(oc, canvas, type == "webgl" ? 1 : 2, attributes);
        if (type != "2d" || oc->gl || oc->gpu) return ev::null();
        const Value existing = ev::getProperty(canvas.get(), "__bro_ctx2d__");
        if (ev::isObject(existing)) return existing;
        sceneOf(oc);
        ev::Persistent ctx(makeCanvas2DContextValue(canvas.get(), nullptr, oc->scene, settings));
        ev::setProperty(canvas.get(), "__bro_ctx2d__", ctx.get());
        oc->has2d = true;
        return ctx.get();
    });
    b.def("transferToImageBitmap", 0, [](Value self, std::span<const Value>) -> Value {
        auto* oc = offscreenCanvasOf(self);
        if (!oc) return ev::throwTypeError("Illegal invocation");
        if (oc->detached || !(oc->has2d || oc->gl || oc->gpu)) return stateError("OffscreenCanvas.transferToImageBitmap: it has no context");
        std::vector<uint8_t> px;
        if (!pixelsOf(oc, px)) return stateError("OffscreenCanvas.transferToImageBitmap: it has no pixels");
        if (oc->gl) {
            endOffscreenWebGLFrame(*oc);
            return wrapHostImageBitmap(px.data(), oc->width, oc->height);
        }
        if (oc->gpu) {
            // Blank, and its texture expired.
            oc->gpu->resize(oc->gpu->width(), oc->gpu->height());
            return wrapHostImageBitmap(px.data(), oc->width, oc->height);
        }
        // What it held is the bitmap's; the state of its context stays.
        canvas::CanvasScene& s = *oc->scene;
        const gfx::ImageRef deep = deepSnapshot(&s);
        s.save();
        s.resetTransform();
        s.clearRect(0.0f, 0.0f, static_cast<float>(oc->width), static_cast<float>(oc->height));
        s.restore();
        if (deep) {
            auto all = std::make_shared<render::DecodedImage>();
            all->id = gfx::Image::newId();
            all->width = oc->width;
            all->height = oc->height;
            all->rgba = std::move(px);
            all->deep = std::make_shared<render::DeepPicture>(deep);
            return wrapHostImageBitmap(std::move(all));
        }
        return wrapHostImageBitmap(px.data(), oc->width, oc->height);
    });
    b.def("convertToBlob", 0, [](Value self, std::span<const Value> a) -> Value {
        ev::Persistent promise(ev::createPromise());
        auto* oc = offscreenCanvasOf(self);
        std::string type = "image/png";
        double quality = -1.0;
        if (!a.empty() && ev::isObject(a[0])) {
            const Value t = ev::getProperty(a[0], "type");
            if (ev::isString(t)) type = util::toLower(ev::toUtf8(t));
            const Value q = ev::getProperty(a[0], "quality");
            if (ev::isNumber(q)) quality = ev::toDouble(q);
        }
        std::vector<uint8_t> px, bytes;
        std::string made;
        const auto encoded = [&] {
            if (oc->has2d && oc->width > 0 && oc->height > 0 && wantsCanvasPng(oc->scene.get(), type)) {
                made = "image/png";
                return encodeCanvasPng(*oc->scene, bytes);
            }
            return pixelsOf(oc, px) && encodeCanvasPixels(px, oc->width, oc->height, type, quality, bytes, made);
        };
        if (!oc || oc->detached || !encoded()) {
            ev::Persistent err(hostMakeDomError(oc && !oc->detached ? "IndexSizeError" : "InvalidStateError",
                                                "OffscreenCanvas.convertToBlob: it has no pixels"));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        ev::Persistent blob(makeBlobOf(bytes, made));
        ev::resolvePromise(promise.get(), blob.get());
        return promise.get();
    });
    b.def("addEventListener", 2, [](Value self, std::span<const Value> a) -> Value {
        if (auto* oc = offscreenCanvasOf(self)) oc->events.add(a);
        return ev::undefined();
    });
    b.def("removeEventListener", 2, [](Value self, std::span<const Value> a) -> Value {
        if (auto* oc = offscreenCanvasOf(self)) oc->events.remove(a);
        return ev::undefined();
    });
    b.def("dispatchEvent", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* oc = offscreenCanvasOf(self);
        if (!oc) return ev::throwTypeError("Illegal invocation");
        return oc->events.dispatchEvent(self, a, /*scope=*/false,
                                        [](const std::string&) -> Value { return ev::undefined(); }, reportOffscreenThrow);
    });
}

// The canvases of this thread with a WebGL context, for a pass that runs
// script or lets them go.
template <class F>
void eachWebGL(F&& visit) {
    const std::vector<HostOffscreenCanvas*> all = mine();
    for (HostOffscreenCanvas* oc : all)
        if (std::find(mine().begin(), mine().end(), oc) != mine().end() && oc->gl) visit(*oc);
}

// Leaves `img` for the canvas of the page that `oc` draws.
void leave(HostOffscreenCanvas& oc, gfx::ImageRef img) {
    std::lock_guard lock(oc.link->mutex);
    oc.link->latest = std::move(img);
    oc.link->width = oc.width;
    oc.link->height = oc.height;
    oc.link->fresh = true;
}

// A worker's requestAnimationFrame: sixty a second by its own clock.
void installWorkerFrames() {
    ev::setGlobalFunction("requestAnimationFrame", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isFunction(a[0])) return ev::throwTypeError("requestAnimationFrame: first argument must be a function");
        auto callback = std::make_shared<ev::Persistent>(a[0]);
        ev::Persistent run(ev::makeFunction([callback](Value, std::span<const Value>) -> Value {
            ev::Persistent clock(ev::globalValue("performance").value);
            const Value now = ev::isObject(clock.get()) ? ev::getProperty(clock.get(), "now") : ev::undefined();
            Value at = ev::isFunction(now) ? ev::call(now, clock.get(), {}).value : ev::fromDouble(0.0);
            const ev::CallResult r = ev::call(callback->get(), ev::undefined(), std::span<const Value>(&at, 1));
            return r.thrown ? ev::throwValue(r.value) : ev::undefined();
        }, 0));
        constexpr double kFrameMs = 1000.0 / 60.0;
        const double t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const Value args[2] = {run.get(), ev::fromDouble(std::max(1.0, kFrameMs - std::fmod(t, kFrameMs)))};
        const Value later = ev::globalValue("setTimeout").value;
        return ev::isFunction(later) ? ev::call(later, ev::undefined(), args).value : ev::fromDouble(0.0);
    });
    ev::setGlobalFunction("cancelAnimationFrame", 1, [](Value, std::span<const Value> a) -> Value {
        const Value clear = ev::globalValue("clearTimeout").value;
        if (ev::isFunction(clear) && !a.empty()) ev::call(clear, ev::undefined(), a.first(1));
        return ev::undefined();
    });
}

}  // namespace

HostOffscreenCanvas::HostOffscreenCanvas() { mine().push_back(this); }
HostOffscreenCanvas::~HostOffscreenCanvas() {
    std::erase(mine(), this);
    retireOffscreenWebGL(std::move(gl));
}

void HostOffscreenCanvas::resize(int w, int h) {
    width = w;
    height = h;
    // (A drawing buffer keeps its size on a zero, as a <canvas>'s does.)
    if (gl) {
        webgl::WebGL2RenderingContext& c = *gl->context;
        c.resize(w > 0 ? w : c.canvasWidth(), h > 0 ? h : c.canvasHeight());
    }
    if (gpu) gpu->resize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    if (!scene) return;
    scene->setIntrinsicSize(w, h);
    scene->reset();
}

HostOffscreenCanvas* offscreenCanvasOf(Value v) {
    return static_cast<HostOffscreenCanvas*>(g_offscreenCanvasClass.unwrap(v));
}

canvas::CanvasScene* offscreenSceneOf(Value v) {
    HostOffscreenCanvas* oc = offscreenCanvasOf(v);
    return oc && oc->width > 0 && oc->height > 0 ? sceneOf(oc) : nullptr;
}

void installOffscreenCanvasGlobals() {
    if (!firstInRealm(&g_offscreenCanvasClass)) return;
    g_offscreenCanvasClass.install("OffscreenCanvas", 2, [](Value, std::span<const Value> a) -> Value {
        if (a.size() < 2) return ev::throwTypeError("OffscreenCanvas: a width and a height are needed");
        const int w = sizeArg(a[0]), h = sizeArg(a[1]);
        auto* oc = new HostOffscreenCanvas();
        oc->width = w;
        oc->height = h;
        return g_offscreenCanvasClass.make(oc, [](void* p) { delete static_cast<HostOffscreenCanvas*>(p); }, ev::Finalize::Deferred);
    }, decorate);
    // An EventTarget, with its own listener methods over that one's.
    const ev::GlobalValue target = ev::globalValue("EventTarget");
    if (target.found && ev::isFunction(target.value)) {
        const ev::Persistent base(target.value);
        ev::setPrototype(g_offscreenCanvasClass.prototype(), ev::getProperty(base.get(), "prototype"));
        ev::setPrototype(g_offscreenCanvasClass.constructor(), base.get());
    }
    if (!onHostImageMainThread()) {
        installPath2DClass();
        installWorkerFrames();
    }
}

void installOffscreenCanvasHooks(engine::Engine& engine) {
    shown().clear();
    engine.addShutdownHook([] {
        shown().clear();
        releaseOffscreenCanvases();
        for (HostOffscreenCanvas* oc : mine()) if (oc->scene) oc->scene->cleanup();
    });
}

void releaseOffscreenCanvases() {
    eachWebGL([](HostOffscreenCanvas& oc) { retireOffscreenWebGL(std::move(oc.gl)); });
    releaseRetiredOffscreenWebGL();
    for (HostOffscreenCanvas* oc : mine()) oc->gpu.reset();
}

void reportOffscreenThrow(Value thrown) {
    const ev::Persistent error(thrown);
    const ev::Persistent report(ev::globalValue("reportError").value);
    const Value arg = error.get();
    if (ev::isFunction(report.get())) ev::call(report.get(), ev::undefined(), std::span<const Value>(&arg, 1));
}

Value wrapOffscreenCanvas(const OffscreenTransfer& t) {
    installOffscreenCanvasGlobals();
    auto* oc = new HostOffscreenCanvas();
    oc->width = t.width;
    oc->height = t.height;
    oc->link = t.link;
    return g_offscreenCanvasClass.make(oc, [](void* p) { delete static_cast<HostOffscreenCanvas*>(p); }, ev::Finalize::Deferred);
}

std::string takeOffscreenCanvas(Value v, OffscreenTransfer& out) {
    HostOffscreenCanvas* oc = offscreenCanvasOf(v);
    if (!oc || oc->detached) return "OffscreenCanvas was already transferred";
    if (oc->has2d || oc->gl || oc->gpu) return "OffscreenCanvas has a context: transfer it before getContext()";
    out = {std::move(oc->link), oc->width, oc->height};
    oc->link.reset();
    oc->scene.reset();
    oc->detached = true;
    oc->width = oc->height = 0;
    return {};
}

Value transferCanvasControl(dom::Element* el, int width, int height) {
    OffscreenTransfer t{std::make_shared<OffscreenLink>(), width, height};
    shown().push_back({dom::ElementHandle(el->document(), el), t.link});
    return wrapOffscreenCanvas(t);
}

void commitOffscreenCanvases() {
    if (mine().empty()) return;
    bool any = false;
    for (HostOffscreenCanvas* oc : mine()) {
        if (!oc->has2d || !oc->link || !oc->scene->isDirty() || oc->width <= 0 || oc->height <= 0) continue;
        gfx::ImageRef img = oc->scene->snapshotImage();
        oc->scene->clearDirty();
        if (!img) continue;
        leave(*oc, std::move(img));
        any = true;
    }
    for (HostOffscreenCanvas* oc : mine()) {
        if (!oc->gpu || !oc->link || !oc->gpu->frameOpen() || oc->width <= 0 || oc->height <= 0) continue;
        oc->gpu->frameEnd();
        leave(*oc, webgpuPicture(*oc->gpu));
        any = true;
    }
    const bool worker = !onHostImageMainThread();
    if (worker) webgl::webglEventLoopTurn();   // (the page's is the engine's)
    eachWebGL([&](HostOffscreenCanvas& oc) {
        if (oc.link && oc.width > 0 && oc.height > 0) {
            if (gfx::ImageRef img = drawnOffscreenWebGL(oc)) {
                leave(oc, std::move(img));
                any = true;
                endOffscreenWebGLFrame(oc);
            }
        }
        if (worker) settleOffscreenWebGL(oc);
        tellOffscreenWebGLEvents(oc);
    });
    if (any) util::wakeMainLoop();
}

void showOffscreenCanvases() {
    commitOffscreenCanvases();   // the ones drawn on the page's own thread
    if (shown().empty()) return;
    std::erase_if(shown(), [](const Shown& s) { return !s.el.get(); });
    for (const Shown& s : shown()) {
        gfx::ImageRef img;
        int w = 0, h = 0;
        {
            std::lock_guard lock(s.link->mutex);
            if (!s.link->fresh) continue;
            s.link->fresh = false;
            img = std::move(s.link->latest);
            s.link->latest = nullptr;
            w = s.link->width;
            h = s.link->height;
        }
        dom::Element* el = s.el.get();
        auto* scene = static_cast<canvas::CanvasScene*>(el->canvasScene());
        if (!scene || !img) continue;
        const std::string ws = std::to_string(w), hs = std::to_string(h);
        if (el->getAttribute("width") != ws) el->setAttribute("width", ws);
        if (el->getAttribute("height") != hs) el->setAttribute("height", hs);
        scene->setIntrinsicSize(w, h);
        scene->reset();
        scene->putImage(std::move(img), nullptr);
    }
}

}  // namespace bro::bronze_host
