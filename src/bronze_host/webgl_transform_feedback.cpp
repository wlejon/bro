// Transform feedback bindings for WebGL2: encoded by the context's client,
// but for getTransformFeedbackVarying and isTransformFeedback (round trips).

#include "bronze_host/webgl_internal.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

void WebGLContextCell::bindTransformFeedback(double target, Value tf) noexcept {
    if (auto* cl = client(context))
        cl->bindTransformFeedback(webglU32(target), idOf(tf, WebGLCell::TransformFeedback));
}

void WebGLContextCell::beginTransformFeedback(double primitiveMode) noexcept {
    if (auto* cl = client(context)) cl->beginTransformFeedback(webglU32(primitiveMode));
}

void WebGLContextCell::endTransformFeedback() noexcept {
    if (auto* cl = client(context)) cl->endTransformFeedback();
}

void WebGLContextCell::pauseTransformFeedback() noexcept {
    if (auto* cl = client(context)) cl->pauseTransformFeedback();
}

void WebGLContextCell::resumeTransformFeedback() noexcept {
    if (auto* cl = client(context)) cl->resumeTransformFeedback();
}

template <HostClass* HcPtr>
void installWebGLTransformFeedback(WebGLProtoBinder<HcPtr>& b) {
    b.raw("createTransformFeedback", 0, [](webgl::WebGL2RenderingContext* c, std::span<const Value>) {
        auto* cl = client(c);
        // Without capture (caps.transformFeedback) there are none to make.
        if (!cl || !cl->caps().transformFeedback) return ev::null();
        const GLuint id = c->newObjectId();
        cl->createTransformFeedback(id);
        return webglObject(c, WebGLCell::TransformFeedback, id);
    });
    b.raw("deleteTransformFeedback", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLuint id = idOf(argAt(a, 0), WebGLCell::TransformFeedback);
        if (auto* cl = client(c)) cl->deleteTransformFeedback(id);
        forgetWebGLObject(c, WebGLCell::TransformFeedback, id);
        return ev::undefined();
    });
    b.template method<&WebGLContextCell::bindTransformFeedback>("bindTransformFeedback");
    b.template method<&WebGLContextCell::beginTransformFeedback>("beginTransformFeedback");
    b.template method<&WebGLContextCell::endTransformFeedback>("endTransformFeedback");
    b.template method<&WebGLContextCell::pauseTransformFeedback>("pauseTransformFeedback");
    b.template method<&WebGLContextCell::resumeTransformFeedback>("resumeTransformFeedback");
    b.raw("transformFeedbackVaryings", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLuint prog = idOf(argAt(a, 0), WebGLCell::Program);
        Value namesVal = argAt(a, 1);
        std::vector<std::string> names;
        if (ev::isObject(namesVal)) {
            ev::Persistent root(namesVal);
            Value lenV = ev::getProperty(root.get(), "length");
            uint32_t n = 0;
            if (!ev::isUndefined(lenV) && !ev::isObject(lenV) &&
                lengthWithin(ev::toDouble(lenV), kMaxHostListLength, n)) {
                names.reserve(n);
                for (uint32_t i = 0; i < n; ++i) {
                    names.push_back(ev::toUtf8(ev::getElement(root.get(), i)));
                }
            }
        }
        if (auto* cl = client(c)) cl->transformFeedbackVaryings(prog, names, u32At(a, 2));
        return ev::undefined();
    });
    b.raw("getTransformFeedbackVarying", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const GLuint prog = idOf(argAt(a, 0), WebGLCell::Program);
        const GLuint index = u32At(a, 1);
        webgl::vk::VkFeedbackVarying info;
        if (!cl ||
            !cl->sync([&](WebGLBackend& gl) { return gl.getTransformFeedbackVarying(prog, index, info); }))
            return ev::null();
        ObjectBuilder o;
        o.set("name", ev::fromUtf8(info.name));
        o.set("type", ev::fromDouble(info.type));
        o.set("size", ev::fromDouble(info.size));
        return o.get();
    });
    b.raw("isTransformFeedback", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const GLuint id = idOf(argAt(a, 0), WebGLCell::TransformFeedback);
        return ev::fromBool(cl && cl->sync([id](WebGLBackend& gl) { return gl.isTransformFeedback(id); }) != GL_FALSE);
    });
}

template void installWebGLTransformFeedback<&g_webgl2RenderingContextClass>(
    WebGLProtoBinder<&g_webgl2RenderingContextClass>&);
template void installWebGLTransformFeedback<&g_webglRenderingContextClass>(
    WebGLProtoBinder<&g_webglRenderingContextClass>&);

}  // namespace bro::bronze_host
