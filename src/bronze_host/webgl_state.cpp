// State management + draw calls for WebGL2, each encoded by the context's
// client (nothing while the context is lost); isEnabled, getError and finish
// are round trips.
//
// All methods in this file are noexcept leaf fast calls bound via
// bronze::embed::bindClass so Tier-2 JIT and PGO AOT lower them directly to
// unboxed C-ABI calls with inline HostClass brand checks.

#include "bronze_host/webgl_internal.h"

namespace bro::bronze_host {

void WebGLContextCell::viewport(double x, double y, double w, double h) noexcept {
    if (auto* cl = client(context)) cl->viewport(webglI32(x), webglI32(y), webglI32(w), webglI32(h));
}

void WebGLContextCell::scissor(double x, double y, double w, double h) noexcept {
    if (auto* cl = client(context)) cl->scissor(webglI32(x), webglI32(y), webglI32(w), webglI32(h));
}

void WebGLContextCell::clearColor(double r, double g, double b, double a) noexcept {
    if (auto* cl = client(context))
        cl->clearColor(webglF32(r), webglF32(g), webglF32(b), webglF32(a));
}

void WebGLContextCell::clearDepth(double d) noexcept {
    if (auto* cl = client(context)) cl->clearDepth(webglF32(d));
}

void WebGLContextCell::clearStencil(double s) noexcept {
    if (auto* cl = client(context)) cl->clearStencil(webglI32(s));
}

void WebGLContextCell::clear(double mask) noexcept {
    if (auto* cl = client(context)) cl->clear(webglU32(mask));
}

void WebGLContextCell::enable(double cap) noexcept {
    const uint32_t c = webglU32(cap);
    if (webgl1Refuses(context, WebGL1Enum::Cap, c)) return;
    if (auto* cl = client(context)) cl->enable(c);
}

void WebGLContextCell::disable(double cap) noexcept {
    const uint32_t c = webglU32(cap);
    if (webgl1Refuses(context, WebGL1Enum::Cap, c)) return;
    if (auto* cl = client(context)) cl->disable(c);
}

bool WebGLContextCell::isEnabled(double cap) noexcept {
    const uint32_t c = webglU32(cap);
    if (webgl1Refuses(context, WebGL1Enum::Cap, c)) return false;
    auto* cl = client(context);
    return cl && cl->sync([c](WebGLBackend& gl) { return gl.isEnabled(c); }) != GL_FALSE;
}

void WebGLContextCell::depthFunc(double func) noexcept {
    if (auto* cl = client(context)) cl->depthFunc(webglU32(func));
}

void WebGLContextCell::depthMask(bool flag) noexcept {
    if (auto* cl = client(context)) cl->depthMask(flag ? GL_TRUE : GL_FALSE);
}

void WebGLContextCell::depthRange(double zNear, double zFar) noexcept {
    if (auto* cl = client(context)) cl->depthRange(webglF32(zNear), webglF32(zFar));
}

void WebGLContextCell::blendFunc(double sfactor, double dfactor) noexcept {
    if (auto* cl = client(context)) cl->blendFunc(webglU32(sfactor), webglU32(dfactor));
}

void WebGLContextCell::blendFuncSeparate(double srcRGB, double dstRGB, double srcAlpha, double dstAlpha) noexcept {
    if (auto* cl = client(context))
        cl->blendFuncSeparate(webglU32(srcRGB), webglU32(dstRGB), webglU32(srcAlpha), webglU32(dstAlpha));
}

void WebGLContextCell::blendEquation(double mode) noexcept {
    const uint32_t m = webglU32(mode);
    if (webgl1Refuses(context, WebGL1Enum::BlendEquation, m)) return;
    if (auto* cl = client(context)) cl->blendEquation(m);
}

void WebGLContextCell::blendEquationSeparate(double modeRGB, double modeAlpha) noexcept {
    const uint32_t rgb = webglU32(modeRGB);
    const uint32_t alpha = webglU32(modeAlpha);
    if (webgl1Refuses(context, WebGL1Enum::BlendEquation, rgb) ||
        webgl1Refuses(context, WebGL1Enum::BlendEquation, alpha))
        return;
    if (auto* cl = client(context)) cl->blendEquationSeparate(rgb, alpha);
}

void WebGLContextCell::blendColor(double r, double g, double b, double a) noexcept {
    if (auto* cl = client(context))
        cl->blendColor(webglF32(r), webglF32(g), webglF32(b), webglF32(a));
}

void WebGLContextCell::colorMask(bool r, bool g, bool b, bool a) noexcept {
    if (auto* cl = client(context))
        cl->colorMask(r ? GL_TRUE : GL_FALSE, g ? GL_TRUE : GL_FALSE,
                      b ? GL_TRUE : GL_FALSE, a ? GL_TRUE : GL_FALSE);
}

void WebGLContextCell::stencilFunc(double func, double ref, double mask) noexcept {
    if (auto* cl = client(context)) cl->stencilFunc(webglU32(func), webglI32(ref), webglU32(mask));
}

void WebGLContextCell::stencilFuncSeparate(double face, double func, double ref, double mask) noexcept {
    if (auto* cl = client(context))
        cl->stencilFuncSeparate(webglU32(face), webglU32(func), webglI32(ref), webglU32(mask));
}

void WebGLContextCell::stencilOp(double fail, double zfail, double zpass) noexcept {
    if (auto* cl = client(context)) cl->stencilOp(webglU32(fail), webglU32(zfail), webglU32(zpass));
}

void WebGLContextCell::stencilOpSeparate(double face, double fail, double zfail, double zpass) noexcept {
    if (auto* cl = client(context))
        cl->stencilOpSeparate(webglU32(face), webglU32(fail), webglU32(zfail), webglU32(zpass));
}

void WebGLContextCell::stencilMask(double mask) noexcept {
    if (auto* cl = client(context)) cl->stencilMask(webglU32(mask));
}

void WebGLContextCell::stencilMaskSeparate(double face, double mask) noexcept {
    if (auto* cl = client(context)) cl->stencilMaskSeparate(webglU32(face), webglU32(mask));
}

void WebGLContextCell::cullFace(double mode) noexcept {
    if (auto* cl = client(context)) cl->cullFace(webglU32(mode));
}

void WebGLContextCell::frontFace(double mode) noexcept {
    if (auto* cl = client(context)) cl->frontFace(webglU32(mode));
}

void WebGLContextCell::polygonOffset(double factor, double units) noexcept {
    if (auto* cl = client(context)) cl->polygonOffset(webglF32(factor), webglF32(units));
}

void WebGLContextCell::sampleCoverage(double value, bool invert) noexcept {
    if (auto* cl = client(context)) cl->sampleCoverage(webglF32(value), invert ? GL_TRUE : GL_FALSE);
}

void WebGLContextCell::lineWidth(double width) noexcept {
    if (auto* cl = client(context)) cl->lineWidth(webglF32(width));
}

void WebGLContextCell::pixelStorei(double pname, double param) noexcept {
    const uint32_t p = webglU32(pname);
    if (webgl1Refuses(context, WebGL1Enum::PixelStore, p)) return;
    if (auto* cl = client(context)) cl->pixelStorei(p, webglI32(param));
}

double WebGLContextCell::getError() noexcept {
    auto* cl = client(context);
    return static_cast<double>(cl ? cl->sync([](WebGLBackend& gl) { return gl.getError(); })
                                  : (context ? context->takeLostError() : GL_NO_ERROR));
}

void WebGLContextCell::flush() noexcept {
    if (auto* cl = client(context)) cl->flush();
}

void WebGLContextCell::finish() noexcept {
    if (auto* cl = client(context)) cl->finish();
}

void WebGLContextCell::hint(double target, double mode) noexcept {
    const uint32_t t = webglU32(target);
    if (webgl1Refuses(context, WebGL1Enum::Hint, t)) return;
    if (auto* cl = client(context)) cl->hint(t, webglU32(mode));
}

void WebGLContextCell::drawArrays(double mode, double first, double count) noexcept {
    if (auto* cl = client(context)) cl->drawArrays(webglU32(mode), webglI32(first), webglI32(count));
}

void WebGLContextCell::drawElements(double mode, double count, double type, double offset) noexcept {
    if (auto* cl = client(context))
        cl->drawElements(webglU32(mode), webglI32(count), webglU32(type),
                         static_cast<uintptr_t>(webglI64(offset)));
}

void WebGLContextCell::drawArraysInstanced(double mode, double first, double count, double instanceCount) noexcept {
    if (auto* cl = client(context))
        cl->drawArraysInstanced(webglU32(mode), webglI32(first), webglI32(count), webglI32(instanceCount));
}

void WebGLContextCell::drawElementsInstanced(double mode, double count, double type, double offset,
                                             double instanceCount) noexcept {
    if (auto* cl = client(context))
        cl->drawElementsInstanced(webglU32(mode), webglI32(count), webglU32(type),
                                  static_cast<uintptr_t>(webglI64(offset)), webglI32(instanceCount));
}

void WebGLContextCell::drawRangeElements(double mode, double start, double end, double count, double type,
                                         double offset) noexcept {
    if (auto* cl = client(context))
        cl->drawRangeElements(webglU32(mode), webglU32(start), webglU32(end), webglI32(count),
                              webglU32(type), static_cast<uintptr_t>(webglI64(offset)));
}

template <HostClass* HcPtr>
void installWebGLState(WebGLProtoBinder<HcPtr>& b) {
    b.template method<&WebGLContextCell::viewport>("viewport");
    b.template method<&WebGLContextCell::scissor>("scissor");
    b.template method<&WebGLContextCell::clearColor>("clearColor");
    b.template method<&WebGLContextCell::clearDepth>("clearDepth");
    b.template method<&WebGLContextCell::clearStencil>("clearStencil");
    b.template method<&WebGLContextCell::clear>("clear");
    b.template method<&WebGLContextCell::enable>("enable");
    b.template method<&WebGLContextCell::disable>("disable");
    b.template method<&WebGLContextCell::isEnabled>("isEnabled");
    b.template method<&WebGLContextCell::depthFunc>("depthFunc");
    b.template method<&WebGLContextCell::depthMask>("depthMask");
    b.template method<&WebGLContextCell::depthRange>("depthRange");
    b.template method<&WebGLContextCell::blendFunc>("blendFunc");
    b.template method<&WebGLContextCell::blendFuncSeparate>("blendFuncSeparate");
    b.template method<&WebGLContextCell::blendEquation>("blendEquation");
    b.template method<&WebGLContextCell::blendEquationSeparate>("blendEquationSeparate");
    b.template method<&WebGLContextCell::blendColor>("blendColor");
    b.template method<&WebGLContextCell::colorMask>("colorMask");
    b.template method<&WebGLContextCell::stencilFunc>("stencilFunc");
    b.template method<&WebGLContextCell::stencilFuncSeparate>("stencilFuncSeparate");
    b.template method<&WebGLContextCell::stencilOp>("stencilOp");
    b.template method<&WebGLContextCell::stencilOpSeparate>("stencilOpSeparate");
    b.template method<&WebGLContextCell::stencilMask>("stencilMask");
    b.template method<&WebGLContextCell::stencilMaskSeparate>("stencilMaskSeparate");
    b.template method<&WebGLContextCell::cullFace>("cullFace");
    b.template method<&WebGLContextCell::frontFace>("frontFace");
    b.template method<&WebGLContextCell::polygonOffset>("polygonOffset");
    b.template method<&WebGLContextCell::sampleCoverage>("sampleCoverage");
    b.template method<&WebGLContextCell::lineWidth>("lineWidth");
    b.template method<&WebGLContextCell::pixelStorei>("pixelStorei");
    b.template method<&WebGLContextCell::getError>("getError");
    b.template method<&WebGLContextCell::flush>("flush");
    b.template method<&WebGLContextCell::finish>("finish");
    b.template method<&WebGLContextCell::hint>("hint");
    b.template method<&WebGLContextCell::drawArrays>("drawArrays");
    b.template method<&WebGLContextCell::drawElements>("drawElements");
    b.template method<&WebGLContextCell::drawArraysInstanced>("drawArraysInstanced");
    b.template method<&WebGLContextCell::drawElementsInstanced>("drawElementsInstanced");
    b.template method<&WebGLContextCell::drawRangeElements>("drawRangeElements");
}

template void installWebGLState<&g_webgl2RenderingContextClass>(WebGLProtoBinder<&g_webgl2RenderingContextClass>&);
template void installWebGLState<&g_webglRenderingContextClass>(WebGLProtoBinder<&g_webglRenderingContextClass>&);

}  // namespace bro::bronze_host
