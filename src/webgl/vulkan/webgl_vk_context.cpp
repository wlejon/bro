#include "webgl/vulkan/webgl_vk_context.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>

namespace bro::webgl::vk {

WebGLVkContext::WebGLVkContext(int width, int height, render::VulkanContext& context,
                               const ContextAttributes& attributes, std::shared_ptr<const WebGLCaps> caps)
    : context_(context), caps_(caps ? std::move(caps) : buildWebGLCaps(context)), stream_(context), canvas_(context, stream_, attributes),
      preserveDrawingBuffer_(attributes.preserveDrawingBuffer), pipelineCache_(context, stream_)
{
    canvas_.init(width, height);
    initVulkanResources();
    canvas_.recordInit(commands());

    // Default viewport and scissor match canvas
    viewport(0, 0, width, height);
    scissor(0, 0, width, height);

    // Default VAO
    vaos_[0] = VkVAOResource{};
    currentVaoId_ = 0;
    currentVao_ = &vaos_[0];
}

WebGLVkContext::~WebGLVkContext() {
    cleanupVulkanResources();
}

void WebGLVkContext::initVulkanResources() {
    createPlaceholders();

    // EXT_disjoint_timer_query_webgl2 needs the graphics queue to timestamp.
    timestampBits_ = caps_->timestampBits;
    timestampPeriodNs_ = caps_->timestampPeriodNs;

    for (uint32_t i = 0; i < 16; ++i) {
        float* f = reinterpret_cast<float*>(genericAttribs_[i].data());
        f[0] = 0.0f; f[1] = 0.0f; f[2] = 0.0f; f[3] = 1.0f;
    }
}

void WebGLVkContext::cleanupVulkanResources() {
    VkDevice dev = context_.device();
    if (dev == VK_NULL_HANDLE) return;

    flushCommands();

    for (auto& [id, buf] : buffers_) releaseBuffer(buf);
    buffers_.clear();
    ++bufferEraseSerial_;
    for (auto& [id, tex] : textures_) releaseTexture(tex);
    textures_.clear();
    for (auto& [id, rb] : renderbuffers_) releaseTexture(rb.storage);
    renderbuffers_.clear();
    samplers_.clear();

    // Everything below is either never referenced by a recorded command
    // (shader modules) or shared by all of them, so the context waits for its
    // own work before destroying it. On MoltenVK, query pools are still read
    // by completion handlers (MVKCommandEncoder::finishQueries) after timeline
    // completion, so settle those handlers before vkDestroyQueryPool.
    if (!occlusionSlots_.pools.empty() || !timestampSlots_.pools.empty()) {
        context_.queue().waitCompletionHandlers();
    } else {
        context_.queue().wait(stream_.lastTicket());
    }

    if (readback_.buffer != VK_NULL_HANDLE) context_.destroyBuffer(readback_.buffer, readback_.allocId);
    readback_ = Readback{};
    destroyPlaceholders();
    destroySamplerCache();
    destroyMaskedClear();
    destroyQueries();
    destroyFeedback();

    shaders_.clear();
    for (auto& [id, prog] : programs_) releaseProgramExecutable(prog);
    programs_.clear();
    vaos_.clear();
    currentProgram_ = nullptr;
    currentVao_ = nullptr;
    framebuffers_.clear();

    pipelineCache_.clear();

    // The presenter may still sample the drawing buffer: every submission so
    // far is what it could have sampled it in.
    canvas_.release(context_.queue().lastSubmittedTicket());
}

// The viewport and scissor box are the app's: a resized drawing buffer
// keeps them (WebGL 1.0, "The WebGL Viewport"), as GL's did.
void WebGLVkContext::resize(int width, int height, uint64_t presentedTicket) {
    endRendering();
    canvas_.resize(static_cast<uint32_t>(width), static_cast<uint32_t>(height), presentedTicket);
    canvas_.recordInit(commands());
    canvasFrontStale_ = true;
}

bool WebGLVkContext::readCanvasPixels(std::vector<uint8_t>& out) {
    const VkDeviceSize size = static_cast<VkDeviceSize>(canvas_.width()) * canvas_.height() * 4;
    void* mapped = readbackMemory(size);
    if (!mapped) return false;
    VkCommandBuffer cmd = transferCommands();
    if (!canvas_.recordCopy(cmd, readback_.buffer)) return false;
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    if (!waitForCommands()) return false;
    out.assign(static_cast<const uint8_t*>(mapped), static_cast<const uint8_t*>(mapped) + size);
    return true;
}

render::LayerImage WebGLVkContext::endFrame() {
    if (canvasFrontStale_) {
        endRendering();
        canvas_.recordPresentCopy(commands());
        canvasFrontStale_ = false;
    }
    flushCommands();
    presented();
    return canvas_.frontImage();
}

void WebGLVkContext::flush() {
    flushCommands();
}

void WebGLVkContext::finish() {
    waitForCommands();
    settleQueries();
}

GLenum WebGLVkContext::getError() {
    stream_.assertOwner();
    GLenum err = pendingError_;
    pendingError_ = GL_NO_ERROR;
    return err;
}

void WebGLVkContext::setSyntheticError(GLenum err) {
    if (pendingError_ == GL_NO_ERROR) {
        pendingError_ = err;
    }
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

// DEPTH_CLAMP_EXT and POLYGON_OFFSET_LINE_WEBGL are caps once their
// extensions are enabled.
bool WebGLVkContext::isValidCap(GLenum cap) const {
    if (cap == 0x864F /* DEPTH_CLAMP_EXT */) return depthClampExtEnabled_;
    if (cap == 0x2A02 /* POLYGON_OFFSET_LINE_WEBGL */) return polygonModeExtEnabled_;
    return cap == GL_BLEND || cap == GL_DEPTH_TEST || cap == GL_CULL_FACE ||
           cap == GL_SCISSOR_TEST || cap == GL_STENCIL_TEST || cap == 0x0BD0 /* GL_DITHER */ ||
           cap == 0x8037 /* GL_POLYGON_OFFSET_FILL */ || cap == 0x809E /* GL_SAMPLE_ALPHA_TO_COVERAGE */ ||
           cap == 0x80A0 /* GL_SAMPLE_COVERAGE */ || cap == 0x8C89 /* GL_RASTERIZER_DISCARD */;
}

void WebGLVkContext::viewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (w < 0 || h < 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    viewport_.x = static_cast<float>(x);
    viewport_.y = static_cast<float>(y);
    viewport_.width = static_cast<float>(w);
    viewport_.height = static_cast<float>(h);
    viewport_.minDepth = 0.0f;
    viewport_.maxDepth = 1.0f;
}

void WebGLVkContext::scissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (w < 0 || h < 0) {
        setSyntheticError(GL_INVALID_VALUE);
        return;
    }
    scissor_.offset.x = x;
    scissor_.offset.y = y;
    scissor_.extent.width = static_cast<uint32_t>(w);
    scissor_.extent.height = static_cast<uint32_t>(h);
}

void WebGLVkContext::clearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    clearColor_[0] = r; clearColor_[1] = g; clearColor_[2] = b; clearColor_[3] = a;
}

void WebGLVkContext::clearDepth(GLfloat depth) {
    clearDepth_ = depth;
}

void WebGLVkContext::clearStencil(GLint s) {
    clearStencil_ = s;
}

void WebGLVkContext::enable(GLenum cap) {
    if (!isValidCap(cap)) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    pipelineStateChanged();
    if (cap == GL_BLEND) blendEnabled_ = true;
    else if (cap == GL_DEPTH_TEST) depthTestEnabled_ = true;
    else if (cap == GL_CULL_FACE) cullFaceEnabled_ = true;
    else if (cap == GL_SCISSOR_TEST) scissorTest_ = true;
    else if (cap == GL_STENCIL_TEST) stencilTestEnabled_ = true;
    else if (cap == 0x0BD0 /* GL_DITHER */) ditherEnabled_ = true;
    else if (cap == 0x8037 /* GL_POLYGON_OFFSET_FILL */) polygonOffsetFillEnabled_ = true;
    else if (cap == 0x864F /* DEPTH_CLAMP_EXT */) depthClampEnabled_ = true;
    else if (cap == 0x2A02 /* POLYGON_OFFSET_LINE_WEBGL */) polygonOffsetLineEnabled_ = true;
    else if (cap == 0x8C89 /* GL_RASTERIZER_DISCARD */) rasterizerDiscardEnabled_ = true;
    else if (cap == 0x809E /* GL_SAMPLE_ALPHA_TO_COVERAGE */) sampleAlphaToCoverageEnabled_ = true;
    else if (cap == 0x80A0 /* GL_SAMPLE_COVERAGE */) sampleCoverageEnabled_ = true;
}

void WebGLVkContext::disable(GLenum cap) {
    if (!isValidCap(cap)) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    pipelineStateChanged();
    if (cap == GL_BLEND) blendEnabled_ = false;
    else if (cap == GL_DEPTH_TEST) depthTestEnabled_ = false;
    else if (cap == GL_CULL_FACE) cullFaceEnabled_ = false;
    else if (cap == GL_SCISSOR_TEST) scissorTest_ = false;
    else if (cap == GL_STENCIL_TEST) stencilTestEnabled_ = false;
    else if (cap == 0x0BD0 /* GL_DITHER */) ditherEnabled_ = false;
    else if (cap == 0x8037 /* GL_POLYGON_OFFSET_FILL */) polygonOffsetFillEnabled_ = false;
    else if (cap == 0x864F /* DEPTH_CLAMP_EXT */) depthClampEnabled_ = false;
    else if (cap == 0x2A02 /* POLYGON_OFFSET_LINE_WEBGL */) polygonOffsetLineEnabled_ = false;
    else if (cap == 0x8C89 /* GL_RASTERIZER_DISCARD */) rasterizerDiscardEnabled_ = false;
    else if (cap == 0x809E /* GL_SAMPLE_ALPHA_TO_COVERAGE */) sampleAlphaToCoverageEnabled_ = false;
    else if (cap == 0x80A0 /* GL_SAMPLE_COVERAGE */) sampleCoverageEnabled_ = false;
}

GLboolean WebGLVkContext::isEnabled(GLenum cap) {
    if (!isValidCap(cap)) {
        setSyntheticError(GL_INVALID_ENUM);
        return GL_FALSE;
    }
    if (cap == GL_BLEND) return blendEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == GL_DEPTH_TEST) return depthTestEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == GL_CULL_FACE) return cullFaceEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == GL_SCISSOR_TEST) return scissorTest_ ? GL_TRUE : GL_FALSE;
    if (cap == GL_STENCIL_TEST) return stencilTestEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x0BD0 /* GL_DITHER */) return ditherEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x8037 /* GL_POLYGON_OFFSET_FILL */) return polygonOffsetFillEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x864F /* DEPTH_CLAMP_EXT */) return depthClampEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x2A02 /* POLYGON_OFFSET_LINE_WEBGL */) return polygonOffsetLineEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x8C89 /* GL_RASTERIZER_DISCARD */) return rasterizerDiscardEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x809E /* GL_SAMPLE_ALPHA_TO_COVERAGE */) return sampleAlphaToCoverageEnabled_ ? GL_TRUE : GL_FALSE;
    if (cap == 0x80A0 /* GL_SAMPLE_COVERAGE */) return sampleCoverageEnabled_ ? GL_TRUE : GL_FALSE;
    return GL_FALSE;
}

// The setters of state the pipeline key reads (everything but the dynamic
// state: viewport, scissor, depth range, depth bias, blend color, line
// width) call pipelineStateChanged().
void WebGLVkContext::depthFunc(GLenum func) {
    depthFunc_ = func;
    pipelineStateChanged();
}
void WebGLVkContext::depthMask(GLboolean flag) {
    depthMask_ = flag;
    pipelineStateChanged();
}
void WebGLVkContext::depthRange(GLfloat zNear, GLfloat zFar) {
    if (zNear > zFar) {
        setSyntheticError(GL_INVALID_OPERATION);  // WebGL forbids an inverted range
        return;
    }
    depthNear_ = std::clamp(zNear, 0.0f, 1.0f);
    depthFar_ = std::clamp(zFar, 0.0f, 1.0f);
}
void WebGLVkContext::blendFunc(GLenum sfactor, GLenum dfactor) {
    blendFuncSeparate(sfactor, dfactor, sfactor, dfactor);
}
void WebGLVkContext::blendFuncSeparate(GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha) {
    blendSrcRGB_ = srcRGB; blendDstRGB_ = dstRGB; blendSrcAlpha_ = srcAlpha; blendDstAlpha_ = dstAlpha;
    pipelineStateChanged();
}
void WebGLVkContext::blendEquation(GLenum mode) { blendEquationSeparate(mode, mode); }
void WebGLVkContext::blendEquationSeparate(GLenum modeRGB, GLenum modeAlpha) {
    blendEqRGB_ = modeRGB; blendEqAlpha_ = modeAlpha;
    pipelineStateChanged();
}
void WebGLVkContext::blendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    // WebGL 1 clamps it unless the context can have float color buffers.
    const bool clamps = webgl1() && !floatColorEnabled_;
    const GLfloat c[] = {r, g, b, a};
    for (int i = 0; i < 4; ++i) blendColor_[i] = clamps ? std::clamp(c[i], 0.0f, 1.0f) : c[i];
}
void WebGLVkContext::colorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    colorMask_[0] = r; colorMask_[1] = g; colorMask_[2] = b; colorMask_[3] = a;
    pipelineStateChanged();
}

void WebGLVkContext::stencilFunc(GLenum func, GLint ref, GLuint mask) {
    stencilFuncSeparate(0x0408 /* GL_FRONT_AND_BACK */, func, ref, mask);
}
void WebGLVkContext::stencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask) {
    if (face == GL_FRONT || face == 0x0408) {
        stencilFuncFront_ = func;
        stencilRefFront_ = ref;
        stencilValueMaskFront_ = mask;
    }
    if (face == GL_BACK || face == 0x0408) {
        stencilFuncBack_ = func;
        stencilRefBack_ = ref;
        stencilValueMaskBack_ = mask;
    }
    pipelineStateChanged();
}
void WebGLVkContext::stencilOp(GLenum fail, GLenum zfail, GLenum zpass) {
    stencilOpSeparate(0x0408 /* GL_FRONT_AND_BACK */, fail, zfail, zpass);
}
void WebGLVkContext::stencilOpSeparate(GLenum face, GLenum fail, GLenum zfail, GLenum zpass) {
    if (face == GL_FRONT || face == 0x0408) {
        stencilFailFront_ = fail;
        stencilPassDepthFailFront_ = zfail;
        stencilPassDepthPassFront_ = zpass;
    }
    if (face == GL_BACK || face == 0x0408) {
        stencilFailBack_ = fail;
        stencilPassDepthFailBack_ = zfail;
        stencilPassDepthPassBack_ = zpass;
    }
    pipelineStateChanged();
}
void WebGLVkContext::stencilMask(GLuint mask) {
    stencilMaskSeparate(0x0408 /* GL_FRONT_AND_BACK */, mask);
}
void WebGLVkContext::stencilMaskSeparate(GLenum face, GLuint mask) {
    if (face == GL_FRONT || face == 0x0408) {
        stencilWriteMaskFront_ = mask;
    }
    if (face == GL_BACK || face == 0x0408) {
        stencilWriteMaskBack_ = mask;
    }
    pipelineStateChanged();
}

void WebGLVkContext::cullFace(GLenum mode) {
    cullFaceMode_ = mode;
    pipelineStateChanged();
}
void WebGLVkContext::frontFace(GLenum mode) {
    frontFaceMode_ = mode;
    pipelineStateChanged();
}
void WebGLVkContext::lineWidth(GLfloat width) {
    if (!(width > 0.0f)) {
        setSyntheticError(GL_INVALID_VALUE);  // also NaN
        return;
    }
    lineWidth_ = width;
}
void WebGLVkContext::polygonOffset(GLfloat factor, GLfloat units) {
    polygonOffsetFactor_ = factor;
    polygonOffsetUnits_ = units;
    polygonOffsetClamp_ = 0.0f;
}
void WebGLVkContext::polygonOffsetClamp(GLfloat factor, GLfloat units, GLfloat clamp) {
    if (!offsetClampExtEnabled_) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    polygonOffsetFactor_ = factor;
    polygonOffsetUnits_ = units;
    polygonOffsetClamp_ = clamp;
}
void WebGLVkContext::polygonMode(GLenum face, GLenum mode) {
    if (!polygonModeExtEnabled_) {
        setSyntheticError(GL_INVALID_OPERATION);
        return;
    }
    // FRONT_AND_BACK only; LINE_WEBGL or FILL_WEBGL.
    if (face != 0x0408 || (mode != 0x1B01 && mode != 0x1B02)) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    pipelineStateChanged();
    polygonMode_ = mode;
}
void WebGLVkContext::sampleCoverage(GLfloat value, GLboolean invert) {
    sampleCoverageValue_ = std::clamp(value, 0.0f, 1.0f);
    sampleCoverageInvert_ = invert != GL_FALSE;
    pipelineStateChanged();
}
void WebGLVkContext::hint(GLenum target, GLenum mode) {
    if ((target != GL_GENERATE_MIPMAP_HINT && target != GL_FRAGMENT_SHADER_DERIVATIVE_HINT) ||
        (mode != GL_DONT_CARE && mode != GL_FASTEST && mode != GL_NICEST)) {
        setSyntheticError(GL_INVALID_ENUM);
        return;
    }
    // Recorded for getParameter; mipmaps and derivatives are computed one way.
    (target == GL_GENERATE_MIPMAP_HINT ? generateMipmapHint_ : derivativeHint_) = mode;
}

void WebGLVkContext::pixelStorei(GLenum pname, GLint param) {
    auto alignment = [&](int32_t& out) {
        if (param == 1 || param == 2 || param == 4 || param == 8) out = param;
        else setSyntheticError(GL_INVALID_VALUE);
    };
    auto count = [&](int32_t& out) {
        if (param >= 0) out = param;
        else setSyntheticError(GL_INVALID_VALUE);
    };
    switch (pname) {
        case GL_UNPACK_ALIGNMENT: alignment(unpack_.alignment); break;
        case GL_PACK_ALIGNMENT: alignment(pack_.alignment); break;
        case GL_UNPACK_ROW_LENGTH: count(unpack_.rowLength); break;
        case GL_UNPACK_IMAGE_HEIGHT: count(unpack_.imageHeight); break;
        case GL_UNPACK_SKIP_PIXELS: count(unpack_.skipPixels); break;
        case GL_UNPACK_SKIP_ROWS: count(unpack_.skipRows); break;
        case GL_UNPACK_SKIP_IMAGES: count(unpack_.skipImages); break;
        case GL_PACK_ROW_LENGTH: count(pack_.rowLength); break;
        case GL_PACK_SKIP_PIXELS: count(pack_.skipPixels); break;
        case GL_PACK_SKIP_ROWS: count(pack_.skipRows); break;
        case GL_UNPACK_FLIP_Y_WEBGL: unpackFlipY_ = param != 0; break;
        case GL_UNPACK_PREMULTIPLY_ALPHA_WEBGL: unpackPremultiplyAlpha_ = param != 0; break;
        case GL_UNPACK_COLORSPACE_CONVERSION_WEBGL:
            if (param == GL_NONE || param == 0x9244 /* BROWSER_DEFAULT_WEBGL */) unpackColorspaceConversion_ = param;
            else setSyntheticError(GL_INVALID_ENUM);
            break;
        default: setSyntheticError(GL_INVALID_ENUM); break;
    }
}

GLint WebGLVkContext::getPixelStorei(GLenum pname) const {
    switch (pname) {
        case GL_UNPACK_ALIGNMENT: return unpack_.alignment;
        case GL_PACK_ALIGNMENT: return pack_.alignment;
        case GL_UNPACK_ROW_LENGTH: return unpack_.rowLength;
        case GL_UNPACK_IMAGE_HEIGHT: return unpack_.imageHeight;
        case GL_UNPACK_SKIP_PIXELS: return unpack_.skipPixels;
        case GL_UNPACK_SKIP_ROWS: return unpack_.skipRows;
        case GL_UNPACK_SKIP_IMAGES: return unpack_.skipImages;
        case GL_PACK_ROW_LENGTH: return pack_.rowLength;
        case GL_PACK_SKIP_PIXELS: return pack_.skipPixels;
        case GL_PACK_SKIP_ROWS: return pack_.skipRows;
        case GL_UNPACK_FLIP_Y_WEBGL: return unpackFlipY_ ? 1 : 0;
        case GL_UNPACK_PREMULTIPLY_ALPHA_WEBGL: return unpackPremultiplyAlpha_ ? 1 : 0;
        case GL_UNPACK_COLORSPACE_CONVERSION_WEBGL: return unpackColorspaceConversion_;
        default: return 0;
    }
}

// ---------------------------------------------------------------------------
// Vertex Arrays (VAO)
// ---------------------------------------------------------------------------

WebGLVertexArrayObject WebGLVkContext::createVertexArray(GLuint id) {
    vaos_[id] = VkVAOResource{};
    return {id};
}

void WebGLVkContext::deleteVertexArray(WebGLVertexArrayObject vao) {
    if (auto it = vaos_.find(vao.id); vao.id != 0 && it != vaos_.end()) {
        for (VkVertexAttribute& a : it->second.attributes) nameBuffer(a.bufferId, 0);
        nameBuffer(it->second.elementArrayBufferId, 0);
        vaos_.erase(it);
        if (currentVaoId_ == vao.id) {
            currentVaoId_ = 0;
            currentVao_ = &vaos_[0];
        }
    }
}

bool WebGLVkContext::bindVertexArray(WebGLVertexArrayObject vao) {
    auto it = vaos_.find(vao.id);
    if (it == vaos_.end()) {
        setSyntheticError(GL_INVALID_OPERATION);  // deleted, or from before a context loss
        return false;
    }
    it->second.everBound = true;
    currentVaoId_ = vao.id;
    currentVao_ = &it->second;
    boundElementArrayBuffer_ = it->second.elementArrayBufferId;
    return true;
}

GLboolean WebGLVkContext::isVertexArray(WebGLVertexArrayObject vao) const {
    auto it = vao.id != 0 ? vaos_.find(vao.id) : vaos_.end();
    return it != vaos_.end() && it->second.everBound ? GL_TRUE : GL_FALSE;
}

} // namespace bro::webgl::vk

