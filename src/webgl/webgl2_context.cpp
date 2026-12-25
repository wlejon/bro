#include "webgl/webgl2_context.h"
#include "webgl/vulkan/webgl_vk_context.h"
#include "webgl/vulkan/webgl_vk_caps.h"
#include "gfx/paint.h"
#include "render/vulkan_context.h"
#include "webgl/client/webgl_thread.h"

#include <atomic>
#include <utility>

namespace bro::webgl {

namespace {

// What a context can grant of what it was asked: everything but a
// multisampled or unpremultiplied drawing buffer, desynchronized
// presentation and XR.
ContextAttributes granted(ContextAttributes a) {
    a.antialias = false;
    a.premultipliedAlpha = true;
    a.desynchronized = false;
    a.xrCompatible = false;
    return a;
}

}  // namespace

WebGL2RenderingContext::WebGL2RenderingContext(int width, int height, render::VulkanContext& device,
                                               const ContextAttributes& requested,
                                               std::shared_ptr<WebGLThread> thread, int version, bool framed)
    : width_(width), height_(height), version_(version), device_(device), attributes_(granted(requested)),
      caps_(version == 1 ? vk::webgl1Caps(*vk::buildWebGLCaps(device)) : vk::buildWebGLCaps(device)),
      client_(thread ? std::move(thread) : std::make_shared<WebGLThread>(), device, caps_, attributes_) {
    client_.attach(width, height);
    // What a frame encoded is replayed and submitted by its end at the
    // latest (a canvas not composited included), so nothing the backend
    // holds outlives the frame it was for and a headless step sees it done.
    if (framed) frameEndHook_ = device_.frames().addFrameEndHook([this] { client_.settle(); });
}

WebGL2RenderingContext::~WebGL2RenderingContext() { letGo(); }

void WebGL2RenderingContext::letGo() {
    if (frameEndHook_ != 0) device_.frames().removeFrameEndHook(frameEndHook_);
    frameEndHook_ = 0;
    const std::vector<TeardownCallback> callbacks = std::move(teardownCallbacks_);
    teardownCallbacks_.clear();
    for (const auto& cb : callbacks)
        if (cb) cb(this);
}

void WebGL2RenderingContext::retire() {
    letGo();
    loseContext();
    restoreAllowed_ = false;
    pendingEvent_ = ContextEvent::None;
}

void WebGL2RenderingContext::resize(int width, int height) {
    if (width == width_ && height == height_) return;
    width_ = width;
    height_ = height;
    // The presenter's submissions so far may sample the old images.
    if (!lost_) client_.resize(width, height, device_.queue().lastSubmittedTicket());
}

render::LayerImage WebGL2RenderingContext::frameEnd(bool mayLag) {
    if (lost_ || !client_.hasBackend()) return {};
    return client_.endFrame(mayLag);
}

bool WebGL2RenderingContext::readCanvasPixels(std::vector<uint8_t>& out) {
    if (lost_) return false;
    if (!client_.hasBackend()) return false;
    return client_.sync([&out](vk::WebGLVkContext& gl) { return gl.readCanvasPixels(out); });
}

bool WebGL2RenderingContext::readCanvasStraight(std::vector<uint8_t>& out) {
    if (!readCanvasPixels(out)) return false;
    if (attributes_.premultipliedAlpha) gfx::unpremultiply(out.data(), out.data(), out.size() / 4);
    return true;
}

// WebGL 1.0 5.15.3 "lose the context": the backend and every object go now;
// the lost event is the engine's to fire, at the canvas, after this turn.
void WebGL2RenderingContext::loseContext() {
    if (lost_) {
        if (lostError_ == GL_NO_ERROR) lostError_ = GL_INVALID_OPERATION;
        return;
    }
    client_.detach();
    lost_ = true;
    lostError_ = 0x9242;  // CONTEXT_LOST_WEBGL
    restoreAllowed_ = true;
    pendingEvent_ = ContextEvent::Lost;
}

void WebGL2RenderingContext::restoreContext() {
    if (!lost_) {
        client_.syntheticError(GL_INVALID_OPERATION);
        return;
    }
    // Before the lost event has fired, or after it was not cancelled, there
    // is nothing to restore yet / at all.
    if (restoreAllowed_ && pendingEvent_ != ContextEvent::Lost) pendingEvent_ = ContextEvent::Restored;
    else if (lostError_ == GL_NO_ERROR) lostError_ = GL_INVALID_OPERATION;
}

GLuint WebGL2RenderingContext::newObjectId() {
    static std::atomic<GLuint> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

WebGL2RenderingContext::ContextEvent WebGL2RenderingContext::takeContextEvent() {
    const ContextEvent e = pendingEvent_;
    pendingEvent_ = ContextEvent::None;
    if (e == ContextEvent::Restored) {
        // WebGL 1.0 5.15.4 "restore the context": a fresh drawing buffer and
        // default state; names continue, so no lost object's names a new one.
        client_.attach(width_, height_);
        lost_ = false;
        lostError_ = GL_NO_ERROR;
        objectOwner_ = newObjectId();
    }
    return e;
}

GLenum WebGL2RenderingContext::takeLostError() {
    return std::exchange(lostError_, GL_NO_ERROR);
}

} // namespace bro::webgl
