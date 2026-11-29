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
// spec says a lost context answers: null for objects and queries, false for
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

#include "webgl/vulkan/webgl_vk_context.h"
#include "webgl/webgl2_context.h"
#include "webgl/webgl_objects.h"
#include "webgl/webgl_types.h"

#include <functional>
#include <string>
#include <type_traits>

namespace bro::bronze_host {

using WebGLBackend = webgl::vk::WebGLVkContext;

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
};

// The one wrapper a live object has, so everything that answers the object —
// its create call, getParameter(*_BINDING), getQuery,
// getFramebufferAttachmentParameter — answers the same value (WebGL's ===
// identity). Held from creation until the object is deleted or the context
// is torn down. null for id 0. ALLOCATES on first sight.
Value webglObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id, GLenum shaderType = 0);
// Drop the wrapper of a deleted object; a later lookup makes a new one.
void forgetWebGLObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id);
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
Value wrapUniformLocation(webgl::WebGLUniformLocation loc);

// nullptr for null/undefined/foreign values and kind mismatches — id-0
// fail-soft, so a wrong argument is a no-op rather than a crash.
const HostClass& webglObjectClass(uint32_t kind);
const HostClass& webgl2RenderingContextHostClass();
const HostClass& webglRenderingContextHostClass();

inline WebGLCell* cellOf(Value v, uint32_t kind) {
    if (kind < WebGLCell::Buffer || kind > WebGLCell::Query) return nullptr;
    auto* cell = static_cast<WebGLCell*>(webglObjectClass(kind).unwrap(v));
    if (!cell || cell->kind != kind) return nullptr;
    return cell;
}

inline GLuint idOf(Value v, uint32_t kind) {
    auto* cell = cellOf(v, kind);
    return cell ? cell->id : 0;
}

inline webgl::WebGLUniformLocation locOf(Value v) {
    auto* cell = cellOf(v, WebGLCell::UniformLoc);
    if (!cell) return {-1, 0};
    return {cell->location, cell->program};
}

inline webgl::WebGLProgram programOf(Value v) { return {idOf(v, WebGLCell::Program)}; }
inline webgl::WebGLSampler samplerOf(Value v) { return {idOf(v, WebGLCell::Sampler)}; }

// ---------------------------------------------------------------------------
// The client
// ---------------------------------------------------------------------------

// What every call goes to: null while the context is lost.
inline webgl::WebGLClient* client(webgl::WebGL2RenderingContext* c) { return c ? c->client() : nullptr; }

// ---------------------------------------------------------------------------
// Family installers
// ---------------------------------------------------------------------------

struct WebGLContextCell {
    webgl::WebGL2RenderingContext* context = nullptr;
};

// The context a WebGL2RenderingContext / WebGLRenderingContext object stands
// for; nullptr for any other value.
inline webgl::WebGL2RenderingContext* contextOf(Value v) {
    auto* cell = static_cast<WebGLContextCell*>(webgl2RenderingContextHostClass().unwrap(v));
    if (!cell) cell = static_cast<WebGLContextCell*>(webglRenderingContextHostClass().unwrap(v));
    return cell ? cell->context : nullptr;
}

// A method of WebGL2RenderingContext.prototype: `fn(c, args)` runs against
// the context `this` is, and a call on anything else is the TypeError a
// browser throws for one ("Illegal invocation").
//
// Every method is installed on the unified fast host-call path (ObjectBuilder::
// def): three.js makes ~15k of these calls a frame. Its contract holds for
// every family, the allocating ones included (create*, get*, getParameter,
// the uploads): the arguments in `a` stay current across allocations, and
// nothing here roots through bronze's runtime::Rooted<>.
template <typename F>
Value callWebGLMethod(F& fn, Value self, std::span<const Value> a) {
    webgl::WebGL2RenderingContext* c = contextOf(self);
    if (!c) return ev::throwTypeError("Illegal invocation");
    return fn(c, a);
}

template <typename F>
void defMethod(ObjectBuilder& b, const char* name, uint32_t arity, F fn) {
    if constexpr (std::is_empty_v<F> && std::is_default_constructible_v<F>) {
        // A captureless body (nearly all of them): the installed callable is
        // captureless too, so the function carries no boxed state to load.
        b.def(name, arity, [](Value self, std::span<const Value> a) -> Value {
            F body{};
            return callWebGLMethod(body, self, a);
        });
    } else {
        b.def(name, arity, [fn](Value self, std::span<const Value> a) mutable -> Value {
            return callWebGLMethod(fn, self, a);
        });
    }
}

// The families of WebGL2RenderingContext.prototype. dom_globals_webgl.cpp
// calls them in one fixed order; the order of the definitions inside each is
// likewise fixed, so the prototype's shape is reproducible run to run.
// `webgl1`: WebGLRenderingContext's, without the constants WebGL 2 added.
void installWebGLConstants(ObjectBuilder& b, bool webgl1 = false);
void installWebGLConstants(const HostClass& cls, bool webgl1 = false);
void installWebGLState(ObjectBuilder& b);
void installWebGLBuffers(ObjectBuilder& b);
void installWebGLShaders(ObjectBuilder& b);
void installWebGLTextures(ObjectBuilder& b);
void installWebGLFramebuffers(ObjectBuilder& b);
void installWebGLQueries(ObjectBuilder& b);
void installWebGLTransformFeedback(ObjectBuilder& b);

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
    BufferTarget, TextureTarget, FramebufferTarget, BlendEquation, Hint, RenderbufferFormat, TexType,
    TexInternalFormat,  // not an ES 2.0 format: INVALID_VALUE
};
// For a WebGL 1 context, whether `value` is refused as an argument of `kind`
// (the extensions enabled so far admit theirs); a refusal records its error
// on the context. Always false for WebGL 2.
bool webgl1Refuses(webgl::WebGL2RenderingContext* c, WebGL1Enum kind, uint32_t value);
// Whether getExtension(name) has answered an object on this context.
bool webglExtensionEnabled(webgl::WebGL2RenderingContext* c, const std::string& name);
// The members of a WebGL 1 extension (makeExtension's part for them); false
// for a name that is not one.
bool makeWebGL1Extension(webgl::WebGL2RenderingContext* c, const std::string& name, ObjectBuilder& o);

// The context's object: a WebGL2RenderingContext instance for `c`, whose one
// own property, `canvas`, is `canvasValue` (the host canvas object, so
// gl.canvas reads the live width/height). ALLOCATES.
Value createWebGLContextValue(webgl::WebGL2RenderingContext* c, Value canvasValue);
// The WebGLBuffer, WebGLTexture, ... WebGLUniformLocation interfaces, one per
// WebGLCell kind, installed into the current realm: no constructor, the
// prototype each object of that kind is born on.
void installWebGLObjectClasses();

const HostClass& webgl2RenderingContextHostClass();
const HostClass& webglRenderingContextHostClass();
void installWebGLGlobals();

}  // namespace bro::bronze_host
