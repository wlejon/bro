#include "scene/vulkan/lighting/scene_lighting.h"

#include "render/vulkan_compute.h"
#include "scene/depth_policy.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/light_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/nodes/interior_volume_node.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/lighting/scene_atmosphere.h"
#include "scene/vulkan/lighting/scene_bounce.h"
#include "scene/vulkan/lighting/scene_environment.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

void setLight(SceneLightUniform& out, const LightNode& l, const bromath::Vec3& eye) {
    const auto& m = l.worldMatrix();
    out.position[0] = m.at(0, 3) - eye.x;
    out.position[1] = m.at(1, 3) - eye.y;
    out.position[2] = m.at(2, 3) - eye.z;
    out.position[3] = static_cast<float>(l.kind());
    bromath::Vec3 d = l.direction();
    const float len = std::sqrt(bromath::vdot(d, d));
    if (len > 1e-6f) d = d * (1.0f / len);
    out.direction[0] = d.x;
    out.direction[1] = d.y;
    out.direction[2] = d.z;
    out.direction[3] = l.range();
    const auto& c = l.color();
    out.color[0] = c.x;
    out.color[1] = c.y;
    out.color[2] = c.z;
    out.color[3] = l.intensity();
    out.shadow[0] = std::cos(l.innerAngle());
    out.shadow[1] = std::cos(l.outerAngle());
    out.shadow[2] = -1.0f;
    out.shadowReach[1] = l.kind() == LightNode::Kind::Directional ? 0.0f : l.radius();
}

// The index of the frame's light with a cover map (LightNode::cover): the
// first directional one with one (-1: none).
int coveredLight(const SceneRenderer& renderer) {
    const std::vector<LightNode*>& lights = renderer.frameLights();
    const int count = std::min(static_cast<int>(lights.size()), kSceneMaxLights);
    for (int i = 0; i < count; ++i)
        if (lights[i]->kind() == LightNode::Kind::Directional && lights[i]->cover().buffer) return i;
    return -1;
}

}  // namespace

void shadowMapUniform(const ShadowPlan& plan, const ShadowMapPlan& map, const bromath::Vec3& eye,
                      SceneShadowMapUniform& out) {
    // Clip -> (map uv, depth): x,y from [-1,1] to [0,1]; the clip y flip of
    // toVulkanClip matches the flip the shadow pass drew the pages with.
    // The maps are relative to the plan's eye; positions here to `eye`.
    bromath::Mat4 toUv = bromath::midentity();
    toUv.at(0, 0) = 0.5f;
    toUv.at(1, 1) = 0.5f;
    toUv.at(0, 3) = 0.5f;
    toUv.at(1, 3) = 0.5f;
    const bromath::Mat4 m = bromath::mmul(toUv, toVulkanClip(rebased(map.relViewProj, eye - plan.origin)));
    std::memcpy(out.matrix, m.data, sizeof(out.matrix));
    out.info[0] = static_cast<float>(map.firstEntry);
    out.info[1] = static_cast<float>(map.kind);
    out.info[2] = static_cast<float>(map.originX);
    out.info[3] = static_cast<float>(map.originY);
    out.bias[0] = map.bias;
    out.bias[1] = map.normalBias;
    out.bias[2] = map.texel;
    out.bias[3] = map.texelPerMetre;
    out.depth[0] = map.zNear;
    out.depth[1] = map.zFar;
    out.depth[2] = map.ortho ? 1.0f : 0.0f;
    out.depth[3] = static_cast<float>(map.level);
}

void shadowMovingUniform(const ShadowPlan& plan, float out[SP_MOVING_MAPS][4]) {
    for (int k = 0; k < SP_MOVING_MAPS; ++k) {
        const ShadowMovingMap& mm = plan.moving[k];
        const bool on = plan.movingSize > 0 && mm.level >= 0;
        out[k][0] = on ? static_cast<float>(mm.level) : -1.0f;
        out[k][1] = static_cast<float>(mm.originX);
        out[k][2] = static_cast<float>(mm.originY);
        out[k][3] = static_cast<float>(plan.movingSize);
    }
}

SceneLightingUniforms sceneLighting(const SceneRenderer& renderer, const SceneGpu& gpu, const SceneView& view) {
    const bromath::Vec3 eye = view.eye;
    SceneLightingUniforms light{};
    const ShadowPlan& plan = renderer.shadowPlan();
    const std::vector<LightNode*>& lights = renderer.frameLights();
    const int count = std::min(static_cast<int>(lights.size()), kSceneMaxLights);

    // The sun (decals light by it alone): the first directional light,
    // unless a later one casts shadows and it does not.
    const LightNode* sun = nullptr;
    int sunIndex = -1;
    for (int i = 0; i < count; ++i) {
        const LightNode& l = *lights[i];
        setLight(light.lights[i], l, eye);
        if (i < ShadowPlan::kMaxLights && plan.lightMap[i] >= 0 && plan.lightMapCount[i] > 0 && gpu.shadows.ready()) {
            light.lights[i].shadow[2] = static_cast<float>(plan.lightMap[i]);
            light.lights[i].shadow[3] = static_cast<float>(plan.lightMapCount[i]);
            light.lights[i].shadowReach[0] = plan.lightReach[i];
        }
        if (l.kind() != LightNode::Kind::Directional) continue;
        if (!sun || (l.castsShadow() && !sun->castsShadow())) {
            sun = &l;
            sunIndex = i;
        }
    }
    if (sun) {
        bromath::Vec3 dir = sun->direction();
        const float len = std::sqrt(bromath::vdot(dir, dir));
        if (len > 1e-6f) dir = dir * (1.0f / len);
        light.sunDirection[0] = dir.x;
        light.sunDirection[1] = dir.y;
        light.sunDirection[2] = dir.z;
        light.sunDirection[3] = static_cast<float>(sunIndex + 1);
        const auto& c = sun->color();
        light.sunColor[0] = c.x;
        light.sunColor[1] = c.y;
        light.sunColor[2] = c.z;
        light.sunColor[3] = sun->intensity();
    }

    const float* amb = renderer.ambient();
    light.ambientColor[0] = amb[0];
    light.ambientColor[1] = amb[1];
    light.ambientColor[2] = amb[2];
    light.ambientColor[3] = amb[3];

    // Shaded: the lit lights only (frameLights() puts them first); the dark
    // ones' entries stay filled for the sun's direction.
    light.params[0] = static_cast<float>(std::min(count, renderer.frameLitLights()));
    light.params[1] = static_cast<float>(plan.pcfTaps);
    light.params[2] = gpu.shadows.ready() ? 1.0f / static_cast<float>(gpu.shadows.pool.width) : 0.0f;
    light.params[3] = static_cast<float>(plan.poolColumns);
    light.shadowView[0] = plan.pixelAngle;
    light.shadowView[1] = plan.orthoPixel;
    light.shadowView[2] = plan.finestTexel;
    // The sway level, or -1 when the frame draws no moving maps (lit
    // shaders then read none).
    const bool moving = plan.movingSize > 0 && gpu.shadows.ready();
    light.shadowView[3] = moving ? static_cast<float>(plan.swayLevel) : -1.0f;
    shadowMovingUniform(plan, light.shadowMoving);
    // The sun's disc: its penumbra's width a metre along the light.
    light.shadowSoft[0] = 2.0f * renderer.atmosphere().sunAngularRadius;
    light.shadowSoft[2] = moving && plan.swaying ? static_cast<float>(plan.swayLevel) : -1.0f;
    for (int m = 0; m < plan.mapCount && m < kSceneMaxShadowMaps; ++m)
        shadowMapUniform(plan, plan.maps[m], eye, light.shadowMaps[m]);
    gpu.environment.fillLighting(light, renderer);
    gpu.atmosphere.fill(light.atm, eye);
    gpu.bounce.follow(light);
    double bounceAnchor[3];
    float bounceRT[3][3];
    renderer.resolveBounceFrame(view.origin, bounceAnchor, bounceRT);
    for (int r = 0; r < 3; ++r) {
        light.bounceFrame[r][0] = bounceRT[r][0];
        light.bounceFrame[r][1] = bounceRT[r][1];
        light.bounceFrame[r][2] = bounceRT[r][2];
        light.bounceFrame[r][3] = 0.0f;
    }
    const double relAbs[3] = {
        (view.origin[0] + static_cast<double>(eye.x)) - bounceAnchor[0],
        (view.origin[1] + static_cast<double>(eye.y)) - bounceAnchor[1],
        (view.origin[2] + static_cast<double>(eye.z)) - bounceAnchor[2],
    };
    const double bounceEye[3] = {
        bounceRT[0][0] * relAbs[0] + bounceRT[0][1] * relAbs[1] + bounceRT[0][2] * relAbs[2],
        bounceRT[1][0] * relAbs[0] + bounceRT[1][1] * relAbs[1] + bounceRT[1][2] * relAbs[2],
        bounceRT[2][0] * relAbs[0] + bounceRT[2][1] * relAbs[1] + bounceRT[2][2] * relAbs[2],
    };
    gpu.bounce.fillLighting(light, bounceEye, renderer.bounceIntensity());
    if (const int i = coveredLight(renderer); i >= 0 && gpu.sunCover.buffer != VK_NULL_HANDLE) {
        const LightNode::Cover& c = lights[i]->cover();
        light.cover[0] = static_cast<float>(c.origin[0] - view.origin[0] - static_cast<double>(eye.x));
        light.cover[1] = static_cast<float>(c.altitude - view.origin[1] - static_cast<double>(eye.y));
        light.cover[2] = static_cast<float>(c.origin[1] - view.origin[2] - static_cast<double>(eye.z));
        light.cover[3] = 1.0f / c.cell;
        light.coverSize[0] = static_cast<float>(c.width);
        light.coverSize[1] = static_cast<float>(c.height);
        light.coverSize[2] = static_cast<float>(i + 1);
    }
    return light;
}

VkDescriptorBufferInfo sunCoverBuffer(const SceneRenderer& renderer) {
    const int i = coveredLight(renderer);
    if (i < 0) return {};
    const render::ComputeBuffer& b = *renderer.frameLights()[i]->cover().buffer;
    return {b.buffer(), 0, b.size()};
}

void writeCameraSet(SceneFrame& frame) {
    const SceneCameraUniforms cam = frame.view.uniforms(&frame.renderer);
    const VkDescriptorBufferInfo camInfo = frame.gpu.device.frameUniform(&cam, sizeof(cam));
    const SceneDefaults& d = frame.gpu.defaults;
    frame.cameraSet = frame.gpu.device.frameSet(d.cameraLayout);
    SceneVkDescriptorWriter camWriter;
    camWriter.writeBuffer(0, camInfo.buffer, camInfo.range, camInfo.offset);
    camWriter.writeImage(1, d.black.view, d.sampler);
    camWriter.writeImage(2, d.black.view, d.nearestSampler);
    camWriter.updateSet(frame.gpu.device.device(), frame.cameraSet);
}

void uploadLocalLightingData(const SceneRenderer& renderer, SceneGpu& gpu, const bromath::Vec3& eye,
                             SceneLightingUniforms& uniforms, LocalLightingBuffers& out) {
    const SceneDefaults& d = gpu.defaults;
    const VkDescriptorBufferInfo fallback{d.dummyStorage.buffer, 0, d.dummyStorage.size};
    out.localLights = fallback;
    out.interiorVolumes = fallback;
    out.lightTiles = fallback;

    const std::vector<LightNode*>& localLights = renderer.frameLocalLights();
    const int localCount = std::min(static_cast<int>(localLights.size()), kSceneMaxLocalLights);
    if (localCount > 0) {
        std::vector<SceneLocalLightGpu> packed(static_cast<size_t>(localCount));
        for (int i = 0; i < localCount; ++i) {
            const LightNode& l = *localLights[i];
            const auto& m = l.worldMatrix();
            SceneLocalLightGpu& dst = packed[static_cast<size_t>(i)];
            dst.posType[0] = m.at(0, 3) - eye.x;
            dst.posType[1] = m.at(1, 3) - eye.y;
            dst.posType[2] = m.at(2, 3) - eye.z;
            dst.posType[3] = static_cast<float>(l.kind());

            bromath::Vec3 dir = l.direction();
            const float len = std::sqrt(bromath::vdot(dir, dir));
            if (len > 1e-6f) dir = dir * (1.0f / len);
            dst.dirRange[0] = dir.x;
            dst.dirRange[1] = dir.y;
            dst.dirRange[2] = dir.z;
            dst.dirRange[3] = l.range();

            const auto& c = l.color();
            dst.colorIntensity[0] = c.x;
            dst.colorIntensity[1] = c.y;
            dst.colorIntensity[2] = c.z;
            dst.colorIntensity[3] = l.intensity();

            dst.spotPad[0] = std::cos(l.innerAngle());
            dst.spotPad[1] = std::cos(l.outerAngle());
            dst.spotPad[2] = l.radius();
            dst.spotPad[3] = 0.0f;
        }
        const VkDescriptorBufferInfo uploaded =
            gpu.device.frameStorage(packed.data(), packed.size() * sizeof(SceneLocalLightGpu));
        if (uploaded.buffer != VK_NULL_HANDLE) out.localLights = uploaded;
    }

    const std::vector<const InteriorVolumeNode*>& volumes = renderer.frameInteriorVolumes();
    const int volumeCount = std::min(static_cast<int>(volumes.size()), kSceneMaxInteriorVolumes);
    if (volumeCount > 0) {
        std::vector<SceneInteriorVolumeGpu> packed(static_cast<size_t>(volumeCount));
        for (int i = 0; i < volumeCount; ++i) {
            const InteriorVolumeNode& v = *volumes[i];
            const bromath::Mat4 pw = eyeRelative(v.worldMatrix(), eye);
            const bromath::Mat4 inv = bromath::minverse(pw);
            SceneInteriorVolumeGpu& dst = packed[static_cast<size_t>(i)];
            for (int c = 0; c < 4; ++c) {
                dst.worldToLocalRow0[c] = inv.at(0, c);
                dst.worldToLocalRow1[c] = inv.at(1, c);
                dst.worldToLocalRow2[c] = inv.at(2, c);
            }
            auto axisLen = [&](int col) {
                return std::sqrt(pw.at(0, col) * pw.at(0, col) +
                                 pw.at(1, col) * pw.at(1, col) +
                                 pw.at(2, col) * pw.at(2, col));
            };
            dst.boxBlend[0] = axisLen(0);
            dst.boxBlend[1] = axisLen(1);
            dst.boxBlend[2] = axisLen(2);
            dst.boxBlend[3] = v.blendDistance();
            dst.vis[0] = v.skyVisibility();
            dst.vis[1] = v.sunVisibility();
            dst.vis[2] = v.windowDepth();
            dst.vis[3] = v.windowShare();
            const auto& ac = v.ambientColor();
            const float ai = v.ambientIntensity();
            dst.ambient[0] = ac.x * ai;
            dst.ambient[1] = ac.y * ai;
            dst.ambient[2] = ac.z * ai;
            dst.ambient[3] = 0.0f;
            const bromath::Vec3 wu = v.worldUp();
            dst.upShape[0] = wu.x;
            dst.upShape[1] = wu.y;
            dst.upShape[2] = wu.z;
            dst.upShape[3] = static_cast<float>(v.shape());
        }
        const VkDescriptorBufferInfo uploaded =
            gpu.device.frameStorage(packed.data(), packed.size() * sizeof(SceneInteriorVolumeGpu));
        if (uploaded.buffer != VK_NULL_HANDLE) out.interiorVolumes = uploaded;
    }

    uniforms.localParams[0] = static_cast<float>(localCount);
    uniforms.localParams[1] = static_cast<float>(volumeCount);
    uniforms.localParams[2] = 0.0f;
    uniforms.localParams[3] = 0.0f;
}

VkDescriptorSet writeLightingSet(SceneGpu& gpu, const SceneLightingUniforms& uniforms, VkImageView probeView,
                                 const SceneVkImage* shadeMap, const LocalLightingBuffers* local) {
    const SceneDefaults& d = gpu.defaults;
    const VkDescriptorBufferInfo ubo = gpu.device.frameUniform(&uniforms, sizeof(uniforms));
    VkDescriptorSet set = gpu.device.frameSet(d.lightingLayout);
    SceneVkDescriptorWriter writer;
    writer.writeBuffer(0, ubo.buffer, ubo.range, ubo.offset);
    // The shadow pages' pool and the moving atlas, through binding 16's compare sampler.
    writer.writeImage(1, gpu.shadows.poolView(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    writer.writeImage(15, gpu.shadows.movingView(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    writer.writeImage(2, probeView ? probeView : d.cube.view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    writer.writeImage(3, shadeMap ? shadeMap->view : d.white.view, VK_NULL_HANDLE,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    gpu.environment.writeBindings(writer, d);
    gpu.atmosphere.writeBindings(writer);
    const VkDescriptorBufferInfo table = gpu.shadows.table();
    writer.writeBuffer(14, table.buffer, table.range, table.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    const VkDescriptorBufferInfo fallback{d.dummyStorage.buffer, 0, d.dummyStorage.size};
    auto pick = [&](const VkDescriptorBufferInfo& info) {
        return info.buffer != VK_NULL_HANDLE && info.range > 0 ? info : fallback;
    };
    const VkDescriptorBufferInfo b17 = pick(local ? local->localLights : VkDescriptorBufferInfo{});
    const VkDescriptorBufferInfo b18 = pick(local ? local->interiorVolumes : VkDescriptorBufferInfo{});
    const VkDescriptorBufferInfo b19 = pick(local ? local->lightTiles : VkDescriptorBufferInfo{});
    writer.writeBuffer(17, b17.buffer, b17.range, b17.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    writer.writeBuffer(18, b18.buffer, b18.range, b18.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    writer.writeBuffer(19, b19.buffer, b19.range, b19.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    const SceneVkBuffer& probes = gpu.bounce.probes();
    if (probes.buffer != VK_NULL_HANDLE) {
        writer.writeBuffer(20, probes.buffer, probes.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    } else {
        writer.writeBuffer(20, fallback.buffer, fallback.range, fallback.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }
    const VkDescriptorBufferInfo cover = pick(gpu.sunCover);
    writer.writeBuffer(21, cover.buffer, cover.range, cover.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    writer.updateSet(gpu.device.device(), set);
    return set;
}

namespace {

void setProbe(SceneLightingUniforms& light, const ReflectionProbeNode& probe, uint32_t mipLevels,
              const bromath::Vec3& eye) {
    const bromath::Mat4 pw = eyeRelative(probe.worldMatrix(), eye);
    const bromath::Mat4 invPw = bromath::minverse(pw);
    std::memcpy(light.probeWorldToLocal, invPw.data, sizeof(light.probeWorldToLocal));
    std::memcpy(light.probeLocalToWorld, pw.data, sizeof(light.probeLocalToWorld));
    light.probePos[0] = pw.at(0, 3);
    light.probePos[1] = pw.at(1, 3);
    light.probePos[2] = pw.at(2, 3);
    light.probePos[3] = 1.0f;
    auto axisLength = [&](int c) {
        return std::sqrt(pw.at(0, c) * pw.at(0, c) + pw.at(1, c) * pw.at(1, c) + pw.at(2, c) * pw.at(2, c));
    };
    light.probeBoxSize[0] = axisLength(0);
    light.probeBoxSize[1] = axisLength(1);
    light.probeBoxSize[2] = axisLength(2);
    light.probeBoxSize[3] = probe.boxProjection() ? 1.0f : 0.0f;
    light.probeParams[0] = probe.intensity();
    light.probeParams[1] = probe.interior();
    light.probeParams[2] = static_cast<float>(mipLevels - 1);
}

void setShade(SceneLightingUniforms& light, const ShadeMapBinding& binding, const bromath::Vec3& eye) {
    light.shadeOrigin[0] = binding.origin.x - eye.x;
    light.shadeOrigin[1] = binding.origin.y - eye.y;
    light.shadeOrigin[2] = binding.origin.z - eye.z;
    light.shadeOrigin[3] = 1.0f;
    light.shadeParams[0] = binding.cellSize;
    light.shadeParams[1] = binding.hex ? 1.0f : 0.0f;
    light.shadeParams[2] = static_cast<float>(binding.width);
    light.shadeParams[3] = static_cast<float>(binding.height);
}

}  // namespace

VkDescriptorSet lightingSetFor(SceneFrame& frame, const ProbeLighting* probe, const ShadeMapBinding* shade) {
    if (!probe && !shade) return frame.lightingSet;
    const auto key = std::make_pair(probe ? probe->node->id() : 0u, shade ? shade->pixels : nullptr);
    if (auto it = frame.lightingSets.find(key); it != frame.lightingSets.end()) return it->second;

    SceneLightingUniforms light = frame.lighting;
    // A probe's slot (its index in frame.probeLightingSets, plus one): the
    // G-buffer keeps it, and the deferred light lights the pixel with a set
    // carrying that probe.
    // (The G-buffer has 7 bits for it, gbuffer::PROBE_MASK: past 127 probes
    // in one frame, the rest light without theirs.)
    size_t slot = 0;
    if (probe) {
        const auto it = std::find(frame.probeSlotNodes.begin(), frame.probeSlotNodes.end(), probe->node->id());
        slot = static_cast<size_t>(it - frame.probeSlotNodes.begin()) + 1;
        if (slot > 127) {
            probe = nullptr;
            slot = 0;
        }
    }
    if (probe) {
        setProbe(light, *probe->node, probe->mipLevels, frame.view.eye);
        light.probeParams[3] = static_cast<float>(slot);
    }
    const SceneVkImage* shadeImage = shade ? frame.gpu.resources.shadeMap(*shade) : nullptr;
    if (shadeImage) setShade(light, *shade, frame.view.eye);
    const LocalLightingBuffers local{frame.localLightsBuf, frame.interiorVolumesBuf, frame.lightTilesBuf};
    VkDescriptorSet set = writeLightingSet(frame.gpu, light, probe ? probe->view : VK_NULL_HANDLE, shadeImage, &local);
    frame.lightingSets.emplace(key, set);
    if (slot > frame.probeSlotNodes.size()) {
        frame.probeSlotNodes.push_back(probe->node->id());
        frame.probeLightingSets.push_back(set);
    }
    return set;
}

VkDescriptorSet shadedLightingSet(SceneGpu& gpu, const SceneLightingUniforms& base, const ShadeMapBinding& shade,
                                  const bromath::Vec3& eye, const LocalLightingBuffers* local) {
    SceneLightingUniforms light = base;
    const SceneVkImage* shadeImage = gpu.resources.shadeMap(shade);
    if (shadeImage) setShade(light, shade, eye);
    return writeLightingSet(gpu, light, VK_NULL_HANDLE, shadeImage, local);
}

void PassFrameUniforms::record(SceneFrame& frame) {
    const LocalLightingBuffers local{frame.localLightsBuf, frame.interiorVolumesBuf, frame.lightTilesBuf};
    frame.lightingSet = writeLightingSet(frame.gpu, frame.lighting, VK_NULL_HANDLE, nullptr, &local);

    // Every TileWorld hands its nodes one map: each draw sampling one gets a
    // set carrying it (shared by the draws of that map).
    std::vector<const uint8_t*> live;
    for (MeshDraw& draw : frame.lists.meshes) {
        if (!(static_cast<uint32_t>(draw.push.pbrParams[3]) & mesh_flags::kShadeMap)) continue;
        draw.lightingSet = lightingSetFor(frame, nullptr, &draw.shade);
        if (std::find(live.begin(), live.end(), draw.shade.pixels) == live.end()) live.push_back(draw.shade.pixels);
    }
    frame.gpu.resources.retainShadeMaps(live);
}

}  // namespace bro::scene::vk
