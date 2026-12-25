// Shaders, programs and uniforms for the surface three.js's program
// system drives: compile/link/introspect, uniform location lookup, scalar and
// vector uniform uploads, and the square matrix uploads WebGLUniforms leans
// on.
//
// Every call is encoded by the context's client. What a program or shader
// reports about itself is answered from what its last link or compile
// published to the client (webgl_client_async.h, webgl_program_lookup.h):
// the first such read after a link waits for that link, the rest are
// local. An object the client no longer holds (deleted, never made) is asked
// of the backend in a round trip, as is anything that is not link or
// compile state (DELETE_STATUS of a deleted object, VALIDATE_STATUS,
// ATTACHED_SHADERS, getAttachedShaders, the is* predicates).
//
// The *v upload paths read their data through floatData()/int32Data(): a
// typed array answers a borrowed bronze-heap pointer the client copies into
// the command in the next statement (nothing between them allocates); a
// plain JS array is copied into host storage first, because reading its
// elements goes through embed property reads, which allocate — the copy is
// what makes the pointer the client reads immune to that.

#include "bronze_host/webgl_internal.h"

#include "webgl/vulkan/webgl_program_lookup.h"

#include <algorithm>
#include <string>

namespace bro::bronze_host {

namespace {

using webgl::WebGLProgram;
using webgl::WebGLShader;

// Builds the {name, type, size} object getActiveUniform/getActiveAttrib
// answer — WebGLActiveInfo's shape. `info.name` is host memory, so it
// survives the allocations the object build performs.
Value makeActiveInfo(const webgl::WebGLActiveInfo& info) {
    if (info.name.empty() && info.type == 0) return ev::null();
    ObjectBuilder o;
    Value nameV = ev::fromUtf8(info.name);
    o.set("name", nameV);
    o.set("type", ev::fromDouble(info.type));
    o.set("size", ev::fromDouble(info.size));
    return o.get();
}

// The program's last link, or null when the client does not hold it (the
// caller asks the backend).
const webgl::ProgramLink* linkOf(webgl::WebGLClient* cl, GLuint program) { return cl->programLink(program); }

// A lookup's error goes down the ring, in order with the backend's.
void raise(webgl::WebGLClient* cl, GLenum err) {
    if (err != GL_NO_ERROR) cl->syntheticError(err);
}

// A variable's name no shader could give it, by its characters or its length
// (WebGL 1.0 6.20 and 6.24, WebGL 2.0 4.3.2): INVALID_VALUE.
bool refusesName(webgl::WebGL2RenderingContext* c, webgl::WebGLClient* cl, const std::string& name) {
    const bool valid = name.size() <= (c->version() == 1 ? 256u : 1024u) &&
                       std::all_of(name.begin(), name.end(), [](char ch) {
                           if (ch >= 32 && ch <= 126) return std::string_view("\"$`@\\'").find(ch) == std::string_view::npos;
                           return ch >= 9 && ch <= 13;
                       });
    if (!valid) cl->syntheticError(GL_INVALID_VALUE);
    return !valid;
}

// getProgramParameter of what a link leaves (and DELETE_STATUS, false for a
// program the client holds); false for a pname that is not one of those.
bool linkParameter(const webgl::ProgramLink& link, GLenum pname, GLint& out) {
    const webgl::vk::ProgramInterface& iface = *link.iface;
    switch (pname) {
        case GL_LINK_STATUS: out = link.linked ? GL_TRUE : GL_FALSE; return true;
        case GL_DELETE_STATUS: out = GL_FALSE; return true;
        case GL_ACTIVE_ATTRIBUTES: out = static_cast<GLint>(iface.attribs.size()); return true;
        case GL_ACTIVE_UNIFORMS: out = static_cast<GLint>(iface.uniforms.size()); return true;
        case GL_ACTIVE_UNIFORM_BLOCKS: out = static_cast<GLint>(iface.uniformBlocks.size()); return true;
        case GL_TRANSFORM_FEEDBACK_VARYINGS: out = static_cast<GLint>(iface.feedbackVaryings.size()); return true;
        case GL_TRANSFORM_FEEDBACK_BUFFER_MODE: out = static_cast<GLint>(iface.feedbackBufferMode); return true;
        case GL_TRANSFORM_FEEDBACK_VARYING_MAX_LENGTH: {
            size_t longest = 0;
            for (const auto& v : iface.feedbackVaryings) longest = std::max(longest, v.name.size() + 1);
            out = static_cast<GLint>(longest);
            return true;
        }
        default: return false;
    }
}

}  // namespace

void WebGLContextCell::useProgram(Value prog) noexcept {
    if (auto* cl = client(context)) cl->useProgram(WebGLProgram{idOf(prog, WebGLCell::Program)});
}

void WebGLContextCell::uniformBlockBinding(Value prog, double blockIndex, double blockBinding) noexcept {
    if (auto* cl = client(context))
        cl->uniformBlockBinding(WebGLProgram{idOf(prog, WebGLCell::Program)},
                                webglU32(blockIndex), webglU32(blockBinding));
}

namespace {

template <typename ElemT, typename ListT, typename Fn>
inline void dispatchUniformVec(webgl::WebGL2RenderingContext* context, Value loc, ListT data,
                               double srcOffset, double srcLength, size_t comps, Fn fn) noexcept {
    if (!data) return;
    size_t off = !std::isnan(srcOffset) ? static_cast<size_t>(webglU32(srcOffset)) : 0;
    if (off > data.count) off = data.count;
    size_t count = data.count - off;
    if (!std::isnan(srcLength)) {
        size_t l = static_cast<size_t>(webglU32(srcLength));
        if (l > 0 && l < count) count = l;
    }
    auto* cl = client(context);
    const size_t uniforms = count / comps;
    if (cl && uniforms > 0)
        (cl->*fn)(locOf(loc), static_cast<GLsizei>(uniforms),
                  reinterpret_cast<const ElemT*>(data.data + off), uniforms * comps);
}

template <typename Fn>
inline void dispatchUniformMat(webgl::WebGL2RenderingContext* context, Value loc, bool transpose,
                               ev::Float32List data, double srcOffset, double srcLength,
                               size_t comps, Fn fn) noexcept {
    if (!data) return;
    size_t off = !std::isnan(srcOffset) ? static_cast<size_t>(webglU32(srcOffset)) : 0;
    if (off > data.count) off = data.count;
    size_t count = data.count - off;
    if (!std::isnan(srcLength)) {
        size_t l = static_cast<size_t>(webglU32(srcLength));
        if (l > 0 && l < count) count = l;
    }
    auto* cl = client(context);
    const size_t uniforms = count / comps;
    if (cl && uniforms > 0)
        (cl->*fn)(locOf(loc), static_cast<GLsizei>(uniforms),
                  static_cast<GLboolean>(transpose ? GL_TRUE : GL_FALSE), data.data + off,
                  uniforms * comps);
}

}  // namespace

void WebGLContextCell::uniform1fv(Value loc, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformVec<GLfloat>(context, loc, d, o, l, 1, &webgl::WebGLClient::uniform1fv);
}
void WebGLContextCell::uniform2fv(Value loc, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformVec<GLfloat>(context, loc, d, o, l, 2, &webgl::WebGLClient::uniform2fv);
}
void WebGLContextCell::uniform3fv(Value loc, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformVec<GLfloat>(context, loc, d, o, l, 3, &webgl::WebGLClient::uniform3fv);
}
void WebGLContextCell::uniform4fv(Value loc, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformVec<GLfloat>(context, loc, d, o, l, 4, &webgl::WebGLClient::uniform4fv);
}
void WebGLContextCell::uniform1iv(Value loc, ev::Int32List d, double o, double l) noexcept {
    dispatchUniformVec<GLint>(context, loc, d, o, l, 1, &webgl::WebGLClient::uniform1iv);
}
void WebGLContextCell::uniform2iv(Value loc, ev::Int32List d, double o, double l) noexcept {
    dispatchUniformVec<GLint>(context, loc, d, o, l, 2, &webgl::WebGLClient::uniform2iv);
}
void WebGLContextCell::uniform3iv(Value loc, ev::Int32List d, double o, double l) noexcept {
    dispatchUniformVec<GLint>(context, loc, d, o, l, 3, &webgl::WebGLClient::uniform3iv);
}
void WebGLContextCell::uniform4iv(Value loc, ev::Int32List d, double o, double l) noexcept {
    dispatchUniformVec<GLint>(context, loc, d, o, l, 4, &webgl::WebGLClient::uniform4iv);
}
void WebGLContextCell::uniform1uiv(Value loc, ev::Uint32List d, double o, double l) noexcept {
    dispatchUniformVec<GLuint>(context, loc, d, o, l, 1, &webgl::WebGLClient::uniform1uiv);
}
void WebGLContextCell::uniform2uiv(Value loc, ev::Uint32List d, double o, double l) noexcept {
    dispatchUniformVec<GLuint>(context, loc, d, o, l, 2, &webgl::WebGLClient::uniform2uiv);
}
void WebGLContextCell::uniform3uiv(Value loc, ev::Uint32List d, double o, double l) noexcept {
    dispatchUniformVec<GLuint>(context, loc, d, o, l, 3, &webgl::WebGLClient::uniform3uiv);
}
void WebGLContextCell::uniform4uiv(Value loc, ev::Uint32List d, double o, double l) noexcept {
    dispatchUniformVec<GLuint>(context, loc, d, o, l, 4, &webgl::WebGLClient::uniform4uiv);
}
void WebGLContextCell::uniformMatrix2fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 4, &webgl::WebGLClient::uniformMatrix2fv);
}
void WebGLContextCell::uniformMatrix3fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 9, &webgl::WebGLClient::uniformMatrix3fv);
}
void WebGLContextCell::uniformMatrix4fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 16, &webgl::WebGLClient::uniformMatrix4fv);
}
void WebGLContextCell::uniformMatrix2x3fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 6, &webgl::WebGLClient::uniformMatrix2x3fv);
}
void WebGLContextCell::uniformMatrix3x2fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 6, &webgl::WebGLClient::uniformMatrix3x2fv);
}
void WebGLContextCell::uniformMatrix2x4fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 8, &webgl::WebGLClient::uniformMatrix2x4fv);
}
void WebGLContextCell::uniformMatrix4x2fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 8, &webgl::WebGLClient::uniformMatrix4x2fv);
}
void WebGLContextCell::uniformMatrix3x4fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 12, &webgl::WebGLClient::uniformMatrix3x4fv);
}
void WebGLContextCell::uniformMatrix4x3fv(Value loc, bool t, ev::Float32List d, double o, double l) noexcept {
    dispatchUniformMat(context, loc, t, d, o, l, 12, &webgl::WebGLClient::uniformMatrix4x3fv);
}

void WebGLContextCell::uniform1f(Value loc, double x) noexcept {
    if (auto* cl = client(context)) cl->uniform1f(locOf(loc), webglF32(x));
}

void WebGLContextCell::uniform2f(Value loc, double x, double y) noexcept {
    if (auto* cl = client(context)) cl->uniform2f(locOf(loc), webglF32(x), webglF32(y));
}

void WebGLContextCell::uniform3f(Value loc, double x, double y, double z) noexcept {
    if (auto* cl = client(context)) cl->uniform3f(locOf(loc), webglF32(x), webglF32(y), webglF32(z));
}

void WebGLContextCell::uniform4f(Value loc, double x, double y, double z, double w) noexcept {
    if (auto* cl = client(context))
        cl->uniform4f(locOf(loc), webglF32(x), webglF32(y), webglF32(z), webglF32(w));
}

void WebGLContextCell::uniform1i(Value loc, double x) noexcept {
    if (auto* cl = client(context)) cl->uniform1i(locOf(loc), webglI32(x));
}

void WebGLContextCell::uniform2i(Value loc, double x, double y) noexcept {
    if (auto* cl = client(context)) cl->uniform2i(locOf(loc), webglI32(x), webglI32(y));
}

void WebGLContextCell::uniform3i(Value loc, double x, double y, double z) noexcept {
    if (auto* cl = client(context)) cl->uniform3i(locOf(loc), webglI32(x), webglI32(y), webglI32(z));
}

void WebGLContextCell::uniform4i(Value loc, double x, double y, double z, double w) noexcept {
    if (auto* cl = client(context))
        cl->uniform4i(locOf(loc), webglI32(x), webglI32(y), webglI32(z), webglI32(w));
}

void WebGLContextCell::uniform1ui(Value loc, double x) noexcept {
    if (auto* cl = client(context)) cl->uniform1ui(locOf(loc), webglU32(x));
}

void WebGLContextCell::uniform2ui(Value loc, double x, double y) noexcept {
    if (auto* cl = client(context)) cl->uniform2ui(locOf(loc), webglU32(x), webglU32(y));
}

void WebGLContextCell::uniform3ui(Value loc, double x, double y, double z) noexcept {
    if (auto* cl = client(context)) cl->uniform3ui(locOf(loc), webglU32(x), webglU32(y), webglU32(z));
}

void WebGLContextCell::uniform4ui(Value loc, double x, double y, double z, double w) noexcept {
    if (auto* cl = client(context))
        cl->uniform4ui(locOf(loc), webglU32(x), webglU32(y), webglU32(z), webglU32(w));
}

template <HostClass* HcPtr>
void installWebGLShaders(WebGLProtoBinder<HcPtr>& b) {
    // --- Shaders ---
    b.raw("createShader", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const GLuint id = c->newObjectId();
        const GLenum type = u32At(a, 0);
        if (cl && !cl->newShader(id, type)) return ev::null();
        return webglObject(c, WebGLCell::Shader, id, type);
    });
    b.raw("deleteShader", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        if (cell) {
            const GLuint id = cell->id;
            if (auto* cl = client(c)) cl->dropShader(WebGLShader{id, cell->shaderType});
            retireWebGLObject(c, WebGLCell::Shader, id);
        }
        return ev::undefined();
    });
    b.raw("shaderSource", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        Value src = argAt(a, 1);
        if (cell && !ev::isObject(src)) {
            const WebGLShader s{cell->id, cell->shaderType};
            const std::string text = ev::toUtf8(src);
            if (auto* cl = client(c)) cl->setShaderSource(s, text);
        }
        return ev::undefined();
    });
    b.raw("getShaderSource", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        auto* cl = client(c);
        if (!cl || !cell) return ev::null();
        if (const std::string* src = cl->heldShaderSource(cell->id)) return ev::fromUtf8(*src);
        const WebGLShader s{cell->id, cell->shaderType};
        return ev::fromUtf8(cl->sync([s](WebGLBackend& gl) { return gl.getShaderSource(s); }));
    });
    b.raw("compileShader", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        auto* cl = client(c);
        if (cl && cell) cl->compileShader(WebGLShader{cell->id, cell->shaderType});
        return ev::undefined();
    });
    b.raw("getShaderParameter", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        auto* cl = client(c);
        if (!cl || !cell) return ev::null();
        const GLenum pname = u32At(a, 1);
        const WebGLShader s{cell->id, cell->shaderType};
        switch (pname) {
            case GL_COMPILE_STATUS:
                if (const webgl::ShaderCompile* compile = cl->shaderCompile(s.id)) return ev::fromBool(compile->compiled);
                [[fallthrough]];
            case GL_DELETE_STATUS:
                if (pname == GL_DELETE_STATUS && cl->heldShaderSource(s.id)) return ev::fromBool(false);
                return ev::fromBool(cl->sync([s, pname](WebGLBackend& gl) { return gl.getShaderParameter(s, pname); }) !=
                                    GL_FALSE);
            case GL_SHADER_TYPE:
                return ev::fromDouble(cell->shaderType);
            case GL_COMPLETION_STATUS_KHR:  // with KHR_parallel_shader_compile; never waits
                if (cl->extensionEnabled("KHR_parallel_shader_compile")) {
                    if (cl->heldShaderSource(s.id)) return ev::fromBool(cl->shaderSettled(s.id));
                    if (cl->sync([s, pname](WebGLBackend& gl) { return gl.getShaderParameter(s, pname); }) == GL_TRUE)
                        return ev::fromBool(true);
                }
                cl->syntheticError(GL_INVALID_ENUM);
                return ev::null();
            default:
                cl->syntheticError(GL_INVALID_ENUM);
                return ev::null();
        }
    });
    b.raw("getShaderInfoLog", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        auto* cl = client(c);
        if (!cl || !cell) return ev::null();
        if (const webgl::ShaderCompile* compile = cl->shaderCompile(cell->id)) return ev::fromUtf8(compile->infoLog);
        const WebGLShader s{cell->id, cell->shaderType};
        return ev::fromUtf8(cl->sync([s](WebGLBackend& gl) { return gl.getShaderInfoLog(s); }));
    });
    b.raw("isShader", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cell = cellOf(argAt(a, 0), WebGLCell::Shader);
        auto* cl = client(c);
        if (!cl || !cell) return ev::fromBool(false);
        const WebGLShader s{cell->id, cell->shaderType};
        return ev::fromBool(cl->sync([s](WebGLBackend& gl) { return gl.isShader(s); }) != GL_FALSE);
    });

    // --- Programs ---
    b.raw("createProgram", 0, [](webgl::WebGL2RenderingContext* c, std::span<const Value>) {
        return newWebGLObject(c, WebGLCell::Program, [](webgl::WebGLClient& cl, GLuint id) { cl.newProgram(id); });
    });
    b.raw("deleteProgram", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const GLuint id = idOf(argAt(a, 0), WebGLCell::Program);
        if (auto* cl = client(c)) cl->dropProgram(WebGLProgram{id});
        retireWebGLObject(c, WebGLCell::Program, id);
        return ev::undefined();
    });
    b.raw("attachShader", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* sh = cellOf(argAt(a, 1), WebGLCell::Shader);
        auto* cl = client(c);
        if (cl && sh)
            cl->attachShader(WebGLProgram{idOf(argAt(a, 0), WebGLCell::Program)}, WebGLShader{sh->id, sh->shaderType});
        return ev::undefined();
    });
    b.raw("detachShader", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* sh = cellOf(argAt(a, 1), WebGLCell::Shader);
        auto* cl = client(c);
        if (cl && sh)
            cl->detachShader(WebGLProgram{idOf(argAt(a, 0), WebGLCell::Program)}, WebGLShader{sh->id, sh->shaderType});
        return ev::undefined();
    });
    b.raw("getAttachedShaders", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        std::vector<GLuint> ids;
        std::vector<GLenum> types;
        cl->sync([&](WebGLBackend& gl) {
            ids = gl.attachedShaders(p);
            for (GLuint id : ids) types.push_back(static_cast<GLenum>(gl.getShaderParameter({id, 0}, GL_SHADER_TYPE)));
        });
        return hostArrayOf(ids.size(),
                           [&](size_t i) { return webglObject(c, WebGLCell::Shader, ids[i], types[i]); });
    });
    b.raw("linkProgram", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        if (auto* cl = client(c)) cl->linkProgram(WebGLProgram{idOf(argAt(a, 0), WebGLCell::Program)});
        return ev::undefined();
    });
    b.raw("validateProgram", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        if (auto* cl = client(c)) cl->validateProgram(WebGLProgram{idOf(argAt(a, 0), WebGLCell::Program)});
        return ev::undefined();
    });
    b.template method<&WebGLContextCell::useProgram>("useProgram");
    b.raw("getProgramParameter", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        const GLenum pname = u32At(a, 1);
        GLint value = 0;
        if (pname == GL_COMPLETION_STATUS_KHR && !cl->holdsProgram(p.id)) {
            // Not the client's (deleted, never made): the backend's answer.
        } else if (pname == GL_COMPLETION_STATUS_KHR) {
            // Never waits: KHR_parallel_shader_compile's whole point.
            if (cl->extensionEnabled("KHR_parallel_shader_compile")) return ev::fromBool(cl->programSettled(p.id));
            cl->syntheticError(GL_INVALID_ENUM);
            return ev::fromBool(false);
        }
        const webgl::ProgramLink* link =
            pname == GL_COMPLETION_STATUS_KHR || pname == GL_VALIDATE_STATUS || pname == GL_ATTACHED_SHADERS
                ? nullptr
                : cl->programLink(p.id);
        if (link) {
            if (!linkParameter(*link, pname, value)) {
                cl->syntheticError(GL_INVALID_ENUM);
                return ev::fromDouble(0);
            }
        } else {
            value = cl->sync([p, pname](WebGLBackend& gl) { return gl.getProgramParameter(p, pname); });
        }
        switch (pname) {
            case GL_LINK_STATUS:
            case GL_DELETE_STATUS:
            case GL_VALIDATE_STATUS:
            case GL_COMPLETION_STATUS_KHR:
                return ev::fromBool(value != 0);
            default:
                return ev::fromDouble(value);
        }
    });
    b.raw("getProgramInfoLog", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id)) return ev::fromUtf8(link->infoLog);
        return ev::fromUtf8(cl->sync([p](WebGLBackend& gl) { return gl.getProgramInfoLog(p); }));
    });
    b.raw("isProgram", 1, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        return ev::fromBool(cl && cl->sync([p](WebGLBackend& gl) { return gl.isProgram(p); }) != GL_FALSE);
    });

    // --- Locations and introspection: from the program's last link ---
    b.raw("bindAttribLocation", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        Value name = argAt(a, 2);
        if (ev::isObject(name)) return ev::undefined();
        const std::string n = ev::toUtf8(name);
        if (auto* cl = client(c); cl && !refusesName(c, cl, n))
            cl->bindAttribLocation(WebGLProgram{idOf(argAt(a, 0), WebGLCell::Program)}, u32At(a, 1), n);
        return ev::undefined();
    });
    b.raw("getAttribLocation", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        Value name = argAt(a, 1);
        if (!client(c) || ev::isObject(name)) return ev::fromDouble(-1);
        const std::string n = ev::toUtf8(name);
        auto* cl = client(c);  // converting the name may have run script that lost the context
        if (!cl || refusesName(c, cl, n)) return ev::fromDouble(-1);
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id)) {
            if (!link->linked) {
                cl->syntheticError(GL_INVALID_OPERATION);
                return ev::fromDouble(-1);
            }
            return ev::fromDouble(webgl::vk::lookupAttribLocation(*link->iface, n));
        }
        return ev::fromDouble(cl->sync([&](WebGLBackend& gl) { return gl.getAttribLocation(p, n); }));
    });
    b.raw("getFragDataLocation", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        Value name = argAt(a, 1);
        if (!client(c) || ev::isObject(name)) return ev::fromDouble(-1);
        const std::string n = ev::toUtf8(name);
        auto* cl = client(c);
        if (!cl) return ev::fromDouble(-1);
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id)) {
            if (!link->linked) {
                cl->syntheticError(GL_INVALID_OPERATION);
                return ev::fromDouble(-1);
            }
            return ev::fromDouble(webgl::vk::lookupFragDataLocation(*link->iface, n));
        }
        return ev::fromDouble(cl->sync([&](WebGLBackend& gl) { return gl.getFragDataLocation(p, n); }));
    });
    b.raw("getUniformLocation", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        Value name = argAt(a, 1);
        if (!client(c) || ev::isObject(name)) return ev::null();
        const std::string n = ev::toUtf8(name);
        auto* cl = client(c);
        if (!cl || refusesName(c, cl, n)) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id)) {
            if (!link->linked) {
                cl->syntheticError(GL_INVALID_OPERATION);
                return ev::null();
            }
            return wrapUniformLocation(c, {webgl::vk::lookupUniformLocation(*link->iface, n), p.id});
        }
        return wrapUniformLocation(c, cl->sync([&](WebGLBackend& gl) { return gl.getUniformLocation(p, n); }));
    });
    b.raw("getActiveAttrib", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        const GLuint index = u32At(a, 1);
        webgl::WebGLActiveInfo info{"", 0, 0};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id))
            raise(cl, webgl::vk::lookupActiveAttrib(*link->iface, index, info));
        else
            info = cl->sync([&](WebGLBackend& gl) { return gl.getActiveAttrib(p, index); });
        return makeActiveInfo(info);
    });
    b.raw("getActiveUniform", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        const GLuint index = u32At(a, 1);
        webgl::WebGLActiveInfo info{"", 0, 0};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id))
            raise(cl, webgl::vk::lookupActiveUniform(*link->iface, index, info));
        else
            info = cl->sync([&](WebGLBackend& gl) { return gl.getActiveUniform(p, index); });
        return makeActiveInfo(info);
    });
    b.raw("getUniformBlockIndex", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        Value name = argAt(a, 1);
        if (!client(c) || ev::isObject(name)) return ev::fromDouble(4294967295.0);  // INVALID_INDEX
        const std::string n = ev::toUtf8(name);
        auto* cl = client(c);
        if (!cl) return ev::fromDouble(4294967295.0);
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        if (const webgl::ProgramLink* link = linkOf(cl, p.id))
            return ev::fromDouble(webgl::vk::lookupUniformBlockIndex(*link->iface, n));
        return ev::fromDouble(cl->sync([&](WebGLBackend& gl) { return gl.getUniformBlockIndex(p, n); }));
    });
    b.raw("getActiveUniformBlockName", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram p{idOf(argAt(a, 0), WebGLCell::Program)};
        const GLuint index = u32At(a, 1);
        std::string name;
        if (const webgl::ProgramLink* link = linkOf(cl, p.id))
            raise(cl, webgl::vk::lookupUniformBlockName(*link->iface, index, name));
        else
            name = cl->sync([&](WebGLBackend& gl) { return gl.getActiveUniformBlockName(p, index); });
        return ev::fromUtf8(name);
    });
    b.raw("getUniformIndices", 2, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const WebGLProgram prog{idOf(argAt(a, 0), WebGLCell::Program)};
        Value namesVal = argAt(a, 1);
        if (!client(c) || !ev::isObject(namesVal)) return ev::null();
        ev::Persistent root(namesVal);
        Value lenV = ev::getProperty(root.get(), "length");
        if (ev::isUndefined(lenV) || ev::isObject(lenV)) return ev::null();
        uint32_t n = 0;
        if (!lengthWithin(ev::toDouble(lenV), kMaxHostListLength, n)) return ev::null();
        std::vector<std::string> names;
        names.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            names.push_back(ev::toUtf8(ev::getElement(root.get(), i)));
        }
        // Re-fetched: a property getter on the list may have lost the context.
        auto* cl = client(c);
        if (!cl) return ev::null();
        std::vector<GLuint> indices;
        if (const webgl::ProgramLink* link = linkOf(cl, prog.id))
            indices = webgl::vk::lookupUniformIndices(*link->iface, names);
        else
            indices = cl->sync([&](WebGLBackend& gl) { return gl.getUniformIndices(prog, names); });
        return hostArrayOf(indices.size(), [&indices](size_t i) { return ev::fromDouble(indices[i]); });
    });
    b.raw("getActiveUniforms", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        const WebGLProgram prog{idOf(argAt(a, 0), WebGLCell::Program)};
        uint32_t pname = u32At(a, 2);
        SmallBuffer<uint32_t, 64> storage;
        const uint32_t* data = nullptr;
        size_t count = 0;
        if (!uint32Data(argAt(a, 1), storage, &data, &count)) return ev::null();
        auto* cl = client(c);
        if (!cl) return ev::null();
        const std::vector<GLuint> indices(data, data + count);
        std::vector<GLint> params;
        if (const webgl::ProgramLink* link = linkOf(cl, prog.id))
            raise(cl, webgl::vk::lookupActiveUniforms(*link->iface, indices, pname, params));
        else
            params = cl->sync([&](WebGLBackend& gl) { return gl.getActiveUniforms(prog, indices, pname); });
        return hostArrayOf(params.size(), [&params, pname](size_t i) {
            if (pname == 0x8A3E /* UNIFORM_IS_ROW_MAJOR */) {
                return ev::fromBool(params[i] != 0);
            }
            return ev::fromDouble(params[i]);
        });
    });
    b.raw("getActiveUniformBlockParameter", 3, [](webgl::WebGL2RenderingContext* c, std::span<const Value> a) {
        auto* cl = client(c);
        if (!cl) return ev::null();
        const WebGLProgram prog{idOf(argAt(a, 0), WebGLCell::Program)};
        uint32_t blockIndex = u32At(a, 1);
        uint32_t pname = u32At(a, 2);
        // UNIFORM_BLOCK_BINDING is program state (uniformBlockBinding), not
        // what the link left: the backend's.
        const webgl::ProgramLink* link = pname == GL_UNIFORM_BLOCK_BINDING ? nullptr : linkOf(cl, prog.id);
        switch (pname) {
            case 0x8A43: {  // UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES
                std::vector<GLint> indices =
                    link ? webgl::vk::lookupUniformBlockIndices(*link->iface, blockIndex)
                         : cl->sync([&](WebGLBackend& gl) { return gl.getActiveUniformBlockIndices(prog, blockIndex); });
                return hostArrayOf(indices.size(), [&indices](size_t i) {
                    return ev::fromDouble(static_cast<uint32_t>(indices[i]));
                });
            }
            default: {
                GLint value = 0;
                if (link)
                    raise(cl, webgl::vk::lookupUniformBlockParameter(*link->iface, blockIndex, pname, value));
                else
                    value = cl->sync(
                        [&](WebGLBackend& gl) { return gl.getActiveUniformBlockParameteri(prog, blockIndex, pname); });
                if (pname == 0x8A44 /* UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER */ ||
                    pname == 0x8A46 /* UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER */)
                    return ev::fromBool(value != 0);
                return ev::fromDouble(value);
            }
        }
    });
    b.template method<&WebGLContextCell::uniformBlockBinding>("uniformBlockBinding");

    // --- Scalar uniforms ---
    b.template method<&WebGLContextCell::uniform1f>("uniform1f");
    b.template method<&WebGLContextCell::uniform2f>("uniform2f");
    b.template method<&WebGLContextCell::uniform3f>("uniform3f");
    b.template method<&WebGLContextCell::uniform4f>("uniform4f");
    b.template method<&WebGLContextCell::uniform1i>("uniform1i");
    b.template method<&WebGLContextCell::uniform2i>("uniform2i");
    b.template method<&WebGLContextCell::uniform3i>("uniform3i");
    b.template method<&WebGLContextCell::uniform4i>("uniform4i");
    b.template method<&WebGLContextCell::uniform1ui>("uniform1ui");
    b.template method<&WebGLContextCell::uniform2ui>("uniform2ui");
    b.template method<&WebGLContextCell::uniform3ui>("uniform3ui");
    b.template method<&WebGLContextCell::uniform4ui>("uniform4ui");

    // --- Vector uniforms (fast-call TypedArray leaf methods, jsLen = 2) ---
    b.template method<&WebGLContextCell::uniform1fv>("uniform1fv", 2);
    b.template method<&WebGLContextCell::uniform2fv>("uniform2fv", 2);
    b.template method<&WebGLContextCell::uniform3fv>("uniform3fv", 2);
    b.template method<&WebGLContextCell::uniform4fv>("uniform4fv", 2);
    b.template method<&WebGLContextCell::uniform1iv>("uniform1iv", 2);
    b.template method<&WebGLContextCell::uniform2iv>("uniform2iv", 2);
    b.template method<&WebGLContextCell::uniform3iv>("uniform3iv", 2);
    b.template method<&WebGLContextCell::uniform4iv>("uniform4iv", 2);
    b.template method<&WebGLContextCell::uniform1uiv>("uniform1uiv", 2);
    b.template method<&WebGLContextCell::uniform2uiv>("uniform2uiv", 2);
    b.template method<&WebGLContextCell::uniform3uiv>("uniform3uiv", 2);
    b.template method<&WebGLContextCell::uniform4uiv>("uniform4uiv", 2);

    // --- Matrix uniforms (fast-call TypedArray leaf methods, jsLen = 3) ---
    b.template method<&WebGLContextCell::uniformMatrix2fv>("uniformMatrix2fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix3fv>("uniformMatrix3fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix4fv>("uniformMatrix4fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix2x3fv>("uniformMatrix2x3fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix3x2fv>("uniformMatrix3x2fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix2x4fv>("uniformMatrix2x4fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix4x2fv>("uniformMatrix4x2fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix3x4fv>("uniformMatrix3x4fv", 3);
    b.template method<&WebGLContextCell::uniformMatrix4x3fv>("uniformMatrix4x3fv", 3);
}

template void installWebGLShaders<&g_webgl2RenderingContextClass>(WebGLProtoBinder<&g_webgl2RenderingContextClass>&);
template void installWebGLShaders<&g_webglRenderingContextClass>(WebGLProtoBinder<&g_webglRenderingContextClass>&);

}  // namespace bro::bronze_host
