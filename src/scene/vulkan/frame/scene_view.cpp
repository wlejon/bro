#include "scene/vulkan/frame/scene_view.h"

#include "scene/depth_policy.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

bromath::Mat4 toVulkanClip(const bromath::Mat4& proj) {
    bromath::Mat4 out = proj;
    for (int c = 0; c < 4; ++c) out.at(1, c) = -out.at(1, c);
    return out;
}

bromath::Mat4 eyeRelative(const bromath::Mat4& world, const bromath::Vec3& eye) {
    bromath::Mat4 out = world;
    out.at(0, 3) -= eye.x;
    out.at(1, 3) -= eye.y;
    out.at(2, 3) -= eye.z;
    return out;
}

bromath::Mat4 rebased(const bromath::Mat4& m, const bromath::Vec3& offset) {
    if (offset.x == 0.0f && offset.y == 0.0f && offset.z == 0.0f) return m;
    return bromath::mmul(m, bromath::mtranslate(offset));
}

SceneView SceneView::make(const bromath::Mat4& view, const bromath::Mat4& projection,
                          const bromath::Vec3& eye, float nearZ, float farZ,
                          bool perspective, uint32_t width, uint32_t height) {
    SceneView v;
    v.view = view;
    v.proj = toVulkanClip(projection);
    v.viewProj = bromath::mmul(v.proj, view);
    v.frustum = makeFrustum(v.viewProj);
    // The eye maps to the view origin, so view * T(eye) is the view with its
    // translation dropped — built that way rather than by multiplying, which
    // would round the large -R*eye term back in.
    v.relView = view;
    v.relView.at(0, 3) = 0.0f;
    v.relView.at(1, 3) = 0.0f;
    v.relView.at(2, 3) = 0.0f;
    v.relViewProj = bromath::mmul(v.proj, v.relView);
    v.steadyViewProj = v.relViewProj;
    v.invRelView = bromath::minverse(v.relView);
    v.invProj = bromath::minverse(v.proj);
    v.eye = eye;
    v.nearZ = nearZ;
    v.farZ = farZ;
    v.perspective = perspective;
    v.width = width;
    v.height = height;
    return v;
}

void SceneView::jitterBy(const std::array<float, 2>& pixels) {
    if (width == 0 || height == 0) return;
    const float dx = 2.0f * (pixels[0] - jitter[0]) / static_cast<float>(width);
    const float dy = 2.0f * (pixels[1] - jitter[1]) / static_cast<float>(height);
    for (int c = 0; c < 4; ++c) {
        proj.at(0, c) += dx * proj.at(3, c);
        proj.at(1, c) += dy * proj.at(3, c);
    }
    jitter = pixels;
    relViewProj = bromath::mmul(proj, relView);
    invProj = bromath::minverse(proj);
}

SceneView SceneView::steady() const {
    SceneView v = *this;
    if (jitter[0] != 0.0f || jitter[1] != 0.0f) v.jitterBy({0.0f, 0.0f});
    return v;
}

SceneView SceneView::fromCamera(const SceneGraph& graph, uint32_t width, uint32_t height) {
    SceneView v = make(graph.viewMatrix(), graph.projectionMatrix(), graph.cameraEye(), graph.cameraNearZ(),
                       graph.cameraFarZ(), graph.cameraIsPerspective(), width, height);
    v.origin = graph.cameraOrigin();
    return v;
}

SceneCameraUniforms SceneView::uniforms(const SceneRenderer* fog) const {
    SceneCameraUniforms cam{};
    std::memcpy(cam.view, relView.data, sizeof(cam.view));
    std::memcpy(cam.proj, proj.data, sizeof(cam.proj));
    std::memcpy(cam.viewProj, relViewProj.data, sizeof(cam.viewProj));
    std::memcpy(cam.invView, invRelView.data, sizeof(cam.invView));
    std::memcpy(cam.invProj, invProj.data, sizeof(cam.invProj));
    const double absEyeX = origin[0] + static_cast<double>(eye.x);
    const double absEyeY = origin[1] + static_cast<double>(eye.y);
    const double absEyeZ = origin[2] + static_cast<double>(eye.z);
    cam.eyeWorld[0] = static_cast<float>(absEyeX);
    cam.eyeWorld[1] = static_cast<float>(absEyeY);
    cam.eyeWorld[2] = static_cast<float>(absEyeZ);
    cam.viewport[0] = static_cast<float>(width);
    cam.viewport[1] = static_cast<float>(height);
    cam.viewport[2] = nearZ;
    cam.viewport[3] = farZ;
    cam.frame[0] = static_cast<float>(frameIndex & 0xFFFFu);
    // (Gathered over renders, a dither that moves averages away.)
    const bool gathered = jitter[0] != 0.0f || jitter[1] != 0.0f;
    cam.frame[2] = gathered ? 5.588238f * static_cast<float>(1u + frameIndex % 64u) : 0.0f;
    cam.frame[3] = sinceLast;
    if (fog) {
        cam.frame[1] = static_cast<float>(fog->debugView());
        cam.fogParams[0] = fog->fogStart();
        cam.fogParams[1] = fog->fogEnd();
        cam.fogParams[2] = fog->fogDensity();
        cam.fogParams[3] = fog->fogStartDist();
        cam.fogColor[0] = fog->fogColor()[0];
        cam.fogColor[1] = fog->fogColor()[1];
        cam.fogColor[2] = fog->fogColor()[2];
        cam.fogColor[3] = fog->fogHeightFalloff();
        const float* windDir = fog->windDir();
        cam.wind[0] = windDir[0];
        cam.wind[1] = windDir[1];
        cam.wind[2] = windDir[2];
        cam.wind[3] = fog->windStrength();
        cam.windParams[0] = fog->windTime();
        cam.windParams[1] = fog->windFrequency();
        // The eye's share of the sway phase (wind_delta in common/scene.bk),
        // reduced in double so a far eye does not round the phase away.
        const double phase = 0.3 * absEyeX + 0.5 * absEyeZ;
        cam.windParams[2] = static_cast<float>(std::fmod(phase, 2.0 * 3.14159265358979323846));
        cam.windParams[3] = fog->windClock();
        const WindFieldState wf = fog->windField();
        cam.windField[0] = wf.dirX;
        cam.windField[1] = wf.dirZ;
        cam.windField[2] = wf.base;
        cam.windField[3] = wf.gustSpeed;
        cam.windGust[0] = wf.gust;
        cam.windGust[1] = wf.invAlong;
        cam.windGust[2] = wf.invAcross;
        cam.windGust[3] = fog->wetness();
        cam.snow[0] = fog->snowCover();
        cam.snow[1] = fog->snowRise();
        const DrawnLook& look = fog->drawn();
        cam.drawn[0] = look.on ? 1.0f : 0.0f;
        cam.drawn[1] = look.edge;
        cam.drawn[2] = look.flat;
        cam.drawn[3] = look.lines;
        for (int i = 0; i < 3; ++i) {
            cam.drawnShade[i] = look.shade[i];
            cam.drawnLine[i] = look.line[i];
            cam.drawnSkin[i] = look.skin[i];
        }
        cam.drawnShade[3] = look.rich;
        cam.drawnLine[3] = look.lineReach;
        cam.drawnSkin[3] = look.rim;
        const ClearView& clear = fog->clearView();
        if (clear.radius > 0.0f) {
            cam.clearView[0] = static_cast<float>(clear.at[0] - absEyeX);
            cam.clearView[1] = static_cast<float>(clear.at[1] - absEyeY);
            cam.clearView[2] = static_cast<float>(clear.at[2] - absEyeZ);
            cam.clearView[3] = clear.radius;
            cam.clearMore[0] = static_cast<float>(clear.floor - absEyeY);
            cam.clearMore[1] = 1.0f - clear.left;
            for (int k = 0; k < ClearView::kBoxes; ++k) {
                const ClearView::Box& b = clear.boxes[k];
                cam.clearBox[k][0] = static_cast<float>(b.at[0] - absEyeX);
                cam.clearBox[k][1] = static_cast<float>(b.at[1] - absEyeY);
                cam.clearBox[k][2] = static_cast<float>(b.at[2] - absEyeZ);
                cam.clearBox[k][3] = b.gone;
                for (int i = 0; i < 3; ++i) cam.clearHalf[k][i] = b.half[i];
                cam.clearHalf[k][3] = b.yaw;
            }
        }
    }
    return cam;
}

}  // namespace bro::scene::vk
