#pragma once

#include "render/vulkan_context.h"
#include "webgl/webgl_objects.h"
#include "webgl/vulkan/webgl_vk_types.h"
#include "webgl/vulkan/webgl_vk_caps.h"
#include "webgl/vulkan/webgl_vk_context_state.h"
#include "webgl/vulkan/webgl_vk_canvas.h"
#include "webgl/vulkan/webgl_vk_pipeline.h"
#include "webgl/vulkan/webgl_vk_stream.h"
#include "webgl/vulkan/webgl_vk_pixels.h"

#include <vulkan/vulkan.h>
#include "webgl/webgl_types.h"
#include <map>
#include <memory>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace bro::webgl::vk {

/// The WebGL2 API on Vulkan: every WebGL2RenderingContext call the JS
/// binding makes lands here, against this context's own state, objects and
/// drawing buffer (the canvas). Errors are recorded GL-style, the first one
/// pending until getError.
class WebGLVkContext {
public:
    /// `attributes` are those the context was granted (its drawing buffer's
    /// alpha, depth, stencil and preservation).
    ///
    /// Object names are the caller's: every create* takes the name the new
    /// object gets (one sequence for every kind, WebGL2RenderingContext's),
    /// so a client can hand a name out before the backend sees the call.
    /// `caps` is the device's snapshot (buildWebGLCaps), taken here when null.
    WebGLVkContext(int width, int height, render::VulkanContext& context, const ContextAttributes& attributes = {},
                   std::shared_ptr<const WebGLCaps> caps = nullptr);
    ~WebGLVkContext();

    /// What this device can do (getParameter's constants, the extensions).
    const WebGLCaps& caps() const { return *caps_; }

    WebGLVkContext(const WebGLVkContext&) = delete;
    WebGLVkContext& operator=(const WebGLVkContext&) = delete;

    /// Resize canvas attachments. The old ones are destroyed once this
    /// context's work so far and queue ticket `presentedTicket` (the last
    /// submission that may sample them: the presenter's) are done.
    void resize(int width, int height, uint64_t presentedTicket);

    /// Offscreen canvas manager.
    WebGLVkCanvas& canvas() { return canvas_; }
    const WebGLVkCanvas& canvas() const { return canvas_; }

    int canvasWidth() const { return static_cast<int>(canvas_.width()); }
    int canvasHeight() const { return static_cast<int>(canvas_.height()); }

    /// Read canvas color pixels as top-down RGBA bytes.
    bool readCanvasPixels(std::vector<uint8_t>& out);

    /// The compositor has shown the drawing buffer. Without
    /// preserveDrawingBuffer it is cleared before anything next draws to,
    /// reads or copies it (WebGL 1.0 2.2) — unless that is a clear() of all
    /// of it, which makes the clear redundant.
    void presented() { canvasClearPending_ = !preserveDrawingBuffer_; }
    /// Shown, and not used since: it reads as blank, though readCanvasPixels
    /// still answers what was shown.
    bool canvasClearDue() const { return canvasClearPending_; }
    /// Used since the last endFrame().
    bool canvasDrawn() const { return canvasFrontStale_; }

    /// A frame's end, for the compositor: the drawing buffer copied into the
    /// canvas's front when anything used it since the last copy, everything
    /// recorded submitted, and presented(). Answers the front, which the
    /// presenter may sample in any submission after this one.
    render::LayerImage endFrame();

    // =================================================================
    // WebGL2 API Commands
    // =================================================================

    // --- State ---
    void viewport(GLint x, GLint y, GLsizei w, GLsizei h);
    void scissor(GLint x, GLint y, GLsizei w, GLsizei h);
    void clearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
    void clearDepth(GLfloat depth);
    void clearStencil(GLint s);
    void clear(GLbitfield mask);
    void clearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat* values);
    void clearBufferiv(GLenum buffer, GLint drawbuffer, const GLint* values);
    void clearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint* values);
    void clearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil);
    void enable(GLenum cap);
    void disable(GLenum cap);
    GLboolean isEnabled(GLenum cap);
    void depthFunc(GLenum func);
    void depthMask(GLboolean flag);
    void depthRange(GLfloat zNear, GLfloat zFar);
    void blendFunc(GLenum sfactor, GLenum dfactor);
    void blendFuncSeparate(GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha);
    void blendEquation(GLenum mode);
    void blendEquationSeparate(GLenum modeRGB, GLenum modeAlpha);
    void blendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
    void colorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
    void stencilFunc(GLenum func, GLint ref, GLuint mask);
    void stencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask);
    void stencilOp(GLenum fail, GLenum zfail, GLenum zpass);
    void stencilOpSeparate(GLenum face, GLenum fail, GLenum zfail, GLenum zpass);
    void stencilMask(GLuint mask);
    void stencilMaskSeparate(GLenum face, GLuint mask);
    void cullFace(GLenum mode);
    void frontFace(GLenum mode);
    void lineWidth(GLfloat width);
    void polygonOffset(GLfloat factor, GLfloat units);
    // EXT_polygon_offset_clamp / WEBGL_polygon_mode.
    void polygonOffsetClamp(GLfloat factor, GLfloat units, GLfloat clamp);
    void polygonMode(GLenum face, GLenum mode);
    void sampleCoverage(GLfloat value, GLboolean invert);
    void hint(GLenum target, GLenum mode);
    GLenum getError();
    void setSyntheticError(GLenum err);
    void pixelStorei(GLenum pname, GLint param);
    GLint getPixelStorei(GLenum pname) const;

    GLint getParameterInt(GLenum pname);
    int64_t getParameterInt64(GLenum pname);  // the 64-bit limits (MAX_ELEMENT_INDEX, ...)
    GLfloat getParameterFloat(GLenum pname);
    GLboolean getParameterBool(GLenum pname);
    void getParameterInt2(GLenum pname, GLint* out);
    void getParameterInt4(GLenum pname, GLint* out);
    void getParameterFloat2(GLenum pname, GLfloat* out);
    void getParameterFloat4(GLenum pname, GLfloat* out);
    void getParameterBool4(GLenum pname, GLboolean* out);

    /// enableExtension is getExtension's: true when supported
    /// (caps().extensions), and the extension's enums are accepted from then
    /// on (a compressed-texture extension's formats, TIME_ELAPSED_EXT, ...).
    bool enableExtension(const std::string& name);
    /// WEBGL_debug_renderer_info's UNMASKED_VENDOR_WEBGL /
    /// UNMASKED_RENDERER_WEBGL (caps().unmasked*). False (INVALID_ENUM
    /// raised) until the extension is enabled.
    bool unmaskedRendererInfo(GLenum pname, std::string& out);
    /// KHR_parallel_shader_compile's maxShaderCompilerThreadsKHR: kept for
    /// getParameter, with no other effect (compiles are synchronous, so
    /// COMPLETION_STATUS_KHR is always true).
    void maxShaderCompilerThreads(GLuint count) { maxShaderCompilerThreads_ = count; }

    // --- Buffers ---
    WebGLBuffer createBuffer(GLuint id);
    void deleteBuffer(WebGLBuffer buf);
    GLboolean isBuffer(WebGLBuffer buf) const;  // true once bound
    bool bindBuffer(GLenum target, WebGLBuffer buf);  // false (with the error) when refused
    void bindBufferBase(GLenum target, GLuint index, WebGLBuffer buf);
    void bindBufferRange(GLenum target, GLuint index, WebGLBuffer buf, GLintptr offset, GLsizeiptr size);
    /// UNIFORM_BUFFER_START / UNIFORM_BUFFER_SIZE of an indexed binding.
    int64_t getIndexedBufferParameter(GLenum pname, GLuint index);
    void bufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage);
    void bufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data);
    /// bufferData / bufferSubData of `data`, which the call may keep as the
    /// buffer's CPU copy (when it replaces the whole contents), handing the
    /// old copy back in `data` (a swap: no copy). The client's pooled blobs.
    void bufferDataTake(GLenum target, std::vector<uint8_t>& data, GLenum usage);
    void bufferSubDataTake(GLenum target, GLintptr offset, std::vector<uint8_t>& data);
    void getBufferSubData(GLenum target, GLintptr srcByteOffset, void* dstData, GLsizeiptr length);
    void copyBufferSubData(GLenum readTarget, GLenum writeTarget, GLintptr readOffset, GLintptr writeOffset, GLsizeiptr size);
    void* mapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access);
    bool unmapBuffer(GLenum target);
    void flushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length);
    GLuint boundBuffer(GLenum target);
    int64_t boundBufferSize(GLenum target);
    /// BUFFER_SIZE / BUFFER_USAGE of the buffer bound to `target`.
    bool getBufferParameter(GLenum target, GLenum pname, GLint& out);

    void readPixelsToPBO(GLint x, GLint y, GLsizei width, GLsizei height,
                         GLenum format, GLenum type, GLintptr offset);

    // --- Shaders & Programs ---
    WebGLShader createShader(GLuint id, GLenum type);
    void deleteShader(WebGLShader s);
    void shaderSource(WebGLShader s, const std::string& src);
    essl::Limits shaderLimits();
    void compileShader(WebGLShader s);
    GLint getShaderParameter(WebGLShader s, GLenum pname);
    std::string getShaderInfoLog(WebGLShader s);
    std::string getShaderSource(WebGLShader s);
    std::string getCompiledSource(WebGLShader s);  // of what compiled last, empty if it did not
    GLboolean isShader(WebGLShader s) const;

    WebGLProgram createProgram(GLuint id);
    void deleteProgram(WebGLProgram p);
    GLboolean isProgram(WebGLProgram p) const;
    GLuint currentProgram() const { return currentProgramId_; }
    std::vector<GLuint> attachedShaders(WebGLProgram p) const;
    void attachShader(WebGLProgram p, WebGLShader s);
    void detachShader(WebGLProgram p, WebGLShader s);
    void linkProgram(WebGLProgram p);
    void useProgram(WebGLProgram p);
    GLint getProgramParameter(WebGLProgram p, GLenum pname);
    /// The program object `id` (deleted ones the backend still keeps
    /// included), null for none: what a link left, for the client.
    const VkProgramResource* programObject(GLuint id) const { return linkedProgram({id}); }
    /// VALIDATE_STATUS: linked, and no texture unit read by samplers of two types.
    void validateProgram(WebGLProgram p);
    /// The value at `loc` of `p`'s default block, or a sampler's unit.
    bool getUniform(WebGLProgram p, WebGLUniformLocation loc, GLValue& out);
    std::string getProgramInfoLog(WebGLProgram p);
    GLint getFragDataLocation(WebGLProgram p, const std::string& name);
    void bindAttribLocation(WebGLProgram p, GLuint index, const std::string& name);
    GLuint getUniformBlockIndex(WebGLProgram p, const std::string& name);
    void uniformBlockBinding(WebGLProgram p, GLuint blockIndex, GLuint bindingPoint);
    std::vector<GLuint> getUniformIndices(WebGLProgram p, const std::vector<std::string>& names);
    std::vector<GLint> getActiveUniforms(WebGLProgram p, const std::vector<GLuint>& indices, GLenum pname);
    GLint getActiveUniformBlockParameteri(WebGLProgram p, GLuint blockIndex, GLenum pname);
    std::vector<GLint> getActiveUniformBlockIndices(WebGLProgram p, GLuint blockIndex);
    std::string getActiveUniformBlockName(WebGLProgram p, GLuint blockIndex);
    WebGLActiveInfo getActiveAttrib(WebGLProgram p, GLuint index);
    WebGLActiveInfo getActiveUniform(WebGLProgram p, GLuint index);

    // --- Uniforms & Attributes ---
    GLint getAttribLocation(WebGLProgram p, const std::string& name);
    WebGLUniformLocation getUniformLocation(WebGLProgram p, const std::string& name);
    void uniform1f(WebGLUniformLocation loc, GLfloat v0);
    void uniform2f(WebGLUniformLocation loc, GLfloat v0, GLfloat v1);
    void uniform3f(WebGLUniformLocation loc, GLfloat v0, GLfloat v1, GLfloat v2);
    void uniform4f(WebGLUniformLocation loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3);
    void uniform1i(WebGLUniformLocation loc, GLint v0);
    void uniform2i(WebGLUniformLocation loc, GLint v0, GLint v1);
    void uniform3i(WebGLUniformLocation loc, GLint v0, GLint v1, GLint v2);
    void uniform4i(WebGLUniformLocation loc, GLint v0, GLint v1, GLint v2, GLint v3);
    void uniform1ui(WebGLUniformLocation loc, GLuint v0);
    void uniform2ui(WebGLUniformLocation loc, GLuint v0, GLuint v1);
    void uniform3ui(WebGLUniformLocation loc, GLuint v0, GLuint v1, GLuint v2);
    void uniform4ui(WebGLUniformLocation loc, GLuint v0, GLuint v1, GLuint v2, GLuint v3);
    void uniform1fv(WebGLUniformLocation loc, GLsizei count, const GLfloat* v);
    void uniform2fv(WebGLUniformLocation loc, GLsizei count, const GLfloat* v);
    void uniform3fv(WebGLUniformLocation loc, GLsizei count, const GLfloat* v);
    void uniform4fv(WebGLUniformLocation loc, GLsizei count, const GLfloat* v);
    void uniform1iv(WebGLUniformLocation loc, GLsizei count, const GLint* v);
    void uniform2iv(WebGLUniformLocation loc, GLsizei count, const GLint* v);
    void uniform3iv(WebGLUniformLocation loc, GLsizei count, const GLint* v);
    void uniform4iv(WebGLUniformLocation loc, GLsizei count, const GLint* v);
    void uniform1uiv(WebGLUniformLocation loc, GLsizei count, const GLuint* v);
    void uniform2uiv(WebGLUniformLocation loc, GLsizei count, const GLuint* v);
    void uniform3uiv(WebGLUniformLocation loc, GLsizei count, const GLuint* v);
    void uniform4uiv(WebGLUniformLocation loc, GLsizei count, const GLuint* v);
    void uniformMatrix2fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix3fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix4fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix2x3fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix3x2fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix2x4fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix4x2fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix3x4fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);
    void uniformMatrix4x3fv(WebGLUniformLocation loc, GLsizei count, GLboolean transpose, const GLfloat* value);

    // --- Vertex Arrays (VAO) ---
    WebGLVertexArrayObject createVertexArray(GLuint id);
    void deleteVertexArray(WebGLVertexArrayObject vao);
    bool bindVertexArray(WebGLVertexArrayObject vao);
    GLboolean isVertexArray(WebGLVertexArrayObject vao) const;  // true once bound
    GLuint currentVertexArray() const { return currentVaoId_; }
    void enableVertexAttribArray(GLuint index);
    void disableVertexAttribArray(GLuint index);
    void vertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized,
                             GLsizei stride, uintptr_t offset);
    void vertexAttribIPointer(GLuint index, GLint size, GLenum type,
                              GLsizei stride, uintptr_t offset);
    void vertexAttribDivisor(GLuint index, GLuint divisor);
    /// The current vertex array's attribute `index`, or its generic value.
    bool getVertexAttrib(GLuint index, GLenum pname, GLValue& out);
    GLintptr getVertexAttribOffset(GLuint index, GLenum pname);

    void vertexAttrib1f(GLuint index, GLfloat x);
    void vertexAttrib2f(GLuint index, GLfloat x, GLfloat y);
    void vertexAttrib3f(GLuint index, GLfloat x, GLfloat y, GLfloat z);
    void vertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
    void vertexAttrib1fv(GLuint index, const GLfloat* v);
    void vertexAttrib2fv(GLuint index, const GLfloat* v);
    void vertexAttrib3fv(GLuint index, const GLfloat* v);
    void vertexAttrib4fv(GLuint index, const GLfloat* v);
    void vertexAttribI4i(GLuint index, GLint x, GLint y, GLint z, GLint w);
    void vertexAttribI4ui(GLuint index, GLuint x, GLuint y, GLuint z, GLuint w);
    void vertexAttribI4iv(GLuint index, const GLint* v);
    void vertexAttribI4uiv(GLuint index, const GLuint* v);

    // --- Drawing ---
    void drawArrays(GLenum mode, GLint first, GLsizei count);
    void drawElements(GLenum mode, GLsizei count, GLenum type, uintptr_t offset);
    void drawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instanceCount);
    void drawElementsInstanced(GLenum mode, GLsizei count, GLenum type, uintptr_t offset, GLsizei instanceCount);
    void drawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, uintptr_t offset);

    // --- Textures ---
    // Uploads take the client bytes and how many there are: fewer than the
    // unpack state reads is INVALID_OPERATION. A null pointer defines the
    // image as zeros. With a PIXEL_UNPACK_BUFFER bound, the *FromPBO forms
    // read at a byte offset into it instead.
    WebGLTexture createTexture(GLuint id);
    void deleteTexture(WebGLTexture tex);
    void bindTexture(GLenum target, WebGLTexture tex);
    void activeTexture(GLenum texture);
    GLboolean isTexture(WebGLTexture tex) const;
    /// Whether the object is here, one deleted that another object names too.
    bool holdsBuffer(GLuint id) const { return buffers_.contains(id); }
    bool holdsTexture(GLuint id) const { return textures_.contains(id); }
    bool holdsRenderbuffer(GLuint id) const { return renderbuffers_.contains(id); }
    GLuint boundTexture(GLenum target) const;  // TEXTURE_BINDING_* of the active unit
    GLuint activeTextureUnit() const { return activeTextureUnit_; }
    void texParameteri(GLenum target, GLenum pname, GLint param);
    void texParameterf(GLenum target, GLenum pname, GLfloat param);
    /// getTexParameter: false (with the GL error) for an invalid query.
    using TexParameter = TexParameterValue;
    bool getTexParameter(GLenum target, GLenum pname, TexParameter& out);
    void texImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border,
                    GLenum format, GLenum type, const void* pixels, size_t size);
    void texSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height,
                       GLenum format, GLenum type, const void* pixels, size_t size);
    void texImage3D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                    GLsizei depth, GLint border, GLenum format, GLenum type, const void* pixels, size_t size);
    void texSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width,
                       GLsizei height, GLsizei depth, GLenum format, GLenum type, const void* pixels, size_t size);
    /// An image decoded from a DOM source (img, canvas, video, ImageBitmap,
    /// ImageData): tightly packed RGBA8 rows, top row first, as client data
    /// of RGBA / UNSIGNED_BYTE converted to `format` / `type`. For a 2D image
    /// width/height < 0 take the source's own size; a 3D one's images are
    /// under one another in the source.
    void texImageSource(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                        GLsizei depth, bool is3D, GLenum format, GLenum type, const uint8_t* rgba,
                        uint32_t srcWidth, uint32_t srcHeight, SourcePixelKind kind);
    void texSubImageSource(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width,
                           GLsizei height, GLsizei depth, bool is3D, GLenum format, GLenum type,
                           const uint8_t* rgba, uint32_t srcWidth, uint32_t srcHeight, SourcePixelKind kind);
    void texImage2DFromPBO(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                           GLint border, GLenum format, GLenum type, GLintptr offset);
    void texSubImage2DFromPBO(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                              GLsizei height, GLenum format, GLenum type, GLintptr offset);
    void texImage3DFromPBO(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                           GLsizei depth, GLint border, GLenum format, GLenum type, GLintptr offset);
    void texSubImage3DFromPBO(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                              GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type,
                              GLintptr offset);
    void texStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height);
    void texStorage3D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height,
                      GLsizei depth);
    // Compressed images are stored as they come: only the formats of the
    // extensions this device backs (compressedTextureFormats) are accepted.
    // A PBO source is `size` bytes at byte `offset` of the bound buffer.
    std::vector<GLint> compressedTextureFormats() const;
    void compressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                              GLint border, const void* data, size_t size);
    void compressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                                 GLsizei height, GLenum format, const void* data, size_t size);
    void compressedTexImage3D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                              GLsizei depth, GLint border, const void* data, size_t size);
    void compressedTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                                 GLsizei width, GLsizei height, GLsizei depth, GLenum format, const void* data,
                                 size_t size);
    void compressedTexImageFromPBO(GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                   GLsizei height, GLsizei depth, GLint border, GLsizei size, GLintptr offset,
                                   bool is3D);
    void compressedTexSubImageFromPBO(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                                      GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLsizei size,
                                      GLintptr offset, bool is3D);
    void copyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width,
                        GLsizei height, GLint border);
    void copyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y,
                           GLsizei width, GLsizei height);
    void copyTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLint x,
                           GLint y, GLsizei width, GLsizei height);
    void generateMipmap(GLenum target);

    // --- Samplers ---
    WebGLSampler createSampler(GLuint id);
    void deleteSampler(WebGLSampler s);
    void bindSampler(GLuint unit, WebGLSampler s);
    void samplerParameteri(WebGLSampler s, GLenum pname, GLint param);
    void samplerParameterf(WebGLSampler s, GLenum pname, GLfloat param);
    GLint getSamplerParameteri(WebGLSampler s, GLenum pname);
    GLfloat getSamplerParameterf(WebGLSampler s, GLenum pname);
    GLboolean isSampler(WebGLSampler s);
    GLuint boundSampler(GLuint unit) const { return unit < boundSamplers_.size() ? boundSamplers_[unit] : 0; }

    // --- Framebuffers & Renderbuffers ---
    WebGLFramebuffer createFramebuffer(GLuint id);
    void deleteFramebuffer(WebGLFramebuffer fb);
    void bindFramebuffer(GLenum target, WebGLFramebuffer fb);
    GLboolean isFramebuffer(WebGLFramebuffer fb) const;  // true once bound
    void framebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget,
                              WebGLTexture tex, GLint level);
    void framebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget,
                                 WebGLRenderbuffer rbo);
    void framebufferTextureLayer(GLenum target, GLenum attachment, WebGLTexture tex, GLint level, GLint layer);
    GLenum checkFramebufferStatus(GLenum target);
    void drawBuffers(GLsizei n, const GLenum* bufs);
    void readBuffer(GLenum src);
    /// Validated, and otherwise a hint the attachments' contents satisfy.
    void invalidateFramebuffer(GLenum target, std::span<const GLenum> attachments);
    void invalidateSubFramebuffer(GLenum target, std::span<const GLenum> attachments, GLint x, GLint y,
                                  GLsizei width, GLsizei height);
    void blitFramebuffer(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1,
                         GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1,
                         GLbitfield mask, GLenum filter);

    GLuint drawFramebufferBinding() const { return drawFboId_; }
    GLuint readFramebufferBinding() const { return readFboId_; }
    GLuint renderbufferBinding() const { return currentRenderbufferId_; }
    GLenum drawBufferState(GLuint i) const;   // getParameter(DRAW_BUFFERi)
    GLenum readBufferState() const;           // getParameter(READ_BUFFER)

    /// getFramebufferAttachmentParameter: `objectType`/`objectName` are set
    /// for FRAMEBUFFER_ATTACHMENT_OBJECT_NAME (the caller wraps the object),
    /// `value` for everything else. False (with the GL error) when invalid;
    /// `isNull` when WebGL answers null.
    struct AttachmentParameter {
        GLint value = 0;
        GLenum objectType = GL_NONE;
        GLuint objectName = 0;
        bool isNull = false;
    };
    bool getFramebufferAttachmentParameter(GLenum target, GLenum attachment, GLenum pname,
                                           AttachmentParameter& out);
    GLint getRenderbufferParameter(GLenum target, GLenum pname);

    WebGLRenderbuffer createRenderbuffer(GLuint id);
    void deleteRenderbuffer(WebGLRenderbuffer rbo);
    void bindRenderbuffer(GLenum target, WebGLRenderbuffer rbo);
    GLboolean isRenderbuffer(WebGLRenderbuffer rbo) const;  // true once bound
    void renderbufferStorage(GLenum target, GLenum internalformat, GLsizei width, GLsizei height);
    void renderbufferStorageMultisample(GLenum target, GLsizei samples, GLenum internalformat,
                                        GLsizei width, GLsizei height);

    // --- Readback ---
    /// readPixels into client memory of `size` bytes: fewer than the read
    /// writes, or a bound PIXEL_PACK_BUFFER, is INVALID_OPERATION.
    void readPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels,
                    size_t size);

    /// Submit everything recorded so far. Never waits.
    void flush();
    /// Submit and wait for this context's work (its own ticket, not the device).
    void finish();

    // --- Transform feedback (webgl_vk_context_feedback.cpp) ---
    /// Whether the device can capture (its vertex stage can store); without
    /// it createTransformFeedback answers 0.
    bool transformFeedbackSupported() const;
    GLuint createTransformFeedback(GLuint id);
    void deleteTransformFeedback(GLuint id);
    GLboolean isTransformFeedback(GLuint id) const;  // true once bound
    void bindTransformFeedback(GLenum target, GLuint id);
    GLuint boundTransformFeedback() const { return boundFeedback_; }
    void beginTransformFeedback(GLenum primitiveMode);
    void endTransformFeedback();
    void pauseTransformFeedback();
    void resumeTransformFeedback();
    bool transformFeedbackActive() const;
    bool transformFeedbackPaused() const;
    void transformFeedbackVaryings(GLuint program, const std::vector<std::string>& varyings, GLenum bufferMode);
    bool getTransformFeedbackVarying(GLuint program, GLuint index, VkFeedbackVarying& out);
    /// The buffer at an indexed binding point (TRANSFORM_FEEDBACK_BUFFER or
    /// UNIFORM_BUFFER), 0 for none.
    GLuint indexedBuffer(GLenum target, GLuint index);

    // --- Query objects (webgl_vk_context_queries.cpp) ---
    GLuint createQuery(GLuint id);
    void deleteQuery(GLuint id);
    GLboolean isQuery(GLuint id) const;  // true once begun
    void beginQuery(GLenum target, GLuint id);
    void endQuery(GLenum target);
    GLuint currentQuery(GLenum target);  // getQuery(target, CURRENT_QUERY)
    /// QUERY_RESULT (waiting for the GPU if need be) or QUERY_RESULT_AVAILABLE;
    /// false with the GL error. A timer query's result is nanoseconds.
    bool getQueryParameter(GLuint id, GLenum pname, uint64_t& out);
    /// The query as getQueryParameter would find it now, never waiting or
    /// submitting: 0 when it would refuse (unknown, never begun, active), 1
    /// while its result is not on the host, 2 with the result in `out`
    /// (read, and its slots handed back, the first time).
    int pollQuery(GLuint id, uint64_t& out);
    /// After finish(): every ended query's result read onto the host (waiting
    /// for the slots, which a completed ticket does not imply under
    /// MoltenVK), so the next pollQuery answers it available.
    void settleQueries();
    /// EXT_disjoint_timer_query_webgl2: queryCounterEXT(query, TIMESTAMP_EXT),
    /// getQuery(target, QUERY_COUNTER_BITS_EXT), and getParameter's
    /// GPU_DISJOINT_EXT / TIMESTAMP_EXT.
    void queryCounter(GLuint id, GLenum target);
    GLint queryCounterBits(GLenum target);
    bool gpuDisjoint();
    int64_t gpuTimestamp();

    // --- Sync objects (webgl_vk_context_sync.cpp) ---
    /// MAX_CLIENT_WAIT_TIMEOUT_WEBGL: longer client waits are refused.
    static constexpr double kMaxClientWaitTimeoutNs = 1e9;
    GLuint fenceSync(GLuint id, GLenum condition, GLbitfield flags);
    void deleteSync(GLuint id);
    GLboolean isSync(GLuint id) const;
    GLenum clientWaitSync(GLuint id, GLbitfield flags, double timeoutNs);
    void waitSync(GLuint id, GLbitfield flags, double timeoutNs);
    /// False (with the GL error) for a deleted sync or an unknown pname.
    bool getSyncParameter(GLuint id, GLenum pname, GLint& out);
    /// The queue ticket sync `id` signals with (0, complete, for none).
    uint64_t syncTicket(GLuint id) const {
        auto it = syncs_.find(id);
        return it == syncs_.end() ? 0 : it->second;
    }

private:
    /// True when the device has every one of `features` for `format`
    /// (optimal tiling): the extensions it can honestly expose.
    bool formatSupports(VkFormat format, VkFormatFeatureFlags features) const;
    /// EXT_texture_filter_anisotropic: the device filters anisotropically.
    bool anisotropicFiltering() const;
    /// Enabling a compressed-texture extension this device backs.
    bool enableCompressedExtension(const std::string& name);
    bool markBufferBound(GLenum target, GLuint id);
    GLuint getBoundBufferId(GLenum target) const;
    GLuint usableBuffer(GLenum target);
    bool doubleBound(GLuint id) const;
    void nameBuffer(GLuint& slot, GLuint id);
    void dropBuffer(GLuint id);
    /// Bytes readPixels writes for a width x height rectangle of
    /// format/type under the PACK_* state, or 0 when the combination is not
    /// one WebGL2 lets this read buffer be read as (with the GL error set).
    size_t readPixelsByteCount(GLsizei width, GLsizei height, GLenum format, GLenum type);
    /// readPixels into memory known to hold the result.
    void readPixelsInto(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type,
                        void* pixels);
    /// readPixels into a pack buffer as a GPU copy, when format/type are the
    /// read buffer's own bytes and the layout is one a buffer-image copy can
    /// express. False (nothing recorded) otherwise.
    bool readPixelsCopyToBuffer(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,
                                GLenum type, VkBufferResource& pbo, GLintptr offset);
    std::unordered_map<GLuint, uint64_t> syncs_;  // sync object -> the queue ticket it signals with

    void initVulkanResources();
    void cleanupVulkanResources();

    // Command stream (webgl_vk_context_commands.cpp). All GPU work — draws,
    // clears, uploads, copies, blits, layout changes — is recorded in API order
    // into the stream's open command buffer, so ordering between, say, a
    // bufferSubData and the draws around it is the command stream's. A flush
    // submits it without waiting; only readbacks and client waits block, on
    // this context's own ticket. Open work is submitted at frame end at the
    // latest (the owner's VulkanFrames frame-end hook calls flush(); the
    // backend never touches the engine's frames), and earlier whenever the stream's
    // segment has used its memory budget (flushIfOverBudget, called where no
    // upload slice or descriptor set of the open segment is still held).
    VkCommandBuffer commands();
    VkCommandBuffer transferCommands();  // commands() outside dynamic rendering
    void beginRendering();
    void endRendering();
    void flushCommands();
    void flushIfOverBudget();
    bool waitForCommands();
    /// Copy `size` bytes into the open segment's upload memory.
    render::UploadSlice stage(const void* data, VkDeviceSize size, VkDeviceSize alignment = 16);
    /// Record a copy of `data` into `res` at `offset`, ordered after earlier
    /// GPU use of the buffer and before later use.
    void uploadToBuffer(VkBufferResource& res, VkDeviceSize offset, const void* data, VkDeviceSize size);
    void bufferDataImpl(GLenum target, GLsizeiptr size, const void* data, std::vector<uint8_t>* take, GLenum usage);
    void bufferSubDataImpl(GLenum target, GLintptr offset, GLsizeiptr size, const void* data,
                           std::vector<uint8_t>* take);
    /// Record a transition of every subresource of `tex` to `layout`.
    void transitionTexture(VkCommandBuffer cmd, VkTextureResource& tex, VkImageLayout layout);
    /// Destroy GPU objects once the GPU is done with them.
    void releaseBuffer(VkBufferResource& res);
    void releaseTexture(VkTextureResource& tex);
    /// Host-visible memory of at least `size` bytes that a copy recorded into
    /// the command stream can land in, for readbacks (valid until the next).
    void* readbackMemory(VkDeviceSize size);
    using Readback = ReadbackBuffer;
    Readback readback_;

    // Framebuffers (webgl_vk_context_framebuffers.cpp, _blit.cpp, _clear.cpp,
    // _readback.cpp); Surface and RenderTarget are in webgl_vk_context_state.h.
    using Surface = PassSurface;
    using RenderTarget = PassTarget;
    static constexpr GLenum kColorAttachment0 = 0x8CE0;
    VkFramebufferResource* framebufferForTarget(GLenum target, GLuint& id);
    GLenum framebufferStatus(GLuint id);
    Surface attachmentSurface(const VkFboAttachment& att);
    Surface canvasSurface(bool depth);
    VkImageView attachmentView(VkTextureResource& tex, uint32_t level, uint32_t layer);
    /// The draw framebuffer as a render target; false (with
    /// INVALID_FRAMEBUFFER_OPERATION) when it is incomplete.
    bool drawTarget(RenderTarget& out);
    /// The read framebuffer's color read buffer (empty for NONE); false (with
    /// INVALID_FRAMEBUFFER_OPERATION) when it is incomplete.
    bool readColorSurface(Surface& out);
    void transitionSurface(VkCommandBuffer cmd, const Surface& s, VkImageLayout layout);
    VkImageLayout surfaceLayout(const Surface& s) const;
    void setAttachment(GLenum target, GLenum attachment, const VkFboAttachment& att);
    /// Off the bound framebuffers, as the object is deleted; whether another
    /// framebuffer names it still, and so keeps it.
    bool detachDeleted(VkFboAttachment::Kind kind, GLuint id);
    /// `att` was replaced, or its framebuffer deleted: the object goes if it
    /// was deleted and nothing names it now.
    void releaseUnnamed(const VkFboAttachment& att);
    bool webgl1() const { return caps_->version == "WebGL 1.0"; }
    /// End the open pass when framebuffer `id` is what it renders into.
    void framebufferChanged(GLuint id);
    /// A single-sample image a resolve lands in, destroyed once the GPU is done.
    bool scratchImage(VkFormat format, uint32_t width, uint32_t height, VkTextureResource& out);
    void releaseScratch(VkTextureResource& tex);
    void clearAttachments(const VkClearAttachment* atts, uint32_t count);

    // Transform feedback objects (webgl_vk_context_feedback.cpp); 0 is the
    // default one.
    std::unordered_map<GLuint, FeedbackObject> feedbacks_{{0, FeedbackObject{}}};
    GLuint boundFeedback_ = 0;
    // The feedbacks_ entry boundFeedback_ names, found once rather than hashed
    // on every draw: current while boundFeedback_ is the id it was found for
    // and no entry has been erased since (feedbackEraseSerial_).
    const FeedbackObject* boundFeedbackObject() const;
    mutable const FeedbackObject* boundFeedbackCache_ = nullptr;
    mutable GLuint boundFeedbackCacheId_ = 0;
    mutable uint64_t boundFeedbackCacheSerial_ = 0;
    uint64_t feedbackEraseSerial_ = 1;
    VkBufferResource feedbackPlaceholder_;  // bound while a capturing program is not capturing
    bool feedbackCapturing() const;
    bool feedbackConflicts(const VkProgramResource& prog) const;
    void feedbackWritesDone();
    bool bindFeedbackBuffer(GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size);
    bool prepareFeedback(GLenum mode, uint32_t count, uint32_t instances, DrawShape& shape);
    void feedbackDrawn(GLenum mode, const DrawShape& shape);
    void feedbackDescriptors(const VkProgramResource& prog, DrawShape& shape,
                             std::vector<VkDescriptorBufferInfo>& out);
    void destroyFeedback();
    /// Bring bytes [begin, end) of a buffer's CPU copy up to what the GPU
    /// wrote there (webgl_vk_context_buffers.cpp): from its fenceSync
    /// download when that is current, else by copying just those bytes,
    /// waiting only on the copy when the buffer's last GPU write is done.
    bool syncShadow(VkBufferResource& res, VkDeviceSize begin = 0, VkDeviceSize end = ~VkDeviceSize{0});
    /// Note a GPU write (a pack-buffer readPixels, a transform feedback
    /// capture) into bytes [begin, end) of buffer `id`.
    void bufferWrittenByGpu(GLuint id, VkBufferResource& res, VkDeviceSize begin, VkDeviceSize end);
    /// fenceSync: copy what the GPU wrote into READ-hinted (or already read
    /// back) buffers out to host memory, ahead of the fence.
    void recordBufferDownloads();
    /// The open command buffer was submitted: GPU writes and downloads
    /// recorded in it now have its ticket.
    void bufferWritesSubmitted();
    /// Host-visible (cached where possible) memory a transfer can write.
    bool createHostReadable(VkDeviceSize size, VkBuffer& buffer, VkDeviceMemory& memory, VkDeviceSize& offset,
                            uint64_t& allocId, void*& mapped);
    std::vector<GLuint> unsubmittedBufferWrites_;
    std::vector<GLuint> downloadCandidates_;

    // Queries (webgl_vk_context_queries.cpp)
    QuerySlots timestampSlots_{VK_QUERY_TYPE_TIMESTAMP, {}, {}, {}};
    GLuint activeTimerQuery_ = 0;
    bool timerQueriesEnabled_ = false;   // EXT_disjoint_timer_query_webgl2 was enabled
    bool parallelCompileEnabled_ = false;  // KHR_parallel_shader_compile was enabled
    uint8_t shaderExtensions_ = 0;         // those of GLSL ES 1.00 that were enabled, a set of essl::Extension
    bool floatColorEnabled_ = false;       // WEBGL_color_buffer_float or EXT_color_buffer_half_float was enabled
    bool floatLinearEnabled_ = false;      // OES_texture_float_linear was enabled
    bool halfFloatLinearEnabled_ = false;  // OES_texture_half_float_linear was enabled
    bool rendererInfoEnabled_ = false;     // WEBGL_debug_renderer_info was enabled
    bool depthClampExtEnabled_ = false;    // EXT_depth_clamp was enabled
    bool polygonModeExtEnabled_ = false;   // WEBGL_polygon_mode was enabled
    bool offsetClampExtEnabled_ = false;   // EXT_polygon_offset_clamp was enabled
    bool mirrorClampExtEnabled_ = false;   // EXT_texture_mirror_clamp_to_edge was enabled
    bool isValidCap(GLenum cap) const;
    GLuint maxShaderCompilerThreads_ = 0xFFFFFFFFu;  // KHR_parallel_shader_compile's (no effect)
    uint32_t timestampBits_ = 0;         // 0: the queue cannot time
    float timestampPeriodNs_ = 0.0f;
    bool timerQueriesSupported() const;
    bool allocSlot(QuerySlots& slots, VkCommandBuffer cmd, uint32_t& slot);
    void retireSlots(QuerySlots& slots, uint64_t ticket, std::vector<uint32_t>& taken);
    void destroySlots(QuerySlots& slots);
    bool writeTimestamp(QueryObject& q, GLuint id);
    /// A timer query's result in nanoseconds; false when not available yet.
    bool readTimerResult(const QueryObject& q, bool wait, uint64_t& ns);
    std::unordered_map<GLuint, QueryObject> queries_;
    GLuint activeOcclusionQuery_ = 0;
    GLuint activeFeedbackQuery_ = 0;
    QuerySlots occlusionSlots_;
    std::vector<GLuint> unsubmittedQueries_;
    int32_t openQuerySlot_ = -1;        // the slot open in the current pass
    bool occlusionSuspended_ = false;   // a pass that must not count (an internal clear's)
    void retireQuerySlots(QueryObject& q);
    void queriesSubmitted();
    void queryUsed(QueryObject& q, GLuint id);
    void prepareOcclusionSlot(VkCommandBuffer cmd);
    void beginOcclusionSlot(VkCommandBuffer cmd);
    void endOcclusionSlot(VkCommandBuffer cmd);
    void destroyQueries();

    // Clears under partial write masks (webgl_vk_context_maskedclear.cpp).
    using MaskedClear = MaskedClearState;
    MaskedClear maskedClear_;
    bool maskedClearResources();
    VkShaderModule maskedClearShader(uint32_t colorMask);
    void destroyMaskedClear();
    void clearMasked(uint32_t colorMask, const uint32_t color[4], bool stencil, int32_t stencilValue);
    void implementationReadFormat(const Surface& s, GLenum& format, GLenum& type) const;
    RenderTarget pass_;   // the open pass's target (while inRenderPass_)

    // Textures (webgl_vk_context_textures.cpp: objects, parameters,
    // completeness; _texstorage.cpp: storage and uploads; _texcopy.cpp:
    // compressed images, copies from the read framebuffer, mipmaps;
    // _samplers.cpp: sampler objects, views and the sampler cache).
    /// The texture bound to `target` on the active unit (a cube face names
    /// the cube map), or null with the GL error: INVALID_ENUM for a target
    /// `allowed` does not name, INVALID_OPERATION when none is bound.
    enum TargetSet : uint8_t { k2DTargets = 1, k3DTargets = 2, kTextureTargets = 4 };
    VkTextureResource* textureForTarget(GLenum target, uint8_t allowed);
    UnpackState unpackState(const PixelSource& src) const;
    /// Validation shared by texImage* / texStorage*: the level's size
    /// against the limits of `target`. False with the GL error.
    bool validateLevelSize(GLenum target, GLint level, GLsizei width, GLsizei height, GLsizei depth);
    /// Give `level` (layer `face` of a cube map) the format and size of a
    /// texImage*, reallocating the image when it cannot hold them.
    bool defineLevel(VkTextureResource& tex, uint32_t level, uint32_t face, const TexFormat& tf, uint32_t width,
                     uint32_t height, uint32_t depth);
    /// Fresh storage: a mip chain of `levels` (0: full) whose level 0 is
    /// width x height x depth, with the levels that were defined.
    bool allocateTexture(VkTextureResource& tex, const TexFormat& tf, uint32_t width, uint32_t height,
                         uint32_t depth, uint32_t levels);
    bool allocateChain(VkTextureResource& tex, uint32_t level, const TexFormat& tf, uint32_t width, uint32_t height,
                       uint32_t depth);
    /// Have `level` in the texture's image if it is a stray (VkTextureResource).
    bool homeLevel(VkTextureResource& tex, uint32_t level);
    void homeSampledLevels(const VkProgramResource& prog);  // the base levels a draw reads
    size_t strayLevels_ = 0;                                // of all textures
    void texImage(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                  GLsizei depth, GLint border, PixelSource src, bool is3D);
    void texSubImage(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width,
                     GLsizei height, GLsizei depth, PixelSource src, bool is3D);
    void texStorage(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height,
                    GLsizei depth, bool is3D);
    bool domSource(PixelSource& src, GLsizei& width, GLsizei& height, bool is3D);
    bool pboSource(GLintptr offset, PixelSource& src);
    /// Unpack `src` into a region of one level (layers or 3D slices
    /// [z, z + depth)) through the command stream.
    void writeTexels(VkTextureResource& tex, uint32_t level, int32_t x, int32_t y, int32_t z, uint32_t width,
                     uint32_t height, uint32_t depth, const PixelSource& src);
    void zeroTexels(VkTextureResource& tex, uint32_t level, uint32_t layer, uint32_t layerCount);
    void compressedImage(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                         GLsizei depth, GLint border, const void* data, size_t size, bool is3D);
    void compressedSubImage(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                            GLsizei width, GLsizei height, GLsizei depth, GLenum format, const void* data,
                            size_t size, bool is3D);
    bool compressedFormatEnabled(GLenum internalformat) const;
    std::vector<std::string> enabledCompressedExtensions_;
    bool writeCompressed(VkTextureResource& tex, uint32_t level, int32_t x, int32_t y, int32_t z, uint32_t width,
                         uint32_t height, uint32_t depth, const void* data, size_t size);
    void copyFromReadBuffer(VkTextureResource& tex, uint32_t level, uint32_t layer, int32_t xoffset,
                            int32_t yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
    /// Record transitions of `levelCount` levels x `layerCount` layers of
    /// `tex` (a 3D texture's layer 0 is every slice) to `layout`.
    void transitionTextureRange(VkCommandBuffer cmd, VkTextureResource& tex, uint32_t level,
                                uint32_t levelCount, uint32_t layer, uint32_t layerCount, VkImageLayout layout);
    /// Sampling: whether `tex` read through `state` is complete, and the
    /// level range a sampler then reads (ES 3.0 3.8.13).
    bool textureComplete(const VkTextureResource& tex, const SamplerState& state, uint32_t& base,
                         uint32_t& count) const;
    VkImageView sampledView(VkTextureResource& tex, uint32_t base, uint32_t count);
    VkSampler samplerFor(const SamplerState& state, const TexFormat& tf, bool mipmapped);
    std::map<SamplerKey, VkSampler> samplerCache_;
    void destroySamplerCache();
    bool setSamplerParameter(SamplerState& state, GLenum pname, GLint i, GLfloat f, bool isFloat);

    // Programs (webgl_vk_context_program.cpp, _introspection.cpp, _uniforms.cpp)
    const VkProgramResource* linkedProgram(WebGLProgram p) const;
    bool buildProgramLayouts(VkProgramResource& prog);
    void releaseProgramExecutable(VkProgramResource& prog);
    void destroyProgram(GLuint id);
    enum class UniformKind { Float, Int, Uint };
    VkUniformInfo* uniformTarget(WebGLUniformLocation loc, GLsizei count, VkProgramResource*& prog,
                                 uint32_t& element);
    void setUniformValues(WebGLUniformLocation loc, GLsizei count, UniformKind kind, uint32_t components,
                          const void* data);
    void setUniformMatrices(WebGLUniformLocation loc, GLsizei count, uint32_t columns, uint32_t rows,
                            GLboolean transpose, const GLfloat* value);


    // Drawing (webgl_vk_context_draw.cpp)
    bool prepareDraw(GLenum mode, VkProgramResource& prog, DrawShape& shape);
    int32_t scissorTop(VkExtent2D extent) const;
    /// The pipeline key's fixed-function half (everything but the shaders,
    /// topology, restart and vertex input) from the GL state and the open
    /// pass, rebuilt only when pipelineStateChanged() has been called since.
    const PipelineKey& fixedPipelineKey();
    VkPipeline drawPipeline(GLenum mode, VkProgramResource& prog, const DrawShape& shape, const VaoInputCache& inputs);
    /// The dynamic state of a draw (`discard`: RASTERIZER_DISCARD's empty
    /// scissor), recording only values the open pass does not have set.
    void setDynamicState(VkCommandBuffer cmd, VkExtent2D extent, bool discard);
    bool bindProgramResources(VkCommandBuffer cmd, VkProgramResource& prog, DrawShape& shape);
    bool resolveProgramBindings(VkProgramResource& prog, bool& changed);
    GLuint textureForSampler(GLenum type, uint32_t unit) const;
    bool sampledByPass(const VkTextureResource& tex, uint32_t base, uint32_t count) const;
    bool uniformBlockRange(const VkProgramResource& prog, size_t block, VkDescriptorBufferInfo& out);
    VkProgramResource* drawProgram(const char* what);
    bool samplerUnitConflict(const VkProgramResource& prog) const;

    // Draw calls (webgl_vk_context_drawcalls.cpp)
    bool drawModeValid(GLenum mode);
    bool indexRange(VkBufferResource& ibo, uintptr_t offset, uint32_t count, GLenum type, IndexRange& out);
    void drawIndices(GLenum mode, VkProgramResource& prog, VkBuffer buffer, VkDeviceSize offset,
                     VkIndexType type, uint32_t count, DrawShape& shape);

    // Vertex inputs (webgl_vk_context_vertices.cpp)
    /// The program's inputs as vertex bindings, and the vertex input state
    /// the pipeline reads them with (cached on the VAO): null (with the GL
    /// error) when an array the draw reads is missing, of the wrong kind, or
    /// too short for the vertices it fetches.
    VkBufferResource* attributeBuffer(VkVAOResource& vao, uint32_t location);
    VkBufferResource* elementBuffer(VkVAOResource& vao);
    const VaoInputCache* bindVertexInputs(const VkProgramResource& prog, const DrawShape& shape,
                                          std::vector<VkBuffer>& vbos, std::vector<VkDeviceSize>& offsets);
    void buildVertexLayout(const VkProgramResource& prog, VkVAOResource& vao, uint32_t validMask);
    bool vertexFormatSupported(VkFormat format);
    std::array<uint8_t, 256> vertexFormatSupport_{};  // 0: unqueried, 1: no, 2: yes
    mutable std::array<VkFormatFeatureFlags, 256> formatFeaturesLow_{};
    mutable std::array<uint8_t, 256> formatFeaturesValid_{};
    // Distinct vertex layouts seen, each with its id, so that VAOs reading
    // the same layout share pipeline memos (bounded; cleared when full).
    std::vector<std::pair<VertexLayout, uint64_t>> vertexLayouts_;
    uint64_t nextLayoutId_ = 1;

    // Reused scratch buffers for prepareDraw / bindProgramResources.
    std::vector<VkBuffer> drawVbos_;
    std::vector<VkDeviceSize> drawOffsets_;
    std::vector<VkDescriptorBufferInfo> drawBlocks_;
    std::vector<VkDescriptorBufferInfo> drawCaptures_;
    std::vector<VkDescriptorImageInfo> drawImages_;
    std::vector<VkWriteDescriptorSet> drawWrites_;

    // What the open pass's command buffer has bound (webgl_vk_context_state.h).
    PassBindings bound_;
    void resetPassBindingState() { bound_.reset(); }

    // Draw caches. pipelineStateSerial_ changes with every GL state the
    // pipeline key's fixed-function half reads, and with the pass; programs
    // remember the pipeline of their last draw against it.
    // bindingSerial_ changes with every binding or object state a program's
    // descriptors are resolved from (textures, samplers, uniform buffers,
    // sampler units, block bindings, the pass a texture may be attached to).
    uint64_t pipelineStateSerial_ = 1;
    uint64_t fixedKeySerial_ = 0;
    PipelineKey fixedKey_{};
    uint64_t bindingSerial_ = 1;
    uint64_t nextLinkSerial_ = 1;
    void pipelineStateChanged() { ++pipelineStateSerial_; }
    void bindingsChanged() { ++bindingSerial_; }

    render::VulkanContext& context_;
    std::shared_ptr<const WebGLCaps> caps_;
    WebGLVkStream stream_;
    WebGLVkCanvas canvas_;
    bool preserveDrawingBuffer_ = false;
    bool canvasClearPending_ = false;  // presented(), not yet cleared
    bool canvasFrontStale_ = true;     // the drawing buffer used since the front was copied from it
    bool clearCoversCanvas(GLbitfield mask) const;
    WebGLVkPipelineCache pipelineCache_;

    bool inRenderPass_ = false;

    using Placeholder = PlaceholderTexture;
    std::array<Placeholder, 4> placeholders_{};  // float, int, uint, depth
    VkSampler placeholderSampler_ = VK_NULL_HANDLE;
    void createPlaceholders();
    void destroyPlaceholders();
    VkImageView placeholderView(GLenum samplerType) const;

    VkSampler placeholderShadowSampler_ = VK_NULL_HANDLE;

    // State tracking
    VkViewport viewport_{};
    VkRect2D scissor_{};
    bool scissorTest_ = false;

    float clearColor_[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float clearDepth_ = 1.0f;
    int32_t clearStencil_ = 0;

    bool blendEnabled_ = false;
    bool depthTestEnabled_ = false;
    bool cullFaceEnabled_ = false;
    GLenum depthFunc_ = GL_LESS;
    GLboolean depthMask_ = GL_TRUE;
    GLenum cullFaceMode_ = GL_BACK;
    GLenum frontFaceMode_ = GL_CCW;
    GLenum blendSrcRGB_ = GL_ONE, blendDstRGB_ = GL_ZERO;
    GLenum blendSrcAlpha_ = GL_ONE, blendDstAlpha_ = GL_ZERO;
    GLenum blendEqRGB_ = GL_FUNC_ADD, blendEqAlpha_ = GL_FUNC_ADD;
    GLboolean colorMask_[4]{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

    bool stencilTestEnabled_ = false;
    GLenum stencilFuncFront_ = GL_ALWAYS;
    GLint stencilRefFront_ = 0;
    GLuint stencilValueMaskFront_ = 0xFFFFFFFF;
    GLenum stencilFailFront_ = GL_KEEP;
    GLenum stencilPassDepthFailFront_ = GL_KEEP;
    GLenum stencilPassDepthPassFront_ = GL_KEEP;
    GLuint stencilWriteMaskFront_ = 0xFFFFFFFF;

    GLenum stencilFuncBack_ = GL_ALWAYS;
    GLint stencilRefBack_ = 0;
    GLuint stencilValueMaskBack_ = 0xFFFFFFFF;
    GLenum stencilFailBack_ = GL_KEEP;
    GLenum stencilPassDepthFailBack_ = GL_KEEP;
    GLenum stencilPassDepthPassBack_ = GL_KEEP;
    GLuint stencilWriteMaskBack_ = 0xFFFFFFFF;

    GLenum pendingError_ = GL_NO_ERROR;

    // Resource registries
    std::unordered_map<GLuint, VkBufferResource> buffers_;
    uint64_t bufferEraseSerial_ = 1;  // bumped by every buffers_ erase (VkVAOResource's caches)
    std::unordered_map<GLuint, VkTextureResource> textures_;
    std::unordered_map<GLuint, VkShaderResource> shaders_;
    std::unordered_map<GLuint, VkProgramResource> programs_;
    std::unordered_map<GLuint, VkVAOResource> vaos_;
    std::unordered_map<GLuint, VkFramebufferResource> framebuffers_;
    std::unordered_map<GLuint, VkRenderbufferResource> renderbuffers_;
    std::unordered_map<GLuint, VkSamplerResource> samplers_;

    GLuint readFboId_ = 0;   // READ_FRAMEBUFFER binding (0 = the canvas)
    GLuint drawFboId_ = 0;   // DRAW_FRAMEBUFFER binding
    GLuint currentRenderbufferId_ = 0;
    // The canvas's DRAW_BUFFER0 / READ_BUFFER: BACK or NONE.
    GLenum canvasDrawBuffer_ = GL_BACK;
    GLenum canvasReadBuffer_ = GL_BACK;

    GLuint boundArrayBuffer_ = 0;
    GLuint boundElementArrayBuffer_ = 0;
    GLuint boundPixelPackBuffer_ = 0;
    GLuint boundPixelUnpackBuffer_ = 0;
    GLuint boundUniformBuffer_ = 0;
    GLuint boundCopyReadBuffer_ = 0;
    GLuint boundCopyWriteBuffer_ = 0;
    GLuint boundTransformFeedbackBuffer_ = 0;
    GLuint currentProgramId_ = 0;
    GLuint currentVaoId_ = 0;
    VkProgramResource* currentProgram_ = nullptr;
    VkVAOResource* currentVao_ = nullptr;

    UnpackState unpack_;  // UNPACK_* except the WebGL flags below
    PackState pack_;
    bool unpackFlipY_ = false;
    bool unpackPremultiplyAlpha_ = false;
    GLint unpackColorspaceConversion_ = 0x9244; // BROWSER_DEFAULT_WEBGL
    bool ditherEnabled_ = true;  // GL's initial state (ES 3.0 table 6.13)
    bool polygonOffsetFillEnabled_ = false;
    bool rasterizerDiscardEnabled_ = false;
    bool sampleAlphaToCoverageEnabled_ = false;
    bool sampleCoverageEnabled_ = false;
    GLfloat sampleCoverageValue_ = 1.0f;
    bool sampleCoverageInvert_ = false;
    GLfloat depthNear_ = 0.0f, depthFar_ = 1.0f;
    GLfloat blendColor_[4]{0.0f, 0.0f, 0.0f, 0.0f};
    GLfloat lineWidth_ = 1.0f;
    GLfloat polygonOffsetFactor_ = 0.0f, polygonOffsetUnits_ = 0.0f;
    GLfloat polygonOffsetClamp_ = 0.0f;
    bool depthClampEnabled_ = false;          // DEPTH_CLAMP_EXT
    bool polygonOffsetLineEnabled_ = false;   // POLYGON_OFFSET_LINE_WEBGL
    GLenum polygonMode_ = 0x1B02;             // FILL_WEBGL
    GLenum generateMipmapHint_ = GL_DONT_CARE, derivativeHint_ = GL_DONT_CARE;

    // Constant values of disabled vertex attributes, bound as a zero-stride
    // vertex buffer from the upload ring (re-staged whenever they change).
    std::array<std::array<uint32_t, 4>, 16> genericAttribs_{};
    std::array<VkVertexInput::Kind, 16> genericAttribKinds_{};  // of the last vertexAttrib* call
    render::UploadSlice genericAttribSlice_;
    uint64_t genericAttribSerial_ = 0;
    void genericAttribsChanged() { genericAttribSerial_ = 0; }

    // Indexed UNIFORM_BUFFER bindings (IndexedBuffer, above).
    std::array<IndexedBuffer, kMaxUniformBufferBindings> boundUniformBuffers_{};

    GLuint activeTextureUnit_ = 0;
    std::array<GLuint, kMaxTextureUnits> boundTextures2D_{};
    std::array<GLuint, kMaxTextureUnits> boundTexturesCubeMap_{};
    std::array<GLuint, kMaxTextureUnits> boundTextures2DArray_{};
    std::array<GLuint, kMaxTextureUnits> boundTextures3D_{};
    std::array<GLuint, kMaxTextureUnits> boundSamplers_{};
};

} // namespace bro::webgl::vk
