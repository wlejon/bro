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
// the buffer deleted, the context lost or destroyed.
std::unordered_map<webgl::WebGL2RenderingContext*, std::unordered_map<GLuint, ev::Persistent>> s_mappedBuffers;

void detachMapping(webgl::WebGL2RenderingContext* c, GLuint buffer) {
    auto ctxIt = s_mappedBuffers.find(c);
    if (ctxIt == s_mappedBuffers.end()) return;
    auto it = ctxIt->second.find(buffer);
    if (it == ctxIt->second.end()) return;
    ev::detachArrayBuffer(it->second.get());
    ctxIt->second.erase(it);
}

// The buffer bound to `target`, when any mapping is outstanding (a round
// trip only then): the one whose mapping a bufferData ends.
GLuint mappedBufferAt(webgl::WebGL2RenderingContext* c, webgl::WebGLClient* cl, GLenum target) {
    auto it = s_mappedBuffers.find(c);
    if (it == s_mappedBuffers.end() || it->second.empty()) return 0;
    return cl->sync([target](WebGLBackend& gl) { return gl.boundBuffer(target); });
}

}  // namespace

void detachWebGLMappings(webgl::WebGL2RenderingContext* c) {
    auto it = s_mappedBuffers.find(c);
    if (it == s_mappedBuffers.end()) return;
    for (auto& [buffer, mapping] : it->second) ev::detachArrayBuffer(mapping.get());
    s_mappedBuffers.erase(it);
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
        auto* cl = client(c);
        if (!cl) return ev::null();
        const GLuint id = c->newObjectId();
        cl->createBuffer(id);
        return webglObject(c, WebGLCell::Buffer, id);
    });
    b.raw("deleteBuffer", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        GLuint bufId = idOf(argAt(a, 0), WebGLCell::Buffer);
        if (bufId) {
            detachMapping(c, bufId);
            if (auto* cl = client(c)) cl->deleteBuffer(webgl::WebGLBuffer{bufId});
            forgetWebGLObject(c, WebGLCell::Buffer, bufId);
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
        // bufferData unmaps a mapped buffer, so its ArrayBuffer ends here.
        if (const GLuint mapped = mappedBufferAt(c, cl, target)) detachMapping(c, mapped);
        const uint8_t* data = nullptr;
        size_t len = 0, elemSize = 1;
        if (bufferBytes(argAt(a, 1), &data, &len, &elemSize)) {
            size_t elemCount = len / elemSize;
            size_t srcOffset = static_cast<size_t>(u32At(a, 3));
            if (srcOffset > elemCount) srcOffset = elemCount;
            size_t count = elemCount - srcOffset;
            if (a.size() >= 5 && !ev::isUndefined(a[4])) {
                size_t l = static_cast<size_t>(u32At(a, 4));
                if (l < count) count = l;
            }
            // The one call this pointer lives for: the bytes are copied now.
            cl->bufferData(target, static_cast<GLsizeiptr>(count * elemSize), data + srcOffset * elemSize, usage);
        } else {
            cl->bufferData(target, static_cast<GLsizeiptr>(i64At(a, 1)), nullptr, usage);
        }
        return ev::undefined();
    });

    b.raw("bufferSubData", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        GLenum target = u32At(a, 0);
        GLintptr dstOffset = static_cast<GLintptr>(i64At(a, 1));
        const uint8_t* data = nullptr;
        size_t len = 0, elemSize = 1;
        if (bufferBytes(argAt(a, 2), &data, &len, &elemSize)) {
            size_t elemCount = len / elemSize;
            size_t srcOffset = static_cast<size_t>(u32At(a, 3));
            if (srcOffset > elemCount) srcOffset = elemCount;
            size_t count = elemCount - srcOffset;
            if (a.size() >= 5 && !ev::isUndefined(a[4])) {
                size_t l = static_cast<size_t>(u32At(a, 4));
                if (l < count) count = l;
            }
            if (auto* cl = client(c))
                cl->bufferSubData(target, dstOffset, static_cast<GLsizeiptr>(count * elemSize),
                                  data + srcOffset * elemSize);
        }
        return ev::undefined();
    });

    b.template method<&WebGLContextCell::copyBufferSubData>("copyBufferSubData");

    // getBufferSubData(target, srcByteOffset, dstView [, dstOffset, length])
    b.raw("getBufferSubData", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        GLenum target = u32At(a, 0);
        GLintptr srcOffset = static_cast<GLintptr>(i64At(a, 1));
        const uint8_t* data = nullptr;
        size_t len = 0, elemSize = 1;
        if (bufferBytes(argAt(a, 2), &data, &len, &elemSize)) {
            size_t elemCount = len / elemSize;
            size_t dstOffset = static_cast<size_t>(u32At(a, 3));
            if (dstOffset > elemCount) dstOffset = elemCount;
            size_t count = elemCount - dstOffset;
            if (hasArg(a, 4)) {
                size_t l = static_cast<size_t>(u32At(a, 4));
                if (l < count) count = l;
            }
            uint8_t* dst = const_cast<uint8_t*>(data + dstOffset * elemSize);
            const GLsizeiptr length = static_cast<GLsizeiptr>(count * elemSize);
            if (auto* cl = client(c))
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
        s_mappedBuffers[c].insert_or_assign(bufId, std::move(ab));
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
        auto* cl = client(c);
        if (!cl) return ev::null();
        const GLuint id = c->newObjectId();
        cl->createVertexArray(id);
        return webglObject(c, WebGLCell::VertexArray, id);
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
    b.raw("vertexAttribI4iv", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        SmallBuffer<int32_t, 16> storage;
        const int32_t* data = nullptr;
        size_t count = 0;
        if (int32Data(argAt(a, 1), storage, &data, &count) && count >= 4) {
            if (auto* cl = client(c)) cl->vertexAttribI4iv(u32At(a, 0), data, 4);
        }
        return ev::undefined();
    });
    b.raw("vertexAttribI4uiv", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        SmallBuffer<uint32_t, 16> storage;
        const uint32_t* data = nullptr;
        size_t count = 0;
        if (uint32Data(argAt(a, 1), storage, &data, &count) && count >= 4) {
            if (auto* cl = client(c)) cl->vertexAttribI4uiv(u32At(a, 0), data, 4);
        }
        return ev::undefined();
    });

    b.template method<&WebGLContextCell::vertexAttrib1f>("vertexAttrib1f");
    b.template method<&WebGLContextCell::vertexAttrib2f>("vertexAttrib2f");
    b.template method<&WebGLContextCell::vertexAttrib3f>("vertexAttrib3f");
    b.template method<&WebGLContextCell::vertexAttrib4f>("vertexAttrib4f");

    auto defAttribFv = [&](const char* name, size_t comps,
                           void (webgl::WebGLClient::*fn)(GLuint, const GLfloat*, size_t)) {
        b.raw(name, 2, [comps, fn](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
            SmallBuffer<float, 16> storage;
            const float* p = nullptr;
            size_t n = 0;
            if (floatData(argAt(a, 1), storage, &p, &n)) {
                size_t srcOffset = hasArg(a, 2) ? static_cast<size_t>(u32At(a, 2)) : 0;
                if (srcOffset <= n) {
                    size_t count = n - srcOffset;
                    if (hasArg(a, 3)) {
                        size_t l = static_cast<size_t>(u32At(a, 3));
                        if (l > 0 && l < count) count = l;
                    }
                    auto* cl = client(c);
                    if (cl && count >= comps) (cl->*fn)(u32At(a, 0), p + srcOffset, comps);
                }
            }
            return ev::undefined();
        });
    };
    defAttribFv("vertexAttrib1fv", 1, &webgl::WebGLClient::vertexAttrib1fv);
    defAttribFv("vertexAttrib2fv", 2, &webgl::WebGLClient::vertexAttrib2fv);
    defAttribFv("vertexAttrib3fv", 3, &webgl::WebGLClient::vertexAttrib3fv);
    defAttribFv("vertexAttrib4fv", 4, &webgl::WebGLClient::vertexAttrib4fv);
}

template void installWebGLBuffers<&g_webgl2RenderingContextClass>(WebGLProtoBinder<&g_webgl2RenderingContextClass>&);
template void installWebGLBuffers<&g_webglRenderingContextClass>(WebGLProtoBinder<&g_webglRenderingContextClass>&);

}  // namespace bro::bronze_host
