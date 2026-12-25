#include "bronze_host/host_offscreen_webgl.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/webgl_internal.h"
#include "embed/embed_events.h"
#include "engine/engine.h"
#include "util/log.h"
#include "webgl/client/webgl_thread.h"
#include "webgl/webgl2_context.h"

#include <span>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

thread_local bool t_allowed = false;

// This thread's, kept by its contexts.
std::shared_ptr<webgl::WebGLThread> webglThread() {
    static thread_local std::weak_ptr<webgl::WebGLThread> current;
    std::shared_ptr<webgl::WebGLThread> thread = current.lock();
    if (!thread) current = thread = std::make_shared<webgl::WebGLThread>();
    return thread;
}

// Contexts whose canvas is gone while an extension object of theirs, which
// names them, may not be.
std::vector<std::unique_ptr<OffscreenWebGL>>& retired() {
    static thread_local std::vector<std::unique_ptr<OffscreenWebGL>> all;
    return all;
}

Value weakRefTo(Value v) {
    const ev::Persistent target(v);
    const ev::GlobalValue ctor = ev::globalValue("WeakRef");
    if (!ctor.found) return ev::undefined();
    const Value arg = target.get();
    const ev::CallResult r = ev::construct(ctor.value, std::span<const Value>(&arg, 1));
    return r.thrown ? ev::undefined() : r.value;
}

Value derefOf(const ev::Persistent& ref) {
    if (!ev::isObject(ref.get())) return ev::undefined();
    const ev::Persistent deref(ev::getProperty(ref.get(), "deref"));
    const ev::CallResult r = ev::call(deref.get(), ref.get(), {});
    return r.thrown ? ev::undefined() : r.value;
}

gfx::ImageRef pictureOf(const std::vector<uint8_t>& px, const webgl::WebGL2RenderingContext& c) {
    return gfx::Image::copy(px.data(), c.canvasWidth(), c.canvasHeight(), static_cast<size_t>(c.canvasWidth()) * 4,
                            c.attributes().premultipliedAlpha);
}

size_t bytesOf(const webgl::WebGL2RenderingContext& c) {
    return static_cast<size_t>(c.canvasWidth()) * c.canvasHeight() * 4;
}

}  // namespace

OffscreenWebGL::OffscreenWebGL() = default;
OffscreenWebGL::~OffscreenWebGL() = default;

void allowOffscreenWebGL(bool allowed) { t_allowed = allowed; }

Value makeOffscreenWebGL(HostOffscreenCanvas& oc, Value canvasValue, const webgl::ContextAttributes& attributes,
                         int version) {
    const bool page = onHostImageMainThread();
    engine::Engine* eng = hostEngine();
    render::VulkanContext* vk = eng ? eng->vulkanContext() : nullptr;
    if (!vk || !(page ? mayDrawWithGpu() : t_allowed)) return ev::null();
    if (oc.width <= 0 || oc.height <= 0) return ev::null();
    const ev::Persistent canvas(canvasValue);
    auto gl = std::make_unique<OffscreenWebGL>();
    // (The device's frames are the page's thread's: a worker's context is
    // settled at the end of each of its turns instead.)
    gl->context = std::make_unique<webgl::WebGL2RenderingContext>(oc.width, oc.height, *vk, attributes, webglThread(),
                                                                  version, /*framed=*/page);
    gl->canvas.set(weakRefTo(canvas.get()));
    oc.gl = std::move(gl);
    return createWebGLContextValue(oc.gl->context.get(), canvas.get());
}

gfx::ImageRef offscreenWebGLPicture(HostOffscreenCanvas& oc) {
    OffscreenWebGL& gl = *oc.gl;
    webgl::WebGL2RenderingContext& c = *gl.context;
    if (gl.picture && !c.isContextLost() && gl.readAt == c.written()) return gl.picture;
    std::vector<uint8_t> px;
    webgl::WebGLClient* const cl = c.client();
    // (One whose picture was taken is blank, though it is only cleared once
    // something draws on it again.)
    const bool read = cl && cl->sync([&px](webgl::vk::WebGLVkContext& backend) {
        return !backend.canvasClearDue() && backend.readCanvasPixels(px);
    });
    if (!read || px.size() < bytesOf(c)) px.assign(bytesOf(c), 0);
    gl.picture = pictureOf(px, c);
    gl.readAt = c.written();
    return gl.picture;
}

gfx::ImageRef drawnOffscreenWebGL(HostOffscreenCanvas& oc) {
    webgl::WebGL2RenderingContext& c = *oc.gl->context;
    if (!c.frameWaiting()) return nullptr;
    std::vector<uint8_t> px;
    const bool drawn = c.client()->sync([&px](webgl::vk::WebGLVkContext& gl) {
        return gl.canvasDrawn() && gl.readCanvasPixels(px);
    });
    return drawn && px.size() >= bytesOf(c) ? pictureOf(px, c) : nullptr;
}

void endOffscreenWebGLFrame(HostOffscreenCanvas& oc) {
    oc.gl->picture = nullptr;
    oc.gl->context->frameEnd(/*mayLag=*/false);
}

void settleOffscreenWebGL(HostOffscreenCanvas& oc) {
    if (webgl::WebGLClient* cl = oc.gl->context->client()) cl->settle();
}

void tellOffscreenWebGLEvents(HostOffscreenCanvas& oc) {
    webgl::WebGL2RenderingContext& c = *oc.gl->context;
    using Kind = webgl::WebGL2RenderingContext::ContextEvent;
    const Kind kind = c.takeContextEvent();
    if (kind == Kind::None) return;
    oc.gl->picture = nullptr;
    const bool lost = kind == Kind::Lost;
    // Held for the dispatch, and the canvas and its context with it.
    const ev::Persistent self(derefOf(oc.gl->canvas));
    if (!ev::isObject(self.get())) return;
    const ev::Persistent event(ev::makeEvent(ev::undefined(), lost ? "webglcontextlost" : "webglcontextrestored",
                                             ev::EventFlag::Trusted | (lost ? ev::EventFlag::Cancelable : 0u)));
    const bool cancelled = oc.events.dispatch(self.get(), event.get(), lost ? "webglcontextlost" : "webglcontextrestored",
                                              ev::undefined(), /*scopeError=*/false, reportOffscreenThrow);
    // Only a cancelled lost event lets the script restore the context.
    if (lost && !cancelled) c.forbidRestore();
}

void retireOffscreenWebGL(std::unique_ptr<OffscreenWebGL> gl) {
    if (!gl) return;
    const bool named = webglGaveExtensions(gl->context.get());
    gl->context->retire();
    gl->picture = nullptr;
    if (named) retired().push_back(std::move(gl));
}

void releaseRetiredOffscreenWebGL() { retired().clear(); }

}  // namespace bro::bronze_host
