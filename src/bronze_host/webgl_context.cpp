// The WebGL2 context object a program sees and the object wrappers it hands
// out. The context is a WebGL2RenderingContext instance: its methods,
// accessors and constants are the prototype's (dom_globals_webgl.cpp), and
// its one own property is `canvas`. Each object is an instance of its interface
// (WebGLBuffer, WebGLTexture, ... WebGLUniformLocation), born on that
// interface's prototype.

#include "bronze_host/webgl_internal.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_js_modules.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

uint64_t objectKey(uint32_t kind, GLuint id) { return static_cast<uint64_t>(kind) << 32 | id; }

void cellDtor(void* data) { delete static_cast<WebGLCell*>(data); }

// One interface per WebGLCell kind, indexed by the kind.
HostClass g_objectClasses[WebGLCell::Query + 1];
constexpr const char* kObjectClassNames[WebGLCell::Query + 1] = {
    nullptr,
    "WebGLBuffer",
    "WebGLTexture",
    "WebGLProgram",
    "WebGLShader",
    "WebGLFramebuffer",
    "WebGLRenderbuffer",
    "WebGLVertexArrayObject",
    "WebGLUniformLocation",
    "WebGLSampler",
    "WebGLSync",
    "WebGLTransformFeedback",
    "WebGLQuery",
};

// ALLOCATES (make).
Value makeCell(const WebGLCell& cell) {
    return g_objectClasses[cell.kind].make(new WebGLCell(cell), cellDtor);
}

void contextCellDtor(void* data) { delete static_cast<WebGLContextCell*>(data); }

// A context's wrappers: its objects by (kind, name), its extensions by name.
struct Wrappers {
    std::unordered_map<uint64_t, ev::Persistent> objects;
    std::vector<uint64_t> retired;   // of `objects`: deleted, and maybe still in use
    std::unordered_map<std::string, ev::Persistent> extensions;
    // A WebGL 1 context's vertex arrays (OES_vertex_array_object) are
    // WebGLVertexArrayObjectOES: no interface a page can name, as in Chromium.
    ev::Persistent vertexArrayOESProto;
    GLuint extensionsOwner = 0;   // the context's objectOwner() they were given under
};

// Its extensions: a context that was restored has given none but the one
// that restored it.
std::unordered_map<std::string, ev::Persistent>& extensionsOf(Wrappers& w, const webgl::WebGL2RenderingContext* c) {
    if (w.extensionsOwner != c->objectOwner()) {
        w.extensionsOwner = c->objectOwner();
        std::erase_if(w.extensions, [](const auto& e) { return e.first != "WEBGL_lose_context"; });
    }
    return w.extensions;
}
// Of this thread's contexts (a worker's OffscreenCanvas has them too).
std::unordered_map<webgl::WebGL2RenderingContext*, Wrappers>& wrappersMap() {
    static thread_local auto* m = new std::unordered_map<webgl::WebGL2RenderingContext*, Wrappers>();
    return *m;
}

Wrappers& wrappersOf(webgl::WebGL2RenderingContext* c) {
    auto& sw = wrappersMap();
    auto it = sw.find(c);
    if (it == sw.end()) {
        it = sw.emplace(c, Wrappers{}).first;
        c->addTeardownCallback([](webgl::WebGL2RenderingContext* ctx) { wrappersMap().erase(ctx); });
    }
    return it->second;
}

}  // namespace

Value webglObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id, GLenum shaderType) {
    if (id == 0 || !c) return ev::null();
    auto& objects = wrappersOf(c).objects;
    auto it = objects.find(objectKey(kind, id));
    if (it != objects.end()) return it->second.get();
    WebGLCell cell;
    cell.kind = kind;
    cell.id = id;
    cell.shaderType = shaderType;
    cell.owner = c->objectOwner();
    ev::Persistent wrapper(makeCell(cell));
    if (kind == WebGLCell::VertexArray && c->version() == 1) {
        Wrappers& w = wrappersOf(c);
        if (!ev::isObject(w.vertexArrayOESProto.get())) {
            w.vertexArrayOESProto.set(ev::createObject());
            setToStringTag(w.vertexArrayOESProto.get(), "WebGLVertexArrayObjectOES");
        }
        wrapper.set(ev::setPrototype(wrapper.get(), w.vertexArrayOESProto.get()));
    }
    Value v = wrapper.get();
    // (One made while the context is lost is nothing's name.)
    if (!c->isContextLost()) objects.insert_or_assign(objectKey(kind, id), std::move(wrapper));
    return v;
}

void forgetWebGLObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id) {
    auto& sw = wrappersMap();
    auto it = sw.find(c);
    if (it != sw.end()) it->second.objects.erase(objectKey(kind, id));
}

void retireWebGLObject(webgl::WebGL2RenderingContext* c, uint32_t kind, GLuint id) {
    auto it = wrappersMap().find(c);
    if (id == 0 || it == wrappersMap().end()) return;
    Wrappers& w = it->second;
    w.retired.push_back(objectKey(kind, id));
    // Asking what has gone waits for the backend: once for many.
    constexpr size_t kMany = 256;
    webgl::WebGLClient* const cl = client(c);
    if (w.retired.size() < kMany || !cl) return;
    std::vector<uint64_t> gone;
    cl->sync([&](WebGLBackend& gl) {
        for (const uint64_t key : w.retired) {
            const GLuint name = static_cast<GLuint>(key);
            const auto there = [&] {
                switch (key >> 32) {
                    case WebGLCell::Shader: return gl.isShader({name, 0}) != GL_FALSE;
                    case WebGLCell::Program: return gl.isProgram({name}) != GL_FALSE;
                    case WebGLCell::Buffer: return gl.holdsBuffer(name);
                    case WebGLCell::Texture: return gl.holdsTexture(name);
                    default: return gl.holdsRenderbuffer(name);
                }
            };
            if (!there()) gone.push_back(key);
        }
    });
    for (const uint64_t key : gone) w.objects.erase(key);
    std::erase_if(w.retired, [&w](uint64_t key) { return !w.objects.contains(key); });
}

void forgetWebGLObjects(webgl::WebGL2RenderingContext* c) {
    auto& sw = wrappersMap();
    auto it = sw.find(c);
    if (it == sw.end()) return;
    it->second.objects.clear();
    it->second.retired.clear();
}

Value webglExtension(webgl::WebGL2RenderingContext* c, const std::string& name,
                     const std::function<Value()>& make) {
    auto& extensions = extensionsOf(wrappersOf(c), c);
    auto it = extensions.find(name);
    if (it != extensions.end()) return it->second.get();
    ev::Persistent wrapper(make());
    Value v = wrapper.get();
    extensions.insert_or_assign(name, std::move(wrapper));
    return v;
}

bool webglExtensionEnabled(webgl::WebGL2RenderingContext* c, const std::string& name) {
    const auto& extensions = extensionsOf(wrappersOf(c), c);
    return extensions.find(name) != extensions.end();
}

bool webglGaveExtensions(webgl::WebGL2RenderingContext* c) {
    const auto it = wrappersMap().find(c);
    return it != wrappersMap().end() && !it->second.extensions.empty();
}

bool refusesForeignObject(webgl::WebGL2RenderingContext* c, std::span<const Value> args) {
    webgl::WebGLClient* const cl = client(c);
    if (!cl) return false;
    for (const Value v : args) {
        if (!ev::isObject(v)) continue;
        for (uint32_t kind = WebGLCell::Buffer; kind <= WebGLCell::Query; ++kind) {
            const WebGLCell* cell = cellOf(v, kind);
            if (!cell) continue;
            if (cell->owner == c->objectOwner()) break;
            cl->syntheticError(GL_INVALID_OPERATION);
            return true;
        }
    }
    return false;
}

Value refusedAnswer(std::string_view method) {
    if (method == "getAttribLocation" || method == "getFragDataLocation") return ev::fromDouble(-1);
    return method.starts_with("get") ? ev::null() : ev::undefined();
}

Value wrapUniformLocation(webgl::WebGL2RenderingContext* c, webgl::WebGLUniformLocation loc) {
    if (loc.location < 0) return ev::null();
    WebGLCell cell;
    cell.owner = c->objectOwner();
    cell.kind = WebGLCell::UniformLoc;
    cell.location = loc.location;
    cell.program = loc.program;
    return makeCell(cell);
}

void installWebGLObjectClasses() {
    for (uint32_t kind = WebGLCell::Buffer; kind <= WebGLCell::Query; ++kind)
        g_objectClasses[kind].install(kObjectClassNames[kind], 0, nullptr, nullptr);
}

const HostClass& webglObjectClass(uint32_t kind) {
    return (kind >= WebGLCell::Buffer && kind <= WebGLCell::Query)
               ? g_objectClasses[kind]
               : g_objectClasses[0];
}

Value createWebGLContextValue(webgl::WebGL2RenderingContext* c, Value canvasValue) {
    // The canvas object must survive the instance's allocation.
    ev::Persistent canvas(canvasValue);
    ensureWebGLGlobals();
    c->addTeardownCallback([](webgl::WebGL2RenderingContext* ctx) { detachWebGLMappings(ctx); });
    auto* cell = new WebGLContextCell;
    cell->context = c;
    const HostClass& cls = c->version() == 1 ? webglRenderingContextHostClass() : webgl2RenderingContextHostClass();
    ObjectBuilder b(cls.make(cell, contextCellDtor));
    // gl.canvas, an own data property as CanvasRenderingContext2D's is: the
    // real host canvas object, so three.js's reads of gl.canvas.width/height
    // see the live drawing buffer size. It is also the collector's edge from
    // the context to its canvas: a program holding the context holds the
    // canvas, as a plain property and no root.
    b.set("canvas", canvas.get());
    return b.get();
}

}  // namespace bro::bronze_host
