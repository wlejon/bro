// Buffers, vertex arrays and vertex attributes for the surface three.js's renderer
// actually drives (create/bind/data/subdata, VAOs, attribute pointers,
// instancing divisors, indexed uniform-buffer bindings).
//
// THE UPLOAD CONTRACT, because this file is where it bites hardest:
// bufferData and bufferSubData receive a pointer INTO THE MOVING BRONZE HEAP
// (embed::typedArrayInfo). Each hands it to the client in the very next
// statement — the client copies the bytes into the command before returning,
// the backend sees only that copy, later — and nothing between the read and
// the call can allocate on the bronze heap. getBufferSubData writes through
// such a pointer inside a sync() round trip, which runs while this thread
// waits. The pointer is never stored, and after the call it is treated as
// dead.

#include "bronze_host/webgl_internal.h"

namespace bro::bronze_host {

namespace {

// The ArrayBuffers mapBufferRange handed out, by buffer: each points into
// the backend's memory, so it is detached when the mapping ends — unmapped,
// the buffer deleted, the context lost or destroyed. This thread's contexts'.
using MappedBuffers = std::unordered_map<webgl::WebGL2RenderingContext*, std::unordered_map<GLuint, ev::Persistent>>;
MappedBuffers& mappedBuffers() {
    static thread_local auto* m = new MappedBuffers();
    return *m;
}

void detachMapping(webgl::WebGL2RenderingContext* c, GLuint buffer) {
    auto ctxIt = mappedBuffers().find(c);
    if (ctxIt == mappedBuffers().end()) return;
    auto it = ctxIt->second.find(buffer);
    if (it == ctxIt->second.end()) return;
    ev::detachArrayBuffer(it->second.get());
    ctxIt->second.erase(it);
}

// The buffer bound to `target`, when any mapping is outstanding (a round
// trip only then): the one whose mapping a bufferData ends.
GLuint mappedBufferAt(webgl::WebGL2RenderingContext* c, webgl::WebGLClient* cl, GLenum target) {
    auto it = mappedBuffers().find(c);
    if (it == mappedBuffers().end() || it->second.empty()) return 0;
    return cl->sync([target](WebGLBackend& gl) { return gl.boundBuffer(target); });
}

// The part of a view that its offset and length, arguments `at` and the next,
// choose, in elements. Read before the view's bytes are: converting an
// argument can run script and move them.
struct ViewPart {
    size_t offset = 0, count = 0;

    ViewPart(std::span<const Value> a, size_t at)
        : offset(a.size() > at ? u32At(a, at) : 0), count(a.size() > at + 1 ? u32At(a, at + 1) : 0) {}

    // Of a view of `elements`, a count of 0 being the rest of it; false, with
    // INVALID_VALUE, when they are not there.
    bool of(webgl::WebGLClient* cl, size_t elements) {
        if (offset > elements || count > elements - offset) {
            cl->syntheticError(GL_INVALID_VALUE);
            return false;
        }
        if (count == 0) count = elements - offset;
        return true;
    }
};

}  // namespace

void detachWebGLMappings(webgl::WebGL2RenderingContext* c) {
    auto it = mappedBuffers().find(c);
    if (it == mappedBuffers().end()) return;
    for (auto& [buffer, mapping] : it->second) ev::detachArrayBuffer(mapping.get());
    mappedBuffers().erase(it);
}

void WebGLContextCell::bindBuffer(double target, Value buf) noexcept {
    const uint32_t t = webglU32(target);
    if (webgl1Refuses(context, WebGL1Enum::BufferTarget, t)) return;
    if (auto* cl = client(context)) cl->bindBuffer(t, webgl::WebGLBuffer{idOf(buf, WebGLCell::Buffer)});
}

void WebGLContextCell::copyBufferSubData(double readTarget, double writeTarget, double readOffset,
                                         double writeOffset, double size) noexcept {
    if (auto* cl = client(context))
        cl->copyBufferSubData(webglU32(readTarget), webglU32(writeTarget),
                              static_cast<GLintptr>(webglI64(readOffset)),
                              static_cast<GLintptr>(webglI64(writeOffset)),
                              static_cast<GLsizeiptr>(webglI64(size)));
}

void WebGLContextCell::bindBufferBase(double target, double index, Value buf) noexcept {
    if (auto* cl = client(context))
        cl->bindBufferBase(webglU32(target), webglU32(index), webgl::WebGLBuffer{idOf(buf, WebGLCell::Buffer)});
}

void WebGLContextCell::bindBufferRange(double target, double index, Value buf, double offset, double size) noexcept {
    if (auto* cl = client(context))
        cl->bindBufferRange(webglU32(target), webglU32(index), webgl::WebGLBuffer{idOf(buf, WebGLCell::Buffer)},
                            static_cast<GLintptr>(webglI64(offset)), static_cast<GLsizeiptr>(webglI64(size)));
}

void WebGLContextCell::bindVertexArray(Value vao) noexcept {
    if (auto* cl = client(context))
        cl->bindVertexArray(webgl::WebGLVertexArrayObject{idOf(vao, WebGLCell::VertexArray)});
}

void WebGLContextCell::vertexAttribPointer(double index, double size, double type, bool normalized,
                                           double stride, double offset) noexcept {
    if (auto* cl = client(context))
        cl->vertexAttribPointer(webglU32(index), webglI32(size), webglU32(type),
                                normalized ? GL_TRUE : GL_FALSE, webglI32(stride),
                                static_cast<uintptr_t>(webglI64(offset)));
}

void WebGLContextCell::vertexAttribIPointer(double index, double size, double type, double stride,
                                            double offset) noexcept {
    if (auto* cl = client(context))
        cl->vertexAttribIPointer(webglU32(index), webglI32(size), webglU32(type), webglI32(stride),
                                 static_cast<uintptr_t>(webglI64(offset)));
}

void WebGLContextCell::enableVertexAttribArray(double index) noexcept {
    if (auto* cl = client(context)) cl->enableVertexAttribArray(webglU32(index));
}

void WebGLContextCell::disableVertexAttribArray(double index) noexcept {
    if (auto* cl = client(context)) cl->disableVertexAttribArray(webglU32(index));
}

void WebGLContextCell::vertexAttribDivisor(double index, double divisor) noexcept {
    if (auto* cl = client(context)) cl->vertexAttribDivisor(webglU32(index), webglU32(divisor));
}

void WebGLContextCell::vertexAttribI4i(double index, double x, double y, double z, double w) noexcept {
    if (auto* cl = client(context))
        cl->vertexAttribI4i(webglU32(index), webglI32(x), webglI32(y), webglI32(z), webglI32(w));
}

void WebGLContextCell::vertexAttribI4iv(double index, ev::Int32List data) noexcept {
    if (!data || data.count < 4) return;
    if (auto* cl = client(context)) cl->vertexAttribI4iv(webglU32(index), data.data, 4);
}

void WebGLContextCell::vertexAttribI4uiv(double index, ev::Uint32List data) noexcept {
    if (!data || data.count < 4) return;
    if (auto* cl = client(context)) cl->vertexAttribI4uiv(webglU32(index), data.data, 4);
}

namespace {

template <typename Fn>
inline void dispatchAttribFv(webgl::WebGL2RenderingContext* context, double index, ev::Float32List data,
                             double srcOffset, double srcLength, size_t comps, Fn fn) noexcept {
    if (!data) return;
    size_t off = !std::isnan(srcOffset) ? static_cast<size_t>(webglU32(srcOffset)) : 0;
    if (off > data.count) return;
    size_t count = data.count - off;
    if (!std::isnan(srcLength)) {
        size_t l = static_cast<size_t>(webglU32(srcLength));
        if (l > 0 && l < count) count = l;
    }
    auto* cl = client(context);
    if (!cl) return;
    if (count < comps) return cl->syntheticError(GL_INVALID_VALUE);
    (cl->*fn)(webglU32(index), data.data + off, comps);
}

}  // namespace

void WebGLContextCell::vertexAttrib1fv(double index, ev::Float32List d, double o, double l) noexcept {
    dispatchAttribFv(context, index, d, o, l, 1, &webgl::WebGLClient::vertexAttrib1fv);
}
void WebGLContextCell::vertexAttrib2fv(double index, ev::Float32List d, double o, double l) noexcept {
    dispatchAttribFv(context, index, d, o, l, 2, &webgl::WebGLClient::vertexAttrib2fv);
}
void WebGLContextCell::vertexAttrib3fv(double index, ev::Float32List d, double o, double l) noexcept {
    dispatchAttribFv(context, index, d, o, l, 3, &webgl::WebGLClient::vertexAttrib3fv);
}
void WebGLContextCell::vertexAttrib4fv(double index, ev::Float32List d, double o, double l) noexcept {
    dispatchAttribFv(context, index, d, o, l, 4, &webgl::WebGLClient::vertexAttrib4fv);
}

void WebGLContextCell::vertexAttribI4ui(double index, double x, double y, double z, double w) noexcept {
    if (auto* cl = client(context))
        cl->vertexAttribI4ui(webglU32(index), webglU32(x), webglU32(y), webglU32(z), webglU32(w));
}

void WebGLContextCell::vertexAttrib1f(double index, double x) noexcept {
    if (auto* cl = client(context)) cl->vertexAttrib1f(webglU32(index), webglF32(x));
}

void WebGLContextCell::vertexAttrib2f(double index, double x, double y) noexcept {
    if (auto* cl = client(context)) cl->vertexAttrib2f(webglU32(index), webglF32(x), webglF32(y));
}

void WebGLContextCell::vertexAttrib3f(double index, double x, double y, double z) noexcept {
    if (auto* cl = client(context))
        cl->vertexAttrib3f(webglU32(index), webglF32(x), webglF32(y), webglF32(z));
}

void WebGLContextCell::vertexAttrib4f(double index, double x, double y, double z, double w) noexcept {
    if (auto* cl = client(context))
        cl->vertexAttrib4f(webglU32(index), webglF32(x), webglF32(y), webglF32(z), webglF32(w));
}

template <HostClass* HcPtr>
void installWebGLBuffers(WebGLProtoBinder<HcPtr>& b) {
    b.raw("createBuffer", 0, [](webgl::WebGL2RenderingContext* c, std::span<const Value>) {
        return newWebGLObject(c, WebGLCell::Buffer, [](webgl::WebGLClient& cl, GLuint id) { cl.createBuffer(id); });
    });
    b.raw("deleteBuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        GLuint bufId = idOf(argAt(a, 0), WebGLCell::Buffer);
        if (bufId) {
            detachMapping(c, bufId);
            if (auto* cl = client(c)) cl->deleteBuffer(webgl::WebGLBuffer{bufId});
            retireWebGLObject(c, WebGLCell::Buffer, bufId);
        }
        return ev::undefined();
    });
    b.template method<&WebGLContextCell::bindBuffer>("bindBuffer");
    b.raw("isBuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const webgl::WebGLBuffer buf{idOf(argAt(a, 0), WebGLCell::Buffer)};
        return ev::fromBool(cl && cl->sync([buf](WebGLBackend& gl) { return gl.isBuffer(buf); }) != GL_FALSE);
    });

    // Signatures: bufferData(target, size, usage), bufferData(target, data, usage),
    // and the WebGL2 form bufferData(target, srcData, usage, srcOffset[, length])
    // where srcOffset/length count ELEMENTS of the source view, not bytes.
    b.raw("bufferData", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        GLenum target = u32At(a, 0);
        GLenum usage = u32At(a, 2);
        auto* cl = client(c);
        if (!cl) return ev::undefined();
        if (ev::isNull(argAt(a, 1)) || ev::isUndefined(argAt(a, 1))) {
            cl->syntheticError(GL_INVALID_VALUE);
            return ev::undefined();
        }
        // bufferData unmaps a mapped buffer, so its ArrayBuffer ends here.
        if (const GLuint mapped = mappedBufferAt(c, cl, target)) detachMapping(c, mapped);
        ViewPart part(a, 3);
        const uint8_t* data = nullptr;
        size_t len = 0, elemSize = 1;
        if (bufferBytes(argAt(a, 1), &data, &len, &elemSize)) {
            if (!part.of(cl, len / elemSize)) return ev::undefined();
            // The one call this pointer lives for: the bytes are copied now.
            cl->bufferData(target, static_cast<GLsizeiptr>(part.count * elemSize), data + part.offset * elemSize,
                           usage);
        } else {
            // Anything else is a size, converted as a Number is; that may run
            // script, which may lose the context.
            const double size = ev::toDouble(a[1]);
            if ((cl = client(c))) cl->bufferData(target, static_cast<GLsizeiptr>(webglI64(size)), nullptr, usage);
        }
        return ev::undefined();
    });

    b.raw("bufferSubData", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLenum target = u32At(a, 0);
        const auto offset = static_cast<GLintptr>(i64At(a, 1));
        ViewPart part(a, 3);
        const Value source = argAt(a, 2);
        const uint8_t* data = nullptr;
        size_t len = 0, elemSize = 1;
        // (A detached one is a source of no bytes.)
        if (!bufferBytes(source, &data, &len, &elemSize) && !ev::isTypedArray(source) && !ev::isArrayBuffer(source))
            return ev::throwTypeError("Failed to execute 'bufferSubData': parameter 3 is not an ArrayBuffer or a view of one.");
        auto* cl = client(c);
        if (cl && part.of(cl, len / elemSize))
            cl->bufferSubData(target, offset, static_cast<GLsizeiptr>(part.count * elemSize),
                              data + part.offset * elemSize);
        return ev::undefined();
    });

    b.template method<&WebGLContextCell::copyBufferSubData>("copyBufferSubData");

    // getBufferSubData(target, srcByteOffset, dstView [, dstOffset, length])
    b.raw("getBufferSubData", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        GLenum target = u32At(a, 0);
        GLintptr srcOffset = static_cast<GLintptr>(i64At(a, 1));
        ViewPart part(a, 3);
        const uint8_t* data = nullptr;
        size_t len = 0, elemSize = 1;
        auto* cl = client(c);
        if (bufferBytes(argAt(a, 2), &data, &len, &elemSize) && cl && part.of(cl, len / elemSize)) {
            uint8_t* dst = const_cast<uint8_t*>(data + part.offset * elemSize);
            const GLsizeiptr length = static_cast<GLsizeiptr>(part.count * elemSize);
            cl->sync([&](WebGLBackend& gl) { gl.getBufferSubData(target, srcOffset, dst, length); });
        }
        return ev::undefined();
    });

    // --- Buffer mapping (BRO_buffer_map) ---
    b.raw("mapBufferRange", 4, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        GLenum target = u32At(a, 0);
        GLintptr offset = static_cast<GLintptr>(i64At(a, 1));
        GLsizeiptr length = static_cast<GLsizeiptr>(i64At(a, 2));
        GLbitfield access = u32At(a, 3);
        GLuint bufId = 0;
        void* ptr = cl->sync([&](WebGLBackend& gl) {
            void* p = gl.mapBufferRange(target, offset, length, access);
            bufId = gl.boundBuffer(target);
            return p;
        });
        if (!ptr) return ev::null();
        ev::Persistent ab(ev::createExternalArrayBuffer(reinterpret_cast<uint8_t*>(ptr),
                                                        static_cast<uint32_t>(length), [](void*, uint8_t*) {},
                                                        nullptr));
        Value out = ab.get();
        mappedBuffers()[c].insert_or_assign(bufId, std::move(ab));
        return out;
    });

    b.raw("unmapBuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::fromBool(false);
        GLenum target = u32At(a, 0);
        GLuint bufId = 0;
        const bool ok = cl->sync([&](WebGLBackend& gl) {
            bufId = gl.boundBuffer(target);
            return gl.unmapBuffer(target);
        });
        detachMapping(c, bufId);
        return ev::fromBool(ok);
    });

    b.raw("flushMappedBufferRange", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLenum target = u32At(a, 0);
        const GLintptr offset = static_cast<GLintptr>(i64At(a, 1));
        const GLsizeiptr length = static_cast<GLsizeiptr>(i64At(a, 2));
        if (auto* cl = client(c))
            cl->sync([&](WebGLBackend& gl) { gl.flushMappedBufferRange(target, offset, length); });
        return ev::undefined();
    });

    // The indexed forms.
    b.template method<&WebGLContextCell::bindBufferBase>("bindBufferBase");
    b.template method<&WebGLContextCell::bindBufferRange>("bindBufferRange");

    // --- Vertex array objects ---
    b.raw("createVertexArray", 0, [](webgl::WebGL2RenderingContext* c, std::span<const Value>) {
        return newWebGLObject(c, WebGLCell::VertexArray,
                              [](webgl::WebGLClient& cl, GLuint id) { cl.createVertexArray(id); });
    });
    b.raw("deleteVertexArray", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLuint id = idOf(argAt(a, 0), WebGLCell::VertexArray);
        if (auto* cl = client(c)) cl->deleteVertexArray(webgl::WebGLVertexArrayObject{id});
        forgetWebGLObject(c, WebGLCell::VertexArray, id);
        return ev::undefined();
    });
    b.template method<&WebGLContextCell::bindVertexArray>("bindVertexArray");
    b.raw("isVertexArray", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const webgl::WebGLVertexArrayObject vao{idOf(argAt(a, 0), WebGLCell::VertexArray)};
        return ev::fromBool(cl && cl->sync([vao](WebGLBackend& gl) { return gl.isVertexArray(vao); }) != GL_FALSE);
    });

    // --- Vertex attributes ---
    b.template method<&WebGLContextCell::vertexAttribPointer>("vertexAttribPointer");
    b.template method<&WebGLContextCell::vertexAttribIPointer>("vertexAttribIPointer");
    b.template method<&WebGLContextCell::enableVertexAttribArray>("enableVertexAttribArray");
    b.template method<&WebGLContextCell::disableVertexAttribArray>("disableVertexAttribArray");
    b.template method<&WebGLContextCell::vertexAttribDivisor>("vertexAttribDivisor");
    b.template method<&WebGLContextCell::vertexAttribI4i>("vertexAttribI4i");
    b.template method<&WebGLContextCell::vertexAttribI4ui>("vertexAttribI4ui");
    b.template method<&WebGLContextCell::vertexAttribI4iv>("vertexAttribI4iv", 2);
    b.template method<&WebGLContextCell::vertexAttribI4uiv>("vertexAttribI4uiv", 2);

    b.template method<&WebGLContextCell::vertexAttrib1f>("vertexAttrib1f");
    b.template method<&WebGLContextCell::vertexAttrib2f>("vertexAttrib2f");
    b.template method<&WebGLContextCell::vertexAttrib3f>("vertexAttrib3f");
    b.template method<&WebGLContextCell::vertexAttrib4f>("vertexAttrib4f");
    b.template method<&WebGLContextCell::vertexAttrib1fv>("vertexAttrib1fv", 2);
    b.template method<&WebGLContextCell::vertexAttrib2fv>("vertexAttrib2fv", 2);
    b.template method<&WebGLContextCell::vertexAttrib3fv>("vertexAttrib3fv", 2);
    b.template method<&WebGLContextCell::vertexAttrib4fv>("vertexAttrib4fv", 2);
}

template void installWebGLBuffers<&g_webgl2RenderingContextClass>(WebGLProtoBinder<&g_webgl2RenderingContextClass>&);
template void installWebGLBuffers<&g_webglRenderingContextClass>(WebGLProtoBinder<&g_webglRenderingContextClass>&);

}  // namespace bro::bronze_host
