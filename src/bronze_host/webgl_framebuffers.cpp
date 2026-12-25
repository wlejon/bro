// Framebuffers and renderbuffers for the render-target surface
// three.js drives: create/bind/attach/status, renderbuffer storage (plain and
// multisampled), the resolve blit, MRT draw-buffer selection, and readPixels
// into a caller-supplied typed array.
//
// Every call is encoded by the context's client but checkFramebufferStatus,
// the is* predicates and readPixels into a typed array: readPixels is the one
// place the backend WRITES into the bronze heap, inside a sync() round trip
// with the destination pointer from embed::typedArrayInfo taken just before
// it and no bronze allocation in between — the same one-statement lifetime
// every upload pointer in this layer has, in the other direction.

#include "bronze_host/webgl_internal.h"

namespace bro::bronze_host {

void WebGLContextCell::bindFramebuffer(double target, Value fb) noexcept {
    const uint32_t t = webglU32(target);
    if (webgl1Refuses(context, WebGL1Enum::FramebufferTarget, t)) return;
    if (auto* cl = client(context))
        cl->bindFramebuffer(t, webgl::WebGLFramebuffer{idOf(fb, WebGLCell::Framebuffer)});
}

void WebGLContextCell::framebufferTexture2D(double target, double attachment, double textarget,
                                            Value tex, double level) noexcept {
    if (webgl1Refuses(context, WebGL1Enum::FramebufferTarget, webglU32(target)) ||
        webgl1Refuses(context, WebGL1Enum::Attachment, webglU32(attachment)))
        return;
    if (auto* cl = client(context))
        cl->framebufferTexture2D(webglU32(target), webglU32(attachment), webglU32(textarget),
                                 webgl::WebGLTexture{idOf(tex, WebGLCell::Texture)}, webglI32(level));
}

void WebGLContextCell::framebufferTextureLayer(double target, double attachment, Value tex,
                                               double level, double layer) noexcept {
    if (auto* cl = client(context))
        cl->framebufferTextureLayer(webglU32(target), webglU32(attachment),
                                    webgl::WebGLTexture{idOf(tex, WebGLCell::Texture)},
                                    webglI32(level), webglI32(layer));
}

void WebGLContextCell::framebufferRenderbuffer(double target, double attachment, double rbTarget,
                                               Value rb) noexcept {
    if (webgl1Refuses(context, WebGL1Enum::FramebufferTarget, webglU32(target)) ||
        webgl1Refuses(context, WebGL1Enum::Attachment, webglU32(attachment)))
        return;
    if (auto* cl = client(context))
        cl->framebufferRenderbuffer(webglU32(target), webglU32(attachment), webglU32(rbTarget),
                                    webgl::WebGLRenderbuffer{idOf(rb, WebGLCell::Renderbuffer)});
}

void WebGLContextCell::readBuffer(double src) noexcept {
    if (auto* cl = client(context)) cl->readBuffer(webglU32(src));
}

void WebGLContextCell::drawBuffers(ev::Uint32List buffers) noexcept {
    if (!buffers) return;
    if (auto* cl = client(context))
        cl->drawBuffers(static_cast<GLsizei>(buffers.count),
                        reinterpret_cast<const GLenum*>(buffers.data), buffers.count);
}

void WebGLContextCell::clearBufferfv(double buffer, double drawbuffer, ev::Float32List values,
                                     double srcOffset) noexcept {
    if (!values) return;
    const GLenum buf = webglU32(buffer);
    const size_t off = !std::isnan(srcOffset) ? static_cast<size_t>(webglU32(srcOffset)) : 0;
    const size_t need = buf == GL_COLOR ? 4 : 1;
    if (auto* cl = client(context)) {
        if (values.count < off + need) cl->syntheticError(GL_INVALID_VALUE);
        else cl->clearBufferfv(buf, webglI32(drawbuffer), values.data + off, need);
    }
}

void WebGLContextCell::clearBufferiv(double buffer, double drawbuffer, ev::Int32List values,
                                     double srcOffset) noexcept {
    if (!values) return;
    const GLenum buf = webglU32(buffer);
    const size_t off = !std::isnan(srcOffset) ? static_cast<size_t>(webglU32(srcOffset)) : 0;
    const size_t need = buf == GL_COLOR ? 4 : 1;
    if (auto* cl = client(context)) {
        if (values.count < off + need) cl->syntheticError(GL_INVALID_VALUE);
        else cl->clearBufferiv(buf, webglI32(drawbuffer), values.data + off, need);
    }
}

void WebGLContextCell::clearBufferuiv(double buffer, double drawbuffer, ev::Uint32List values,
                                      double srcOffset) noexcept {
    if (!values) return;
    const GLenum buf = webglU32(buffer);
    const size_t off = !std::isnan(srcOffset) ? static_cast<size_t>(webglU32(srcOffset)) : 0;
    const size_t need = buf == GL_COLOR ? 4 : 1;
    if (auto* cl = client(context)) {
        if (values.count < off + need) cl->syntheticError(GL_INVALID_VALUE);
        else cl->clearBufferuiv(buf, webglI32(drawbuffer), values.data + off, need);
    }
}

void WebGLContextCell::invalidateFramebuffer(double target, ev::Uint32List attachments) noexcept {
    const GLenum* p = attachments ? reinterpret_cast<const GLenum*>(attachments.data) : nullptr;
    const size_t n = attachments ? attachments.count : 0;
    if (auto* cl = client(context)) cl->invalidateFramebuffer(webglU32(target), p, n);
}

void WebGLContextCell::invalidateSubFramebuffer(double target, ev::Uint32List attachments, double x,
                                                double y, double width, double height) noexcept {
    const GLenum* p = attachments ? reinterpret_cast<const GLenum*>(attachments.data) : nullptr;
    const size_t n = attachments ? attachments.count : 0;
    if (auto* cl = client(context))
        cl->invalidateSubFramebuffer(webglU32(target), p, n, webglI32(x), webglI32(y),
                                     webglI32(width), webglI32(height));
}

void WebGLContextCell::clearBufferfi(double buffer, double drawbuffer, double depth, double stencil) noexcept {
    if (auto* cl = client(context))
        cl->clearBufferfi(webglU32(buffer), webglI32(drawbuffer), webglF32(depth), webglI32(stencil));
}

void WebGLContextCell::blitFramebuffer(double srcX0, double srcY0, double srcX1, double srcY1,
                                       double dstX0, double dstY0, double dstX1, double dstY1,
                                       double mask, double filter) noexcept {
    if (auto* cl = client(context))
        cl->blitFramebuffer(webglI32(srcX0), webglI32(srcY0), webglI32(srcX1), webglI32(srcY1),
                            webglI32(dstX0), webglI32(dstY0), webglI32(dstX1), webglI32(dstY1),
                            webglU32(mask), webglU32(filter));
}

void WebGLContextCell::bindRenderbuffer(double target, Value rb) noexcept {
    if (auto* cl = client(context))
        cl->bindRenderbuffer(webglU32(target), webgl::WebGLRenderbuffer{idOf(rb, WebGLCell::Renderbuffer)});
}

void WebGLContextCell::renderbufferStorage(double target, double internalformat,
                                           double width, double height) noexcept {
    const uint32_t fmt = webglU32(internalformat);
    if (webgl1Refuses(context, WebGL1Enum::RenderbufferFormat, fmt)) return;
    if (auto* cl = client(context))
        cl->renderbufferStorage(webglU32(target), fmt, webglI32(width), webglI32(height));
}

void WebGLContextCell::renderbufferStorageMultisample(double target, double samples, double internalformat,
                                                      double width, double height) noexcept {
    if (auto* cl = client(context))
        cl->renderbufferStorageMultisample(webglU32(target), webglI32(samples), webglU32(internalformat),
                                           webglI32(width), webglI32(height));
}

template <HostClass* HcPtr>
void installWebGLFramebuffers(WebGLProtoBinder<HcPtr>& b) {
    using webgl::WebGLFramebuffer;
    using webgl::WebGLRenderbuffer;
    // --- Framebuffers ---
    b.raw("createFramebuffer", 0, [](webgl::WebGL2RenderingContext* c, std::span<const Value>) {
        return newWebGLObject(c, WebGLCell::Framebuffer,
                              [](webgl::WebGLClient& cl, GLuint id) { cl.createFramebuffer(id); });
    });
    b.raw("deleteFramebuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLuint id = idOf(argAt(a, 0), WebGLCell::Framebuffer);
        if (auto* cl = client(c)) cl->deleteFramebuffer(WebGLFramebuffer{id});
        forgetWebGLObject(c, WebGLCell::Framebuffer, id);
        return ev::undefined();
    });
    b.template method<&WebGLContextCell::bindFramebuffer>("bindFramebuffer");
    b.raw("isFramebuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const WebGLFramebuffer fb{idOf(argAt(a, 0), WebGLCell::Framebuffer)};
        return ev::fromBool(cl && cl->sync([fb](WebGLBackend& gl) { return gl.isFramebuffer(fb); }) != GL_FALSE);
    });
    b.template method<&WebGLContextCell::framebufferTexture2D>("framebufferTexture2D");
    b.template method<&WebGLContextCell::framebufferTextureLayer>("framebufferTextureLayer");
    b.template method<&WebGLContextCell::framebufferRenderbuffer>("framebufferRenderbuffer");
    b.raw("checkFramebufferStatus", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const GLenum target = u32At(a, 0);
        return ev::fromDouble(cl ? cl->sync([target](WebGLBackend& gl) { return gl.checkFramebufferStatus(target); })
                                 : 0x8CDD /* FRAMEBUFFER_UNSUPPORTED */);
    });

    b.raw("readPixels", 7, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::undefined();
        GLint x = i32At(a, 0), y = i32At(a, 1);
        GLsizei w = i32At(a, 2), h = i32At(a, 3);
        GLenum format = u32At(a, 4), type = u32At(a, 5);
        Value dest = argAt(a, 6);
        if (ev::isNumber(dest)) {
            cl->readPixelsToPBO(x, y, w, h, format, type, static_cast<GLintptr>(i64At(a, 6)));
            return ev::undefined();
        }
        if (auto info = ev::typedArrayInfo(dest)) {
            cl->sync([&](WebGLBackend& gl) { gl.readPixels(x, y, w, h, format, type, info.data, info.byteLength); });
        } else {
            cl->syntheticError(GL_INVALID_VALUE);
        }
        return ev::undefined();
    });

    b.template method<&WebGLContextCell::readBuffer>("readBuffer");
    b.template method<&WebGLContextCell::drawBuffers>("drawBuffers", 1);
    b.template method<&WebGLContextCell::clearBufferfv>("clearBufferfv", 3);
    b.template method<&WebGLContextCell::clearBufferiv>("clearBufferiv", 3);
    b.template method<&WebGLContextCell::clearBufferuiv>("clearBufferuiv", 3);
    b.template method<&WebGLContextCell::clearBufferfi>("clearBufferfi");
    b.template method<&WebGLContextCell::blitFramebuffer>("blitFramebuffer");
    b.template method<&WebGLContextCell::invalidateFramebuffer>("invalidateFramebuffer", 2);
    b.template method<&WebGLContextCell::invalidateSubFramebuffer>("invalidateSubFramebuffer", 6);

    // --- Renderbuffers ---
    b.raw("createRenderbuffer", 0, [](webgl::WebGL2RenderingContext* c, std::span<const Value>) {
        return newWebGLObject(c, WebGLCell::Renderbuffer,
                              [](webgl::WebGLClient& cl, GLuint id) { cl.createRenderbuffer(id); });
    });
    b.raw("deleteRenderbuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLuint id = idOf(argAt(a, 0), WebGLCell::Renderbuffer);
        if (auto* cl = client(c)) cl->deleteRenderbuffer(WebGLRenderbuffer{id});
        retireWebGLObject(c, WebGLCell::Renderbuffer, id);
        return ev::undefined();
    });
    b.template method<&WebGLContextCell::bindRenderbuffer>("bindRenderbuffer");
    b.raw("isRenderbuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const WebGLRenderbuffer rb{idOf(argAt(a, 0), WebGLCell::Renderbuffer)};
        return ev::fromBool(cl && cl->sync([rb](WebGLBackend& gl) { return gl.isRenderbuffer(rb); }) != GL_FALSE);
    });
    b.template method<&WebGLContextCell::renderbufferStorage>("renderbufferStorage");
    b.template method<&WebGLContextCell::renderbufferStorageMultisample>("renderbufferStorageMultisample");
}

template void installWebGLFramebuffers<&g_webgl2RenderingContextClass>(
    WebGLProtoBinder<&g_webgl2RenderingContextClass>&);
template void installWebGLFramebuffers<&g_webglRenderingContextClass>(
    WebGLProtoBinder<&g_webglRenderingContextClass>&);

}  // namespace bro::bronze_host
