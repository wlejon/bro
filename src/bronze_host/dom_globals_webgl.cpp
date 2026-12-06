// WebGL host globals: the WebGL2RenderingContext and WebGLRenderingContext
// interfaces (each prototype carries every method, accessor and constant of
// its version; each context is an instance of one) and the WebGL object
// interfaces.

#include "bronze_host/webgl_internal.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_html_interfaces.h"

namespace bro::bronze_host {

HostClass g_webgl2RenderingContextClass;
HostClass g_webglRenderingContextClass;

double WebGLContextCell::drawingBufferWidth() const noexcept {
    return context ? static_cast<double>(context->canvasWidth()) : 0.0;
}

double WebGLContextCell::drawingBufferHeight() const noexcept {
    return context ? static_cast<double>(context->canvasHeight()) : 0.0;
}

namespace {

template <HostClass* HcPtr>
void installWebGLContextInterface(const char* name, bool webgl1) {
    auto cls = ev::bindClass<WebGLContextCell, HcPtr>(*HcPtr, name, true);
    cls.nonConstructible();
    WebGLProtoBinder<HcPtr> b{cls, webgl1};
    installWebGLState(b);
    installWebGLBuffers(b);
    installWebGLShaders(b);
    installWebGLTextures(b);
    installWebGLFramebuffers(b);
    installWebGLQueries(b);
    installWebGLTransformFeedback(b);
    b.template prop<&WebGLContextCell::drawingBufferWidth>("drawingBufferWidth");
    b.template prop<&WebGLContextCell::drawingBufferHeight>("drawingBufferHeight");
    cls.install();

    ObjectBuilder proto(HcPtr->prototype());
    installWebGLConstants(proto, webgl1);
    installWebGLConstants(*HcPtr, webgl1);
}

}  // namespace

const HostClass& webgl2RenderingContextHostClass() {
    return g_webgl2RenderingContextClass;
}

const HostClass& webglRenderingContextHostClass() {
    return g_webglRenderingContextClass;
}

void installWebGLGlobals() {
    // WebGL2RenderingContext and WebGLRenderingContext: no constructor; the
    // constants on both the interface and its prototype, as a browser has
    // them. Two unrelated interfaces, as in a browser (neither prototype
    // inherits the other): a getContext('webgl') context is an instance of
    // the second, with WebGL 1's members only.
    installWebGLContextInterface<&g_webgl2RenderingContextClass>("WebGL2RenderingContext", false);
    installWebGLContextInterface<&g_webglRenderingContextClass>("WebGLRenderingContext", true);
    installWebGLObjectClasses();
}

}  // namespace bro::bronze_host
