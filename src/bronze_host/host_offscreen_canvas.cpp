// OffscreenCanvas: a canvas with no element, on the page or in a Worker.
//
// Its 2D context is the page canvas's own (host_canvas2d.cpp) over a
// CanvasScene it holds itself. On the page that draws with the engine's
// renderer; in a worker there is none, and it draws in memory, on that thread.
//
// canvas.transferControlToOffscreen() gives one that draws a canvas of the
// page. The two share an OffscreenLink: at the end of each of its thread's
// turns the OffscreenCanvas leaves its picture there, and the page's canvas
// takes the newest at its next frame. A picture is immutable, so neither side
// waits for the other's drawing.

#include "bronze_host/host_offscreen_canvas.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_canvas_path2d.h"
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

canvas::CanvasScene* sceneOf(HostOffscreenCanvas* oc) {
    if (!oc || oc->detached) return nullptr;
    if (!oc->scene) {
        oc->scene = onHostImageMainThread() && hostEngine() ? hostEngine()->makeOffscreenScene()
                                                            : std::make_shared<canvas::CanvasScene>(nullptr);
        oc->scene->setIntrinsicSize(oc->width, oc->height);
    }
    return oc->scene.get();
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
        const std::string type = hostDomString(argAt(a, 0));
        // (Read before anything is decided: its getters are script.)
        const Canvas2DSettings settings = type == "2d" ? readCanvas2DSettings(argAt(a, 1)) : Canvas2DSettings{};
        if (oc->detached) return stateError("OffscreenCanvas.getContext: it was transferred to another thread");
        if (type == "webgpu")
            LOG_WARN("OffscreenCanvas.getContext('webgpu') is null: WebGPU draws to a <canvas> of the page, or to textures");
        if (type != "2d") return ev::null();
        ev::Persistent canvas(root.get());
        const Value existing = ev::getProperty(canvas.get(), "__bro_ctx2d__");
        if (ev::isObject(existing)) return existing;
        sceneOf(oc);
        ev::Persistent ctx(makeCanvas2DContextValue(canvas.get(), nullptr, oc->scene, settings));
        ev::setProperty(canvas.get(), "__bro_ctx2d__", ctx.get());
        return ctx.get();
    });
    b.def("transferToImageBitmap", 0, [](Value self, std::span<const Value>) -> Value {
        auto* oc = offscreenCanvasOf(self);
        if (!oc) return ev::throwTypeError("Illegal invocation");
        if (oc->detached || !oc->scene) return stateError("OffscreenCanvas.transferToImageBitmap: it has no context");
        std::vector<uint8_t> px;
        if (!pixelsOf(oc, px)) return stateError("OffscreenCanvas.transferToImageBitmap: it has no pixels");
        // What it held is the bitmap's; the state of its context stays.
        canvas::CanvasScene& s = *oc->scene;
        s.save();
        s.resetTransform();
        s.clearRect(0.0f, 0.0f, static_cast<float>(oc->width), static_cast<float>(oc->height));
        s.restore();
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
        if (!oc || oc->detached || !pixelsOf(oc, px) || !encodeCanvasPixels(px, oc->width, oc->height, type, quality, bytes, made)) {
            ev::Persistent err(hostMakeDomError(oc && !oc->detached ? "IndexSizeError" : "InvalidStateError",
                                                "OffscreenCanvas.convertToBlob: it has no pixels"));
            ev::rejectPromise(promise.get(), err.get());
            return promise.get();
        }
        ev::Persistent blob(makeBlobOf(bytes, made));
        ev::resolvePromise(promise.get(), blob.get());
        return promise.get();
    });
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
HostOffscreenCanvas::~HostOffscreenCanvas() { std::erase(mine(), this); }

void HostOffscreenCanvas::resize(int w, int h) {
    width = w;
    height = h;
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
    if (!onHostImageMainThread()) {
        installPath2DClass();
        installWorkerFrames();
    }
}

void installOffscreenCanvasHooks(engine::Engine& engine) {
    shown().clear();
    engine.addShutdownHook([] {
        shown().clear();
        for (HostOffscreenCanvas* oc : mine()) if (oc->scene) oc->scene->cleanup();
    });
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
    if (oc->scene) return "OffscreenCanvas has a context: transfer it before getContext()";
    out = {std::move(oc->link), oc->width, oc->height};
    oc->link.reset();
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
    bool any = false;
    for (HostOffscreenCanvas* oc : mine()) {
        if (!oc->link || !oc->scene || !oc->scene->isDirty() || oc->width <= 0 || oc->height <= 0) continue;
        gfx::ImageRef img = oc->scene->snapshotImage();
        oc->scene->clearDirty();
        if (!img) continue;
        std::lock_guard lock(oc->link->mutex);
        oc->link->latest = std::move(img);
        oc->link->width = oc->width;
        oc->link->height = oc->height;
        oc->link->fresh = any = true;
    }
    if (any) util::wakeMainLoop();
}

void showOffscreenCanvases() {
    if (shown().empty()) return;
    commitOffscreenCanvases();   // the ones drawn on the page's own thread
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
