#pragma once

// Shared plumbing for the WebGL2 binding (webgl_*.cpp, one file per call
// family): the cells behind the object values JS holds, their ===-stable
// wrappers, and the backend each call runs against.
//
// A call goes to the context's client (webgl::WebGLClient, client(c)), which
// encodes it for the Vulkan backend (webgl::vk::WebGLVkContext), answers it
// from what it holds (ids, caps, extensions, published link results, query
// and fence status), or, for anything else that answers, runs it on the
// backend in a sync() round trip, every encoded call before it replayed
// first. Nothing reaches the backend any other way. While the context is lost
// there is no client, and each method does nothing and answers what the WebGL
// spec says a lost context answers: null for queries, false for
// the is* predicates and isEnabled, -1 for the attribute and fragment-data
// locations, WAIT_FAILED and FRAMEBUFFER_UNSUPPORTED for the two waits and
// statuses.
//
// The upload contract: a pointer from embed::typedArrayInfo() lives until
// the next bronze allocation (host_builder.h). An encoded call copies the
// bytes into its record in the statement that reads the pointer; a sync()
// callback may hand it to the backend, which reads (or, for a readback,
// writes) it while this thread waits. A sync() callback never touches the
// JS heap otherwise, and never makes a Value: it answers plain data, which
// the method wraps after it returns.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "embed/embed_bind.h"

#include "webgl/vulkan/webgl_vk_context.h"
#include "webgl/webgl2_context.h"
#include "webgl/webgl_objects.h"
#include "webgl/webgl_types.h"

#include <cmath>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>

namespace bro::bronze_host {

using WebGLBackend = webgl::vk::WebGLVkContext;

// ---------------------------------------------------------------------------
// Fast-call numeric conversion helpers (match WebIDL / numAt / i32At / u32At)
// ---------------------------------------------------------------------------

inline uint32_t webglU32(double d) noexcept { return jsToUint32(d); }
inline int32_t webglI32(double d) noexcept { return jsToInt32(d); }
inline float webglF32(double d) noexcept { return std::isnan(d) ? 0.0f : static_cast<float>(d); }
inline double webglNum(double d) noexcept { return std::isnan(d) ? 0.0 : d; }
inline int64_t webglI64(double d) noexcept {
    if (d > -9223372036854775808.0 && d < 9223372036854775808.0) return static_cast<int64_t>(d);
    return 0;
}

// ---------------------------------------------------------------------------
// Object cells
// ---------------------------------------------------------------------------

// The payload behind every WebGL object value the binding hands the program
// (WebGLBuffer, WebGLTexture, ... WebGLUniformLocation). One struct for all
// kinds, so there is exactly one finalizer; the kind tag is checked on unwrap.
//
// TEARDOWN ORDER, decided here: the finalizer NEVER touches the backend.
// bronze's collector may prove a texture handle dead long after the Engine —
// and the context with it — has been destroyed, and the finalizer runs
// mid-collection. So deletion remains explicit via deleteBuffer/etc.
struct WebGLCell {
    enum Kind : uint32_t {
        Buffer = 1,
        Texture,
        Program,
        Shader,
        Framebuffer,
        Renderbuffer,
        VertexArray,
        UniformLoc,
        Sampler,
        Sync,
        TransformFeedback,
        Query,
    };
    uint32_t kind = 0;
    GLuint id = 0;
    GLenum shaderType = 0;
    int32_t location = -1;
    uint32_t program = 0;
    GLuint owner = 0;   // WebGL2RenderingContext::objectOwner() of its context
};

// The one wrapper a live object has, so everything that answers the object —
// its create call, getParameter(*_BINDING), getQuery,
// getFramebufferAttachmentParameter — answers the same value (WebGL's ===
// identity). Held from creation until the object is deleted or the context
// is torn down. null for id 0. ALLOCATES on first sight.
Value webglObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id, GLenum shaderType = 0);
// Drop the wrapper of a deleted object; a later lookup makes a new one.
void forgetWebGLObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id);
// The same for a deleted shader, program, texture or renderbuffer, which
// lives on while it is attached or in use, its wrapper with it.
void retireWebGLObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id);
// Drop every object wrapper: the context was lost, and its objects with it.
void forgetWebGLObjects(webgl::WebGL2RenderingContext* c);
// Detach every ArrayBuffer mapBufferRange handed out (webgl_buffers.cpp):
// the memory behind them is going away.
void detachWebGLMappings(webgl::WebGL2RenderingContext* c);
// The object getExtension(name) answers, the same one every time; `make`
// builds it the first time. ALLOCATES on first sight.
Value webglExtension(webgl::WebGL2RenderingContext* c, const std::string& name,
                     const std::function<Value()>& make);

// ALLOCATES (makeHandle). null for the -1 location, which is what three.js's
// `location === null` checks expect — where getUniformLocation answers null.
Value wrapUniformLocation(webgl::WebGL2RenderingContext* c, webgl::WebGLUniformLocation loc);

// Whether an argument is an object of another context, or of this one from
// before it was lost and restored: INVALID_OPERATION, which this raises, for
// every call but the is* ones. The leaf methods do not ask: the backend
// refuses a name it does not know, and no two contexts share one.
bool refusesForeignObject(webgl::WebGL2RenderingContext* c, std::span<const Value> args);
// What a call that was refused so answers.
Value refusedAnswer(std::string_view method);

// nullptr for null/undefined/foreign values and kind mismatches — id-0
// fail-soft, so a wrong argument is a no-op rather than a crash.
const HostClass& webglObjectClass(uint32_t kind);

extern HostClass g_webgl2RenderingContextClass;
extern HostClass g_webglRenderingContextClass;

const HostClass& webgl2RenderingContextHostClass();
const HostClass& webglRenderingContextHostClass();

inline WebGLCell* cellOf(Value v, uint32_t kind) noexcept {
    if (kind < WebGLCell::Buffer || kind > WebGLCell::Query) return nullptr;
    auto* cell = static_cast<WebGLCell*>(webglObjectClass(kind).unwrap(v));
    if (!cell || cell->kind != kind) return nullptr;
    return cell;
}

inline GLuint idOf(Value v, uint32_t kind) noexcept {
    auto* cell = cellOf(v, kind);
    return cell ? cell->id : 0;
}

inline webgl::WebGLUniformLocation locOf(Value v) noexcept {
    auto* cell = cellOf(v, WebGLCell::UniformLoc);
    if (!cell) return {-1, 0};
    return {cell->location, cell->program};
}

inline webgl::WebGLProgram programOf(Value v) noexcept { return {idOf(v, WebGLCell::Program)}; }
inline webgl::WebGLSampler samplerOf(Value v) noexcept { return {idOf(v, WebGLCell::Sampler)}; }

// ---------------------------------------------------------------------------
// The client
// ---------------------------------------------------------------------------

// What every call goes to: null while the context is lost.
inline webgl::WebGLClient* client(webgl::WebGL2RenderingContext* c) noexcept {
    return c ? c->client() : nullptr;
}

// A new object, `make(client, name)` telling the client of it. While the
// context is lost there is still an object to hold, no context's.
template <typename Make>
Value newWebGLObject(webgl::WebGL2RenderingContext* c, uint32_t kind, Make make) {
    const GLuint id = c->newObjectId();
    if (auto* cl = client(c)) make(*cl, id);
    return webglObject(c, kind, id);
}

// ---------------------------------------------------------------------------
// Context cell & fast-call methods
// ---------------------------------------------------------------------------

struct WebGLContextCell {
    webgl::WebGL2RenderingContext* context = nullptr;

    // Accessors (dom_globals_webgl.cpp)
    double drawingBufferWidth() const noexcept;
    double drawingBufferHeight() const noexcept;

    // State + draw calls (webgl_state.cpp)
    void viewport(double x, double y, double w, double h) noexcept;
    void scissor(double x, double y, double w, double h) noexcept;
    void clearColor(double r, double g, double b, double a) noexcept;
    void clearDepth(double d) noexcept;
    void clearStencil(double s) noexcept;
    void clear(double mask) noexcept;
    void enable(double cap) noexcept;
    void disable(double cap) noexcept;
    bool isEnabled(double cap) noexcept;
    void depthFunc(double func) noexcept;
    void depthMask(bool flag) noexcept;
    void depthRange(double zNear, double zFar) noexcept;
    void blendFunc(double sfactor, double dfactor) noexcept;
    void blendFuncSeparate(double srcRGB, double dstRGB, double srcAlpha, double dstAlpha) noexcept;
    void blendEquation(double mode) noexcept;
    void blendEquationSeparate(double modeRGB, double modeAlpha) noexcept;
    void blendColor(double r, double g, double b, double a) noexcept;
    void colorMask(bool r, bool g, bool b, bool a) noexcept;
    void stencilFunc(double func, double ref, double mask) noexcept;
    void stencilFuncSeparate(double face, double func, double ref, double mask) noexcept;
    void stencilOp(double fail, double zfail, double zpass) noexcept;
    void stencilOpSeparate(double face, double fail, double zfail, double zpass) noexcept;
    void stencilMask(double mask) noexcept;
    void stencilMaskSeparate(double face, double mask) noexcept;
    void cullFace(double mode) noexcept;
    void frontFace(double mode) noexcept;
    void polygonOffset(double factor, double units) noexcept;
    void sampleCoverage(double value, bool invert) noexcept;
    void lineWidth(double width) noexcept;
    void pixelStorei(double pname, double param) noexcept;
    double getError() noexcept;
    void flush() noexcept;
    void finish() noexcept;
    void hint(double target, double mode) noexcept;
    void drawArrays(double mode, double first, double count) noexcept;
    void drawElements(double mode, double count, double type, double offset) noexcept;
    void drawArraysInstanced(double mode, double first, double count, double instanceCount) noexcept;
    void drawElementsInstanced(double mode, double count, double type, double offset, double instanceCount) noexcept;
    void drawRangeElements(double mode, double start, double end, double count, double type, double offset) noexcept;

    // Buffers, VAOs, vertex attributes (webgl_buffers.cpp)
    void bindBuffer(double target, Value buf) noexcept;
    void bufferSubData(double target, double dstOffset, ev::BufferView data, double srcOffset,
                       double length) noexcept;
    void copyBufferSubData(double readTarget, double writeTarget, double readOffset, double writeOffset,
                           double size) noexcept;
    void bindBufferBase(double target, double index, Value buf) noexcept;
    void bindBufferRange(double target, double index, Value buf, double offset, double size) noexcept;
    void bindVertexArray(Value vao) noexcept;
    void vertexAttribPointer(double index, double size, double type, bool normalized, double stride,
                             double offset) noexcept;
    void vertexAttribIPointer(double index, double size, double type, double stride, double offset) noexcept;
    void enableVertexAttribArray(double index) noexcept;
    void disableVertexAttribArray(double index) noexcept;
    void vertexAttribDivisor(double index, double divisor) noexcept;
    void vertexAttribI4i(double index, double x, double y, double z, double w) noexcept;
    void vertexAttribI4ui(double index, double x, double y, double z, double w) noexcept;
    void vertexAttribI4iv(double index, ev::Int32List data) noexcept;
    void vertexAttribI4uiv(double index, ev::Uint32List data) noexcept;
    void vertexAttrib1f(double index, double x) noexcept;
    void vertexAttrib2f(double index, double x, double y) noexcept;
    void vertexAttrib3f(double index, double x, double y, double z) noexcept;
    void vertexAttrib4f(double index, double x, double y, double z, double w) noexcept;
    void vertexAttrib1fv(double index, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void vertexAttrib2fv(double index, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void vertexAttrib3fv(double index, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void vertexAttrib4fv(double index, ev::Float32List data, double srcOffset, double srcLength) noexcept;

    // Shaders, programs, scalar/vector/matrix uniforms (webgl_shaders.cpp)
    void useProgram(Value prog) noexcept;
    void uniformBlockBinding(Value prog, double blockIndex, double blockBinding) noexcept;
    void uniform1f(Value loc, double x) noexcept;
    void uniform2f(Value loc, double x, double y) noexcept;
    void uniform3f(Value loc, double x, double y, double z) noexcept;
    void uniform4f(Value loc, double x, double y, double z, double w) noexcept;
    void uniform1i(Value loc, double x) noexcept;
    void uniform2i(Value loc, double x, double y) noexcept;
    void uniform3i(Value loc, double x, double y, double z) noexcept;
    void uniform4i(Value loc, double x, double y, double z, double w) noexcept;
    void uniform1ui(Value loc, double x) noexcept;
    void uniform2ui(Value loc, double x, double y) noexcept;
    void uniform3ui(Value loc, double x, double y, double z) noexcept;
    void uniform4ui(Value loc, double x, double y, double z, double w) noexcept;
    void uniform1fv(Value loc, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniform2fv(Value loc, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniform3fv(Value loc, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniform4fv(Value loc, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniform1iv(Value loc, ev::Int32List data, double srcOffset, double srcLength) noexcept;
    void uniform2iv(Value loc, ev::Int32List data, double srcOffset, double srcLength) noexcept;
    void uniform3iv(Value loc, ev::Int32List data, double srcOffset, double srcLength) noexcept;
    void uniform4iv(Value loc, ev::Int32List data, double srcOffset, double srcLength) noexcept;
    void uniform1uiv(Value loc, ev::Uint32List data, double srcOffset, double srcLength) noexcept;
    void uniform2uiv(Value loc, ev::Uint32List data, double srcOffset, double srcLength) noexcept;
    void uniform3uiv(Value loc, ev::Uint32List data, double srcOffset, double srcLength) noexcept;
    void uniform4uiv(Value loc, ev::Uint32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix2fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix3fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix4fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix2x3fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix3x2fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix2x4fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix4x2fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix3x4fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;
    void uniformMatrix4x3fv(Value loc, bool transpose, ev::Float32List data, double srcOffset, double srcLength) noexcept;

    // Textures & samplers (webgl_textures.cpp)
    void activeTexture(double texture) noexcept;
    void bindTexture(double target, Value tex) noexcept;
    void texParameteri(double target, double pname, double param) noexcept;
    void texParameterf(double target, double pname, double param) noexcept;
    void texStorage2D(double target, double levels, double internalformat, double width, double height) noexcept;
    void texStorage3D(double target, double levels, double internalformat, double width, double height,
                      double depth) noexcept;
    void generateMipmap(double target) noexcept;
    void copyTexImage2D(double target, double level, double internalformat, double x, double y, double width,
                        double height, double border) noexcept;
    void copyTexSubImage2D(double target, double level, double xoffset, double yoffset, double x, double y,
                           double width, double height) noexcept;
    void copyTexSubImage3D(double target, double level, double xoffset, double yoffset, double zoffset, double x,
                           double y, double width, double height) noexcept;
    void bindSampler(double unit, Value sampler) noexcept;
    void samplerParameteri(Value sampler, double pname, double param) noexcept;
    void samplerParameterf(Value sampler, double pname, double param) noexcept;

    // Framebuffers & renderbuffers (webgl_framebuffers.cpp)
    void bindFramebuffer(double target, Value fb) noexcept;
    void framebufferTexture2D(double target, double attachment, double textarget, Value tex, double level) noexcept;
    void framebufferTextureLayer(double target, double attachment, Value tex, double level, double layer) noexcept;
    void framebufferRenderbuffer(double target, double attachment, double rbTarget, Value rb) noexcept;
    void readBuffer(double src) noexcept;
    void drawBuffers(ev::Uint32List buffers) noexcept;
    void clearBufferfv(double buffer, double drawbuffer, ev::Float32List values, double srcOffset) noexcept;
    void clearBufferiv(double buffer, double drawbuffer, ev::Int32List values, double srcOffset) noexcept;
    void clearBufferuiv(double buffer, double drawbuffer, ev::Uint32List values, double srcOffset) noexcept;
    void clearBufferfi(double buffer, double drawbuffer, double depth, double stencil) noexcept;
    void blitFramebuffer(double srcX0, double srcY0, double srcX1, double srcY1, double dstX0, double dstY0,
                         double dstX1, double dstY1, double mask, double filter) noexcept;
    void invalidateFramebuffer(double target, ev::Uint32List attachments) noexcept;
    void invalidateSubFramebuffer(double target, ev::Uint32List attachments, double x, double y,
                                  double width, double height) noexcept;
    void bindRenderbuffer(double target, Value rb) noexcept;
    void renderbufferStorage(double target, double internalformat, double width, double height) noexcept;
    void renderbufferStorageMultisample(double target, double samples, double internalformat, double width,
                                        double height) noexcept;

    // Queries & sync (webgl_queries.cpp)
    void waitSync(Value sync, double flags, double timeout) noexcept;
    void beginQuery(double target, Value query) noexcept;
    void endQuery(double target) noexcept;

    // Transform feedback (webgl_transform_feedback.cpp)
    void bindTransformFeedback(double target, Value tf) noexcept;
    void beginTransformFeedback(double primitiveMode) noexcept;
    void endTransformFeedback() noexcept;
    void pauseTransformFeedback() noexcept;
    void resumeTransformFeedback() noexcept;
};

// The context a WebGL2RenderingContext / WebGLRenderingContext object stands
// for; nullptr for any other value.
inline webgl::WebGL2RenderingContext* contextOf(Value v) noexcept {
    auto* cell = static_cast<WebGLContextCell*>(g_webgl2RenderingContextClass.unwrap(v));
    if (!cell) cell = static_cast<WebGLContextCell*>(g_webglRenderingContextClass.unwrap(v));
    return cell ? cell->context : nullptr;
}

// WebGL 1 (webgl1.cpp). Whether `name` is a member WebGL2RenderingContext
// has and WebGLRenderingContext has not.
bool isWebGL2OnlyName(std::string_view name);
// Whether `value` is the value of a WebGL 2 constant and of no WebGL 1 one
// (webgl_constants.cpp).
bool isWebGL2OnlyEnum(uint32_t value);
// Delete the WebGL 2 methods and accessors from a prototype the family
// installers built (WebGLRenderingContext's).
void removeWebGL2OnlyMethods(Value proto);
// For a WebGL 1 context, the texture enums WebGL 1 extensions name
// (HALF_FLOAT_OES, SRGB_EXT, SRGB_ALPHA_EXT) as the WebGL 2 ones they are;
// nothing for a WebGL 2 context. Any pointer may be null.
void webgl1TexFormat(webgl::WebGL2RenderingContext* c, uint32_t* internalformat, uint32_t* format, uint32_t* type);
// The argument kinds WebGL 1 accepts fewer enums for than WebGL 2.
enum class WebGL1Enum : uint8_t {
    Pname, Cap, PixelStore, TexParameter,  // a WebGL 2 name: INVALID_ENUM
    BufferTarget, TextureTarget, FramebufferTarget, Attachment, AttachmentPname, BlendEquation, Hint, RenderbufferFormat, TexType,
    TexInternalFormat,  // not an ES 2.0 format: INVALID_VALUE
};
// For a WebGL 1 context, whether `value` is refused as an argument of `kind`
// (the extensions enabled so far admit theirs); a refusal records its error
// on the context. Always false for WebGL 2.
bool webgl1Refuses(webgl::WebGL2RenderingContext* c, WebGL1Enum kind, uint32_t value);
// Whether getExtension(name) has answered an object on this context.
bool webglExtensionEnabled(webgl::WebGL2RenderingContext* c, const std::string& name);
// Whether any has: those objects name the context by its address.
bool webglGaveExtensions(webgl::WebGL2RenderingContext* c);
// getContext's WebGLContextAttributes (dom_canvas.cpp). False for a
// powerPreference that is none, a TypeError.
bool contextAttributesOf(Value options, webgl::ContextAttributes& out);
// The members of a WebGL 1 extension (makeExtension's part for them); false
// for a name that is not one.
bool makeWebGL1Extension(webgl::WebGL2RenderingContext* c, const std::string& name, ObjectBuilder& o);

// ---------------------------------------------------------------------------
// Prototype binder shared across WebGL2RenderingContext & WebGLRenderingContext
// ---------------------------------------------------------------------------

template <HostClass* HcPtr>
struct WebGLProtoBinder {
    ev::ClassBinding<WebGLContextCell, HcPtr>& cls;
    bool webgl1 = false;

    template <auto MethodPtr>
    void method(const char* name, int32_t jsLengthOverride = -1) {
        if (webgl1 && isWebGL2OnlyName(name)) return;
        cls.template method<MethodPtr>(name, jsLengthOverride);
    }

    template <auto GetPtr>
    void prop(const char* name) {
        if (webgl1 && isWebGL2OnlyName(name)) return;
        cls.template prop<GetPtr>(name);
    }

    template <typename F>
    void raw(const char* name, uint32_t arity, F fn) {
        if (webgl1 && isWebGL2OnlyName(name)) return;
        const bool predicate = std::string_view(name).starts_with("is");
        cls.rawMethod(name, arity, [fn, name, predicate](Value self, std::span<const Value> a) mutable -> Value {
            auto* cell = static_cast<WebGLContextCell*>(HcPtr->unwrap(self));
            if (!cell || !cell->context) return ev::throwTypeError("Illegal invocation");
            if (!predicate && refusesForeignObject(cell->context, a)) return refusedAnswer(name);
            return fn(cell->context, a);
        });
    }
};

// The families of WebGL2RenderingContext / WebGLRenderingContext prototypes.
void installWebGLConstants(ObjectBuilder& b, bool webgl1 = false);
void installWebGLConstants(const HostClass& cls, bool webgl1 = false);

template <HostClass* HcPtr> void installWebGLState(WebGLProtoBinder<HcPtr>& b);
template <HostClass* HcPtr> void installWebGLBuffers(WebGLProtoBinder<HcPtr>& b);
template <HostClass* HcPtr> void installWebGLShaders(WebGLProtoBinder<HcPtr>& b);
template <HostClass* HcPtr> void installWebGLTextures(WebGLProtoBinder<HcPtr>& b);
template <HostClass* HcPtr> void installWebGLFramebuffers(WebGLProtoBinder<HcPtr>& b);
template <HostClass* HcPtr> void installWebGLQueries(WebGLProtoBinder<HcPtr>& b);
template <HostClass* HcPtr> void installWebGLTransformFeedback(WebGLProtoBinder<HcPtr>& b);

// The context's object: a WebGL2RenderingContext / WebGLRenderingContext
// instance for `c`, whose one own property, `canvas`, is `canvasValue`.
Value createWebGLContextValue(webgl::WebGL2RenderingContext* c, Value canvasValue);
void installWebGLObjectClasses();
void installWebGLGlobals();

}  // namespace bro::bronze_host
