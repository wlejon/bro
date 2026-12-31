#pragma once

#include "scene/clear_view.h"
#include "scene/vulkan/shaders/shadow/shadow_pages_layout.h"

#include <vulkan/vulkan.h>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace bro::scene::vk {

/// The camera block (set 0), std140 — Camera in shaders/common/scene.bk. The
/// matrices are camera-relative (scene_view.h): view takes (world - eye).
struct alignas(16) SceneCameraUniforms {
    alignas(16) float view[16];
    alignas(16) float proj[16];
    alignas(16) float viewProj[16];
    alignas(16) float invView[16];
    alignas(16) float invProj[16];
    alignas(16) float eyeWorld[4];   // xyz = the eye's absolute world position
    alignas(16) float viewport[4];   // x = width, y = height, z = near, w = far
    alignas(16) float fogParams[4];  // x = start, y = end, z = density, w = start distance
    alignas(16) float fogColor[4];   // rgb = color, a = heightFalloff
    alignas(16) float wind[4];       // xyz = direction, w = strength
    alignas(16) float windParams[4]; // x = time (s), y = frequency, z = the eye's phase offset, w = the oscillator clock (time mod kWindClockPeriod)
    alignas(16) float windField[4];  // xy = horizontal direction (x, z), z = steady speed, w = gust travel speed
    alignas(16) float windGust[4];   // x = gust amount, y = 1 / along scale, z = 1 / across scale, w = how wet the scene is (0..1)
    alignas(16) float snow[4];       // x = how deep snow lies at y 0 (0..1, or below 0), y = how much deeper it is for each unit up
    alignas(16) float frame[4];      // x =the render's index mod 65536 (SceneView::frameIndex), w = SceneView::sinceLast
    alignas(16) float drawn[4];      // DrawnLook: x = on, y = edge, z = flat, w = lines
    alignas(16) float drawnShade[4]; // rgb = shade, w = rich
    alignas(16) float drawnLine[4];  // rgb = line, w = lineReach
    alignas(16) float drawnSkin[4];  // rgb = skin, w = rim
    alignas(16) float clearView[4];  // ClearView: xyz = the place, eye-relative, w = radius (0: off)
    alignas(16) float clearMore[4];  // x = its floor's height, eye-relative, y = how much of what is in the way goes
    alignas(16) float clearBox[ClearView::kBoxes][4];   // its boxes: xyz = the middle, eye-relative, w = how much goes (0: none)
    alignas(16) float clearHalf[ClearView::kBoxes][4];  // xyz = the half sizes, w = the yaw
};

/// The light and shadow-map capacity of the lighting block (SceneRenderer's
/// light list and shadow plan never exceed them).
constexpr int kSceneMaxLights = 32;
constexpr int kSceneMaxShadowMaps = SP_MAX_MAPS;
constexpr int kSceneMaxLocalLights = 1024;
constexpr int kSceneMaxInteriorVolumes = 256;
constexpr int kSceneLightTileSize = 16;
constexpr int kSceneMaxLightsPerTile = 64;
constexpr int kSceneLightTileStride = kSceneMaxLightsPerTile + 1;

/// One bounded non-shadowed local light in the set-1 storage buffer (64 bytes = 4 vec4s).
struct alignas(16) SceneLocalLightGpu {
    alignas(16) float posType[4];         // xyz = camera-relative position, w = kind (1 point, 2 spot)
    alignas(16) float dirRange[4];        // xyz = normalized direction (light -> scene), w = range
    alignas(16) float colorIntensity[4];  // rgb = linear color, a = intensity
    alignas(16) float spotPad[4];         // x = cos(inner), y = cos(outer), z = radius (m), w = 0
};
static_assert(sizeof(SceneLocalLightGpu) == 64);

/// One interior enclosure volume in the set-1 storage buffer (112 bytes = 7 vec4s).
struct alignas(16) SceneInteriorVolumeGpu {
    alignas(16) float worldToLocalRow0[4];
    alignas(16) float worldToLocalRow1[4];
    alignas(16) float worldToLocalRow2[4];
    alignas(16) float boxBlend[4];   // xyz = world axis sizes, w = blendDistance
    alignas(16) float vis[4];        // x = skyVisibility, y = sunVisibility, z = windowDepth, w = windowShare
    alignas(16) float ambient[4];    // rgb = linear ambientColor * ambientIntensity, a = 0
    alignas(16) float upShape[4];    // xyz = unit worldUp, w = shape (0 Box, 1 Cylinder, 2 Ellipsoid)
};
static_assert(sizeof(SceneInteriorVolumeGpu) == 112);

/// One light — Light in shaders/common/lighting.bk.
struct alignas(16) SceneLightUniform {
    alignas(16) float position[4];      // xyz = camera-relative position, w = type (0 dir, 1 point, 2 spot)
    alignas(16) float direction[4];     // xyz = unit direction (light -> scene), w = range
    alignas(16) float color[4];         // rgb = color, a = intensity
    alignas(16) float shadow[4];        // x = cos(inner), y = cos(outer), z = first shadow map (-1), w = map count
    alignas(16) float shadowReach[4];   // x = how far from the eye it shadows (0: no limit), y = a spot or point light's radius (m)
};

/// One virtual shadow map (a sun's clipmap level, a spot's map, a point
/// light's face) — ShadowMap in shaders/common/lighting.bk.
struct alignas(16) SceneShadowMapUniform {
    alignas(16) float matrix[16];       // camera-relative position -> (map uv, [0,1] depth)
    alignas(16) float info[4];          // first page-table entry, kind (SP_KIND_*), window origin x, y (mod SP_WINDOW)
    alignas(16) float bias[4];          // const depth bias, normal offset, texel (m, a clipmap level's), per metre (a local map's finest)
    alignas(16) float depth[4];         // near, far, ortho, clipmap level
};

/// The marking pass's block (std140) — ShadowMarkUBO in shaders/shadow/shadow_mark.bk.
struct alignas(16) SceneShadowMarkUniforms {
    alignas(16) float invViewProj[16];  // Vulkan clip (the camera's reversed depth) -> camera-relative
    alignas(16) float grid[4];          // x, y = the depth target's size, z = pixels a side an invocation marks for, w = lights
    alignas(16) float view[4];          // x = metres a pixel a metre (perspective), y = metres a pixel (ortho), z = finest texel, w = levels
    alignas(16) float sway[4];          // x = the sway level while something sways (-1: nothing does)
    alignas(16) float swayMap[4];       // the swaying map (SceneLightingUniforms::shadowMoving[0]): level, first texel x, y, side
    alignas(16) float lights[kSceneMaxLights][4];    // first map, maps, kind (0 sun, 1 spot, 2 point), reach (0: none)
    alignas(16) float lightPos[kSceneMaxLights][4];  // camera-relative position, range
    // The sampled maps, then the sun's next clipmap's levels while it is built.
    SceneShadowMapUniform maps[SP_MARK_MAPS];
};

/// The atmosphere's block (std140) — Atmosphere in
/// shaders/common/atmosphere.bk; filled by SceneAtmosphere::fill
/// (scene/vulkan/lighting/scene_atmosphere.h). Lengths in metres, positions
/// about the planet's centre.
struct alignas(16) AtmosphereGpu {
    alignas(16) float sunDir[4];          // xyz = towards the sun, w = 1 when the atmosphere is on
    alignas(16) float sunIlluminance[4];  // rgb = at the top of the air, w = the sun's angular radius
    alignas(16) float rayleigh[4];        // rgb = scattering per metre at the ground, w = scale height
    alignas(16) float mie[4];             // rgb = scattering per metre at the ground, w = scale height
    alignas(16) float mieAbsorb[4];       // rgb = absorption per metre at the ground, w = 0
    alignas(16) float mieG[4];            // rgb = the phase's anisotropy g per channel, w = 0
    alignas(16) float ozone[4];           // rgb = absorption at the peak, w = the peak's altitude
    alignas(16) float shell[4];           // x = planet radius, y = top radius, z = ozone half width, w = 0
    alignas(16) float origin[4];          // xyz = the eye about the planet's centre
    alignas(16) float ground[4];          // rgb = ground albedo, w = lights[] index of the sun (-1: none)
    alignas(16) float skyView[4];         // x = r, y = mu_s the sky-view table was made at, z = overcast,
                                          // w = the froxels' share of the air's lookups
    alignas(16) float cloud[4];           // rgb = the broken cloud's radiance, w = the share of the sky it hides
    alignas(16) float froxel[4];         // xyz = this eye minus the froxel eye, w = the volume's depth
    alignas(16) float froxelViewProj[16]; // relative to the froxel eye -> its clip space
};
static_assert(sizeof(AtmosphereGpu) == 13 * 16 + 64);

/// The lighting block (set 1), std140 — Lighting in shaders/common/lighting.bk.
struct alignas(16) SceneLightingUniforms {
    alignas(16) float sunDirection[4];  // dominant directional light, w = its index + 1 (0: none)
    alignas(16) float sunColor[4];      // rgb = color, a = intensity
    alignas(16) float ambientColor[4];  // rgb = flat ambient, a = 1 beside the atmosphere's light too
    alignas(16) float params[4];        // light count, PCF taps, 1 / the shadow pool's side (texels), pool columns
    alignas(16) float shadowView[4];    // x = metres a pixel a metre (perspective), y = metres a pixel (ortho), z = finest texel, w = the sway level (-1: no moving maps this frame)
    alignas(16) float shadowSoft[4];    // x = the sun's angular diameter (radians): its penumbra's width a metre along the light, z = the sway level while something sways (ShadowPlan::swaying; -1: nothing does)
    // The sun's moving maps (ShadowPlan::moving): [0] what sways, [1] the
    // one fitted to what moves largest in view, then the cascades of what
    // moves; each its level (-1: none), its first texel in the level's window
    // (x, y) and its side (texels). Map k is square (k % SP_MOVING_COLUMNS,
    // k / SP_MOVING_COLUMNS) of the atlas.
    alignas(16) float shadowMoving[SP_MOVING_MAPS][4];
    SceneLightUniform lights[kSceneMaxLights];
    SceneShadowMapUniform shadowMaps[kSceneMaxShadowMaps];
    // The probe and shade map, like every position here, camera-relative.
    alignas(16) float probeWorldToLocal[16];
    alignas(16) float probeLocalToWorld[16];
    alignas(16) float probePos[4];      // xyz = pos, w = enabled (1 or 0)
    alignas(16) float probeBoxSize[4];  // xyz = box size, w = boxProjection (1 or 0)
    alignas(16) float probeParams[4];   // x = intensity, y = blendDist, z = maxLOD, w = pad
    alignas(16) float shadeOrigin[4];   // xyz = origin, w = hasShadeMap (1 or 0)
    alignas(16) float shadeParams[4];   // x = cellSize, y = hex, z = width, w = height
    alignas(16) float iblParams[4];     // x = enabled, y = intensity, z = rotation (rad), w = prefilter max LOD
    alignas(16) float groundBounce[4];  // rgb = the ground's bounce, irradiance over pi and intensity (0: none)
    alignas(16) float localParams[4];   // x = localLightsCount, y = interiorVolumesCount, z = tilesX, w = tilesY
    alignas(16) float bounce[4];        // x = the bounce light's intensity (0: none), y = its levels (SceneBounce)
    alignas(16) float bounceLevels[8][4];   // by level: window corner + probe spacing; least probe's storage index
    alignas(16) float bounceFrame[3][4];    // rows of R^T mapping world -> bounce frame (identity when world-anchored)
    alignas(16) float cover[4];       // the sun's cover map (LightNode::cover): xyz = its least corner, camera-relative, w = 1 / its cell
    alignas(16) float coverSize[4];   // x, y = its cells a side, z = its light's index + 1 (0: no map)
    AtmosphereGpu atm;                 // the atmosphere (sunDir[3] = 1 when on, 2 when its ground is water)
};
static_assert(sizeof(SceneLightUniform) == 80 && sizeof(SceneShadowMapUniform) == 112);

/// Utility for constructing VkDescriptorSetLayouts with arbitrary bindings.
class SceneVkDescriptorLayoutBuilder {
public:
    /// `immutableSampler` (count 1 only) bakes the sampler into the layout;
    /// writes to that binding then supply only the image view.
    void addBinding(uint32_t binding, VkDescriptorType type, uint32_t count, VkShaderStageFlags stageFlags,
                    VkSampler immutableSampler = VK_NULL_HANDLE);
    /// A sampler array baked into the layout, an element each of `samplers`.
    void addSamplers(uint32_t binding, std::initializer_list<VkSampler> samplers, VkShaderStageFlags stageFlags);
    void clear();

    VkDescriptorSetLayout build(VkDevice device);

    // Standard preset layout builders for the 3D scene engine
    static VkDescriptorSetLayout createCameraLayout(VkDevice device);
    static VkDescriptorSetLayout createMaterialLayout(VkDevice device, uint32_t samplerCount = 5);

    /// Set 1 of every lit pipeline: lighting UBO, the shadow pages' pool
    /// (with `shadowCompareSampler` immutable — SceneVkDevice::
    /// shadowCompareSampler), reflection probe cubemap, tile shade map, then
    /// the environment's irradiance and prefiltered cubes, the BRDF LUT and
    /// the sky cube, the shared sampler (8), the atmosphere's tables (9-13),
    /// the shadow pages' page table (14), the sun's moving atlas (15), the compare
    /// sampler (16).
    static VkDescriptorSetLayout createLightingLayout(VkDevice device, VkSampler shadowCompareSampler,
                                                      VkSampler linearSampler);

private:
    std::vector<VkDescriptorSetLayoutBinding> bindings_;
    std::vector<std::vector<VkSampler>> immutableSamplers_;  // parallel to bindings_
};

/// Helper for recording and dispatching VkWriteDescriptorSet updates.
/// A writer's lists come from its thread's spares and go back to them,
/// grown, when it ends: written a set a draw a frame, they allocate nothing
/// once grown.
class SceneVkDescriptorWriter {
public:
    SceneVkDescriptorWriter();
    ~SceneVkDescriptorWriter();
    SceneVkDescriptorWriter(const SceneVkDescriptorWriter&) = delete;
    SceneVkDescriptorWriter& operator=(const SceneVkDescriptorWriter&) = delete;

    void writeBuffer(uint32_t binding, VkBuffer buffer, VkDeviceSize size,
                     VkDeviceSize offset = 0,
                     VkDescriptorType type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);

    /// `element`: the element of an arrayed binding.
    void writeImage(uint32_t binding, VkImageView imageView, VkSampler sampler,
                    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, uint32_t element = 0);

    void writeAccelerationStructure(uint32_t binding, VkAccelerationStructureKHR as);

    void clear();
    void updateSet(VkDevice device, VkDescriptorSet set);

private:
    std::vector<VkDescriptorBufferInfo> bufferInfos_;
    std::vector<VkDescriptorImageInfo> imageInfos_;
    std::vector<VkAccelerationStructureKHR> accelHandles_;
    std::vector<VkWriteDescriptorSetAccelerationStructureKHR> accelInfos_;
    std::vector<VkWriteDescriptorSet> writes_;
};

/// A fixed descriptor pool for sets that are written once and never change
/// while in use (default material sets). Per-frame sets come from
/// SceneVkDevice::frameSet().
class SceneVkDescriptorPool {
public:
    SceneVkDescriptorPool() = default;
    ~SceneVkDescriptorPool();

    bool init(VkDevice device, uint32_t maxSets = 256,
              const std::vector<VkDescriptorPoolSize>& customSizes = {});
    void destroy();

    VkDescriptorSet allocate(VkDescriptorSetLayout layout);
    void reset();

    VkDescriptorPool handle() const { return pool_; }
    VkDevice device() const { return device_; }

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
};

} // namespace bro::scene::vk
