#pragma once

// Real-code headless Vulkan 1.3 conformance suite for bro's WebGL2 subsystem
// (src/webgl/webgl2_context.{h,cpp}, src/webgl/client/*, src/webgl/vulkan/*):
//   1. Context-loss / restore / forbidRestore / takeLostError / monotonic object-ID
//      state machine (WebGL 1.0 §5.15.3–5.15.4) + stale pre-loss ID rejection.
//   2. Framebuffer completeness, attachment lifecycle, real GLSL ES 3.00 depth-tested
//      rendering, blitFramebuffer to default canvas, and live attached-texture deletion.
//   3. VAO attribute isolation across two VAOs, sticky first-error semantics, bound
//      resource deletion unbinding, pipelined endFrame(mayLag=true) across mid-stream
//      resizes, teardown callback firing, and 0 Vulkan validation errors post-teardown.

#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "webgl/client/webgl_thread.h"
#include "webgl/vulkan/webgl_vk_context.h"
#include "webgl/webgl2_context.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace bro::webgl_conformance {

namespace {

int gWglFailures = 0;

void wglCheck(bool cond, const char* expr, int line) {
    if (!cond) {
        tellFormalFailure("webgl-conformance", expr, __FILE__, line);
        ++gWglFailures;
    }
}

#define WGL_CHECK(cond) wglCheck((cond), #cond, __LINE__)

GLenum syncGetError(webgl::WebGLClient& cl) {
    return cl.sync([](webgl::vk::WebGLVkContext& gl) { return gl.getError(); });
}

std::array<uint8_t, 4> readFirstCanvasPixel(webgl::WebGL2RenderingContext& ctx) {
    std::vector<uint8_t> px;
    if (!ctx.readCanvasPixels(px) || px.size() < 4) return {0, 0, 0, 0};
    return {px[0], px[1], px[2], px[3]};
}

webgl::WebGLProgram compileColorProgram(webgl::WebGL2RenderingContext& ctx, webgl::WebGLClient& cl) {
    static const char* kVert =
        "#version 300 es\n"
        "layout(location = 0) in vec3 a_pos;\n"
        "layout(location = 1) in vec4 a_col;\n"
        "out vec4 v_col;\n"
        "void main() {\n"
        "    v_col = a_col;\n"
        "    gl_Position = vec4(a_pos, 1.0);\n"
        "}\n";
    static const char* kFrag =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec4 v_col;\n"
        "out vec4 outColor;\n"
        "void main() {\n"
        "    outColor = v_col;\n"
        "}\n";

    const GLuint vsId = ctx.newObjectId();
    const GLuint fsId = ctx.newObjectId();
    const GLuint progId = ctx.newObjectId();
    webgl::WebGLShader vs{vsId};
    webgl::WebGLShader fs{fsId};
    webgl::WebGLProgram prog{progId};

    cl.createShader(vsId, GL_VERTEX_SHADER);
    cl.shaderSource(vs, kVert);
    cl.compileShader(vs);
    cl.createShader(fsId, GL_FRAGMENT_SHADER);
    cl.shaderSource(fs, kFrag);
    cl.compileShader(fs);
    cl.createProgram(progId);
    cl.attachShader(prog, vs);
    cl.attachShader(prog, fs);
    cl.linkProgram(prog);

    GLint vsOk = 0, fsOk = 0, linkOk = 0;
    cl.sync([&](webgl::vk::WebGLVkContext& gl) {
        vsOk = gl.getShaderParameter(vs, GL_COMPILE_STATUS);
        fsOk = gl.getShaderParameter(fs, GL_COMPILE_STATUS);
        linkOk = gl.getProgramParameter(prog, GL_LINK_STATUS);
    });
    WGL_CHECK(vsOk == GL_TRUE);
    WGL_CHECK(fsOk == GL_TRUE);
    WGL_CHECK(linkOk == GL_TRUE);
    cl.deleteShader(vs);
    cl.deleteShader(fs);
    return prog;
}

// Builds two fullscreen triangles (6 vertices) at constant depth `z` and RGBA color.
std::array<float, 6 * 7> makeFullscreenQuad(float z, float r, float g, float b, float a) {
    return {
        -1.0f, -1.0f, z, r, g, b, a,
         1.0f, -1.0f, z, r, g, b, a,
         1.0f,  1.0f, z, r, g, b, a,
        -1.0f, -1.0f, z, r, g, b, a,
         1.0f,  1.0f, z, r, g, b, a,
        -1.0f,  1.0f, z, r, g, b, a,
    };
}

// ---------------------------------------------------------------------------
// Suite 1: Context loss / restore / forbidRestore / takeLostError / stale IDs
// ---------------------------------------------------------------------------
void testContextLossAndRestoreStateMachine(render::VulkanContext& device,
                                           const std::shared_ptr<webgl::WebGLThread>& thread) {
    using CE = webgl::WebGL2RenderingContext::ContextEvent;
    webgl::WebGL2RenderingContext ctx(32, 32, device, {}, thread);
    WGL_CHECK(!ctx.isContextLost());
    WGL_CHECK(ctx.client() != nullptr);
    WGL_CHECK(ctx.takeContextEvent() == CE::None);
    WGL_CHECK(ctx.takeLostError() == GL_NO_ERROR);

    // Calling restoreContext() while NOT lost must raise GL_INVALID_OPERATION.
    ctx.restoreContext();
    WGL_CHECK(!ctx.isContextLost());
    WGL_CHECK(ctx.takeContextEvent() == CE::None);
    WGL_CHECK(syncGetError(*ctx.client()) == GL_INVALID_OPERATION);
    WGL_CHECK(syncGetError(*ctx.client()) == GL_NO_ERROR);

    // Create & bind real pre-loss objects and paint canvas red.
    webgl::WebGLClient& cl1 = *ctx.client();
    const GLuint oldBufId = ctx.newObjectId();
    const GLuint oldTexId = ctx.newObjectId();
    const GLuint oldFboId = ctx.newObjectId();
    cl1.createBuffer(oldBufId);
    cl1.bindBuffer(GL_ARRAY_BUFFER, webgl::WebGLBuffer{oldBufId});
    cl1.createTexture(oldTexId);
    cl1.bindTexture(GL_TEXTURE_2D, webgl::WebGLTexture{oldTexId});
    cl1.createFramebuffer(oldFboId);
    cl1.bindFramebuffer(GL_FRAMEBUFFER, webgl::WebGLFramebuffer{oldFboId});
    cl1.bindFramebuffer(GL_FRAMEBUFFER, webgl::WebGLFramebuffer{0});
    cl1.clearColor(1.0f, 0.0f, 0.0f, 1.0f);
    cl1.clear(GL_COLOR_BUFFER_BIT);
    WGL_CHECK(readFirstCanvasPixel(ctx) == (std::array<uint8_t, 4>{255, 0, 0, 255}));
    WGL_CHECK(syncGetError(cl1) == GL_NO_ERROR);

    // Lose context: client becomes null, frameEnd empty, readCanvasPixels false,
    // takeLostError returns CONTEXT_LOST_WEBGL (0x9242) once then GL_NO_ERROR.
    ctx.loseContext();
    WGL_CHECK(ctx.isContextLost());
    WGL_CHECK(ctx.client() == nullptr);
    WGL_CHECK(ctx.frameEnd().image == VK_NULL_HANDLE);
    std::vector<uint8_t> lostPx;
    WGL_CHECK(!ctx.readCanvasPixels(lostPx));
    WGL_CHECK(ctx.takeLostError() == 0x9242u);
    WGL_CHECK(ctx.takeLostError() == GL_NO_ERROR);

    // Calling restoreContext() BEFORE Lost event is consumed must do nothing but raise INVALID_OPERATION.
    ctx.restoreContext();
    WGL_CHECK(ctx.takeLostError() == GL_INVALID_OPERATION);
    WGL_CHECK(ctx.takeContextEvent() == CE::Lost);
    WGL_CHECK(ctx.isContextLost());
    WGL_CHECK(ctx.takeContextEvent() == CE::None);

    // A second loseContext() while already lost is INVALID_OPERATION, and must NOT re-emit Lost or 0x9242.
    ctx.loseContext();
    WGL_CHECK(ctx.takeContextEvent() == CE::None);
    WGL_CHECK(ctx.takeLostError() == GL_INVALID_OPERATION);
    WGL_CHECK(ctx.takeLostError() == GL_NO_ERROR);

    // Valid restore sequence: restoreContext() -> takeContextEvent() == Restored.
    ctx.restoreContext();
    WGL_CHECK(ctx.isContextLost());  // not restored until Restored event is taken
    WGL_CHECK(ctx.takeContextEvent() == CE::Restored);
    WGL_CHECK(!ctx.isContextLost());
    WGL_CHECK(ctx.client() != nullptr);

    // Restored drawing buffer starts fresh (0, 0, 0, 0), object IDs continue monotonically,
    // and pre-loss object IDs do NOT exist in the restored backend.
    WGL_CHECK(readFirstCanvasPixel(ctx) == (std::array<uint8_t, 4>{0, 0, 0, 0}));
    const GLuint postRestoreId = ctx.newObjectId();
    WGL_CHECK(postRestoreId > oldFboId);

    webgl::WebGLClient& cl2 = *ctx.client();
    GLboolean staleBuf = GL_TRUE, staleTex = GL_TRUE, staleFbo = GL_TRUE;
    cl2.sync([&](webgl::vk::WebGLVkContext& gl) {
        staleBuf = gl.isBuffer(webgl::WebGLBuffer{oldBufId});
        staleTex = gl.isTexture(webgl::WebGLTexture{oldTexId});
        staleFbo = gl.isFramebuffer(webgl::WebGLFramebuffer{oldFboId});
    });
    WGL_CHECK(staleBuf == GL_FALSE);
    WGL_CHECK(staleTex == GL_FALSE);
    WGL_CHECK(staleFbo == GL_FALSE);

    // Attempting to bind a stale pre-loss buffer must fail cleanly with GL_INVALID_OPERATION.
    cl2.bindBuffer(GL_ARRAY_BUFFER, webgl::WebGLBuffer{oldBufId});
    WGL_CHECK(syncGetError(cl2) == GL_INVALID_OPERATION);
    WGL_CHECK(syncGetError(cl2) == GL_NO_ERROR);

    // forbidRestore() blocks restoration permanently after a context loss.
    ctx.loseContext();
    WGL_CHECK(ctx.takeContextEvent() == CE::Lost);
    ctx.forbidRestore();
    ctx.restoreContext();
    WGL_CHECK(ctx.takeContextEvent() == CE::None);
    WGL_CHECK(ctx.isContextLost());
    WGL_CHECK(ctx.client() == nullptr);
}

// ---------------------------------------------------------------------------
// Suite 2: Framebuffer completeness, depth testing, blitFramebuffer, deletion
// ---------------------------------------------------------------------------
void testFramebufferDepthBlitAndDeletion(render::VulkanContext& device,
                                         const std::shared_ptr<webgl::WebGLThread>& thread) {
    webgl::WebGL2RenderingContext ctx(32, 32, device, {}, thread);
    webgl::WebGLClient& cl = *ctx.client();

    const GLuint fboId = ctx.newObjectId();
    const GLuint texId = ctx.newObjectId();
    const GLuint rboId = ctx.newObjectId();
    const webgl::WebGLFramebuffer fbo{fboId};
    const webgl::WebGLTexture tex{texId};
    const webgl::WebGLRenderbuffer rbo{rboId};

    cl.createFramebuffer(fboId);
    cl.bindFramebuffer(GL_FRAMEBUFFER, fbo);

    // Empty FBO must report FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT.
    GLenum emptyStatus = 0;
    cl.sync([&](webgl::vk::WebGLVkContext& gl) { emptyStatus = gl.checkFramebufferStatus(GL_FRAMEBUFFER); });
    WGL_CHECK(emptyStatus == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);

    // Attach 32x32 RGBA8 texture + 32x32 DEPTH_COMPONENT16 renderbuffer -> COMPLETE.
    cl.createTexture(texId);
    cl.bindTexture(GL_TEXTURE_2D, tex);
    cl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    cl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    cl.texImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr, 0);
    cl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);

    cl.createRenderbuffer(rboId);
    cl.bindRenderbuffer(GL_RENDERBUFFER, rbo);
    cl.renderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 32, 32);
    cl.framebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rbo);

    GLenum completeStatus = 0;
    cl.sync([&](webgl::vk::WebGLVkContext& gl) { completeStatus = gl.checkFramebufferStatus(GL_FRAMEBUFFER); });
    WGL_CHECK(completeStatus == GL_FRAMEBUFFER_COMPLETE);

    // Clear color + depth, then draw:
    //   1. near green quad  (z = -0.5)
    //   2. far red quad     (z = +0.5) — must be occluded under GL_LESS
    //   3. closer blue quad (z = -0.8) — must overwrite near green under GL_LESS
    webgl::WebGLProgram prog = compileColorProgram(ctx, cl);
    const GLuint vboId = ctx.newObjectId();
    const webgl::WebGLBuffer vbo{vboId};
    const auto nearGreen = makeFullscreenQuad(-0.5f, 0.0f, 1.0f, 0.0f, 1.0f);
    const auto farRed = makeFullscreenQuad(0.5f, 1.0f, 0.0f, 0.0f, 1.0f);
    const auto closerBlue = makeFullscreenQuad(-0.8f, 0.0f, 0.0f, 1.0f, 1.0f);
    std::array<float, 18 * 7> verts{};
    std::memcpy(verts.data(), nearGreen.data(), sizeof(nearGreen));
    std::memcpy(verts.data() + nearGreen.size(), farRed.data(), sizeof(farRed));
    std::memcpy(verts.data() + 2 * nearGreen.size(), closerBlue.data(), sizeof(closerBlue));

    cl.createBuffer(vboId);
    cl.bindBuffer(GL_ARRAY_BUFFER, vbo);
    cl.bufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(verts)), verts.data(), GL_STATIC_DRAW);
    cl.enableVertexAttribArray(0);
    cl.vertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), 0);
    cl.enableVertexAttribArray(1);
    cl.vertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 7 * sizeof(float), 3 * sizeof(float));

    cl.viewport(0, 0, 32, 32);
    cl.clearColor(0.0f, 0.0f, 0.0f, 1.0f);
    cl.clearDepth(1.0f);
    cl.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    cl.enable(GL_DEPTH_TEST);
    cl.depthFunc(GL_LESS);
    cl.useProgram(prog);
    cl.drawArrays(GL_TRIANGLES, 0, 6);   // near green (z = -0.5)
    cl.drawArrays(GL_TRIANGLES, 6, 6);   // far red (z = +0.5) — must be occluded

    std::array<uint8_t, 4> fboPx{};
    cl.sync([&](webgl::vk::WebGLVkContext& gl) {
        gl.readPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, fboPx.data(), fboPx.size());
    });
    WGL_CHECK(fboPx == (std::array<uint8_t, 4>{0, 255, 0, 255}));

    // Draw closer blue quad (z = -0.8) to prove depth testing accepts closer geometry.
    cl.drawArrays(GL_TRIANGLES, 12, 6);
    cl.sync([&](webgl::vk::WebGLVkContext& gl) {
        gl.readPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, fboPx.data(), fboPx.size());
    });
    WGL_CHECK(fboPx == (std::array<uint8_t, 4>{0, 0, 255, 255}));

    // Blit FBO -> default drawing buffer (0) and verify canvas readback matches!
    cl.bindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    cl.bindFramebuffer(GL_DRAW_FRAMEBUFFER, webgl::WebGLFramebuffer{0});
    cl.blitFramebuffer(0, 0, 32, 32, 0, 0, 32, 32, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    WGL_CHECK(readFirstCanvasPixel(ctx) == (std::array<uint8_t, 4>{0, 0, 255, 255}));

    // Deleting the attached texture while bound to FBO must detach COLOR_ATTACHMENT0
    // (leaving the depth-only FBO complete per WebGL 2.0 / ES 3.0 §4.4.4), and deleting
    // the attached depth renderbuffer must detach DEPTH_ATTACHMENT making the FBO
    // FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT (with 0 Vulkan validation errors).
    cl.bindFramebuffer(GL_FRAMEBUFFER, fbo);
    cl.deleteTexture(tex);
    constexpr GLenum kFboAttachmentObjectType = 0x8CD0;  // GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE
    bool gotColorParam = false;
    GLenum colorTypeAfterDel = GL_TEXTURE;
    GLenum depthOnlyStatus = 0;
    cl.sync([&](webgl::vk::WebGLVkContext& gl) {
        webgl::vk::WebGLVkContext::AttachmentParameter ap;
        gotColorParam = gl.getFramebufferAttachmentParameter(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, kFboAttachmentObjectType, ap);
        colorTypeAfterDel = static_cast<GLenum>(ap.value);
        depthOnlyStatus = gl.checkFramebufferStatus(GL_FRAMEBUFFER);
    });
    WGL_CHECK(gotColorParam);
    WGL_CHECK(colorTypeAfterDel == GL_NONE);
    WGL_CHECK(depthOnlyStatus == GL_FRAMEBUFFER_COMPLETE);

    cl.deleteRenderbuffer(rbo);
    GLenum afterDelBothStatus = 0;
    cl.sync([&](webgl::vk::WebGLVkContext& gl) {
        afterDelBothStatus = gl.checkFramebufferStatus(GL_FRAMEBUFFER);
    });
    WGL_CHECK(afterDelBothStatus == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);

    // Deleting the currently bound FBO must unbind it back to 0.
    cl.deleteFramebuffer(fbo);
    GLuint boundDrawFbo = 999, boundReadFbo = 999;
    cl.sync([&](webgl::vk::WebGLVkContext& gl) {
        boundDrawFbo = gl.drawFramebufferBinding();
        boundReadFbo = gl.readFramebufferBinding();
    });
    WGL_CHECK(boundDrawFbo == 0);
    WGL_CHECK(boundReadFbo == 0);

    cl.deleteBuffer(vbo);
    cl.deleteProgram(prog);
    WGL_CHECK(syncGetError(cl) == GL_NO_ERROR);
}

// ---------------------------------------------------------------------------
// Suite 3: VAO isolation, sticky first-error, bound deletion unbind,
//          pipelined endFrame(mayLag=true) across mid-stream resizes, teardown
// ---------------------------------------------------------------------------
void testVaoErrorsDeletionAndPipelinedResize(render::VulkanContext& device,
                                             const std::shared_ptr<webgl::WebGLThread>& thread) {
    bool teardownFired = false;
    webgl::WebGL2RenderingContext* teardownPtr = nullptr;
    const webgl::WebGL2RenderingContext* expectedPtr = nullptr;

    {
        webgl::WebGL2RenderingContext ctx(32, 32, device, {}, thread);
        expectedPtr = &ctx;
        ctx.addTeardownCallback([&](webgl::WebGL2RenderingContext* self) {
            teardownFired = true;
            teardownPtr = self;
        });
        webgl::WebGLClient& cl = *ctx.client();

        // Sticky first-error semantics: first error wins until getError() clears it.
        cl.syntheticError(GL_INVALID_ENUM);
        cl.syntheticError(GL_INVALID_VALUE);
        cl.syntheticError(GL_OUT_OF_MEMORY);
        WGL_CHECK(syncGetError(cl) == GL_INVALID_ENUM);
        WGL_CHECK(syncGetError(cl) == GL_NO_ERROR);

        // Two VAOs with distinct vertex buffers (VAO1 = red, VAO2 = blue).
        webgl::WebGLProgram prog = compileColorProgram(ctx, cl);
        const GLuint vao1Id = ctx.newObjectId(), vao2Id = ctx.newObjectId();
        const GLuint vbo1Id = ctx.newObjectId(), vbo2Id = ctx.newObjectId();
        const webgl::WebGLVertexArrayObject vao1{vao1Id}, vao2{vao2Id};
        const webgl::WebGLBuffer vbo1{vbo1Id}, vbo2{vbo2Id};

        const auto redQuad = makeFullscreenQuad(0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
        const auto blueQuad = makeFullscreenQuad(0.0f, 0.0f, 0.0f, 1.0f, 1.0f);

        cl.createVertexArray(vao1Id);
        cl.bindVertexArray(vao1);
        cl.createBuffer(vbo1Id);
        cl.bindBuffer(GL_ARRAY_BUFFER, vbo1);
        cl.bufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(redQuad)), redQuad.data(), GL_STATIC_DRAW);
        cl.enableVertexAttribArray(0);
        cl.vertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), 0);
        cl.enableVertexAttribArray(1);
        cl.vertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 7 * sizeof(float), 3 * sizeof(float));

        cl.createVertexArray(vao2Id);
        cl.bindVertexArray(vao2);
        cl.createBuffer(vbo2Id);
        cl.bindBuffer(GL_ARRAY_BUFFER, vbo2);
        cl.bufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(blueQuad)), blueQuad.data(), GL_STATIC_DRAW);
        cl.enableVertexAttribArray(0);
        cl.vertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), 0);
        cl.enableVertexAttribArray(1);
        cl.vertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 7 * sizeof(float), 3 * sizeof(float));

        // Alternating VAO1 and VAO2 draws must preserve independent buffer/attribute bindings.
        cl.viewport(0, 0, 32, 32);
        cl.useProgram(prog);
        cl.bindVertexArray(vao1);
        cl.drawArrays(GL_TRIANGLES, 0, 6);
        WGL_CHECK(readFirstCanvasPixel(ctx) == (std::array<uint8_t, 4>{255, 0, 0, 255}));

        cl.bindVertexArray(vao2);
        cl.drawArrays(GL_TRIANGLES, 0, 6);
        WGL_CHECK(readFirstCanvasPixel(ctx) == (std::array<uint8_t, 4>{0, 0, 255, 255}));

        cl.bindVertexArray(vao1);
        cl.drawArrays(GL_TRIANGLES, 0, 6);
        WGL_CHECK(readFirstCanvasPixel(ctx) == (std::array<uint8_t, 4>{255, 0, 0, 255}));

        // Deleting the currently bound VAO and currently bound ARRAY_BUFFER unbinds them to 0.
        cl.deleteVertexArray(vao1);
        cl.deleteBuffer(vbo2);
        GLuint curVao = 999, curBuf = 999;
        cl.sync([&](webgl::vk::WebGLVkContext& gl) {
            curVao = gl.currentVertexArray();
            curBuf = gl.boundBuffer(GL_ARRAY_BUFFER);
        });
        WGL_CHECK(curVao == 0);
        WGL_CHECK(curBuf == 0);

        // Pipelined endFrame(mayLag=true) across mid-stream resizes must NEVER hand back
        // a stale pre-resize LayerImage dimension.
        struct SizeStep { int w; int h; float r; };
        const SizeStep steps[] = {
            {32, 32, 0.25f}, {32, 32, 0.50f},
            {64, 48, 0.75f}, {64, 48, 1.00f},
            {24, 40, 0.10f}, {24, 40, 0.90f},
        };
        for (const auto& s : steps) {
            ctx.resize(s.w, s.h);
            cl.viewport(0, 0, s.w, s.h);
            cl.clearColor(s.r, 0.0f, 1.0f - s.r, 1.0f);
            cl.clear(GL_COLOR_BUFFER_BIT);
            const render::LayerImage front = ctx.frameEnd(/*mayLag=*/true);
            WGL_CHECK(front.image != VK_NULL_HANDLE);
            WGL_CHECK(front.view != VK_NULL_HANDLE);
            WGL_CHECK(front.width == static_cast<uint32_t>(s.w));
            WGL_CHECK(front.height == static_cast<uint32_t>(s.h));
        }

        cl.deleteVertexArray(vao2);
        cl.deleteBuffer(vbo1);
        cl.deleteProgram(prog);
        WGL_CHECK(syncGetError(cl) == GL_NO_ERROR);
        WGL_CHECK(!teardownFired);
        WGL_CHECK(teardownPtr == nullptr);
    }

    WGL_CHECK(teardownFired);
    WGL_CHECK(teardownPtr == expectedPtr);
}

}  // namespace

inline int runWebGLRealConformance() {
    gWglFailures = 0;
    const uint64_t valBefore = render::vulkanValidationErrorCount();

    {
        render::VulkanContextConfig cfg;
        cfg.headless = true;
        cfg.enableValidation = !render::getAvailableValidationLayers().empty();
        cfg.enableDynamicRendering = true;

        render::VulkanContext device(cfg);
        if (!device.init()) {
            std::cerr << "  [SKIP] WebGL2 real conformance: headless Vulkan unavailable\n";
            return 0;
        }

        {
            auto thread = std::make_shared<webgl::WebGLThread>();
            testContextLossAndRestoreStateMachine(device, thread);
            testFramebufferDepthBlitAndDeletion(device, thread);
            testVaoErrorsDeletionAndPipelinedResize(device, thread);
        }
        device.queue().waitIdle();
    }

    const uint64_t valDelta = render::vulkanValidationErrorCount() - valBefore;
    if (valDelta > 0) {
        tellFormalFailure("webgl-conformance", std::to_string(valDelta) + " Vulkan validation error(s) detected");
        gWglFailures += static_cast<int>(valDelta);
    }
    return gWglFailures;
}

#undef WGL_CHECK

}  // namespace bro::webgl_conformance
