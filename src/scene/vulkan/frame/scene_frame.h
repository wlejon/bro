#pragma once

// The two things every ScenePass is handed.
//
// SceneGpu is the renderer's long-lived GPU state: the frame core, the
// shared layouts and fallbacks, the frame targets, the per-node resource
// cache, the mesh drawer, the environment (IBL maps and the sky), the
// world service, the atmosphere's tables, the shadow pages' pool, the
// depth-only caster pipelines, the lighting draw and the blended surfaces'
// layers. SceneFrame is one render: the command buffer,
// the graph and its settings, the camera view, what is drawn, the lighting
// and the counters the passes add to.

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_draw_list.h"
#include "scene/vulkan/frame/scene_view.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_target_format.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>
#include <utility>
#include <vector>

namespace bro::scene {
class SceneGraph;
}

namespace bro::scene::vk {

class SceneVkDevice;
class SceneVkAllocator;
class SceneDefaults;
class SceneTargets;
class SceneGpuResources;
class SceneMeshDrawer;
class SceneEnvironment;
class SceneGpuTimer;
class SceneWorldService;
class SceneAtmosphere;
class SceneShadowPages;
class SceneCasterDrawer;
class SceneDeferredLight;
class SceneLayers;
class SceneBounce;
class SceneRayWorld;
struct SceneVkImage;

struct SceneGpu {
    SceneVkDevice& device;
    SceneVkAllocator& allocator;
    SceneDefaults& defaults;
    SceneTargets& targets;
    SceneGpuResources& resources;
    SceneMeshDrawer& meshes;
    SceneEnvironment& environment;
    SceneWorldService& world;
    SceneAtmosphere& atmosphere;
    SceneShadowPages& shadows;
    SceneCasterDrawer& casters;
    SceneDeferredLight& deferred;
    SceneLayers& layers;
    SceneBounce& bounce;
    SceneRayWorld& rt;
    /// The sun's cover map (LightNode::cover), this frame's (none: null).
    VkDescriptorBufferInfo sunCover{};
};

struct SceneFrame {
    SceneFrame(VkCommandBuffer c, SceneGpu& g, SceneGraph& gr, SceneRenderer& r)
        : cmd(c), gpu(g), graph(gr), renderer(r) {}

    /// The frame's graphics command buffer. It changes once, at the join
    /// (joinCompute): passes read it as they record.
    VkCommandBuffer cmd;
    SceneGpu& gpu;
    SceneGraph& graph;
    SceneRenderer& renderer;

    /// This frame's compute stream (SceneVkDevice::computeCommands), begun on
    /// first use: work there runs on the async compute queue, submitted
    /// ahead of the frame's graphics; without one it is `cmd` itself, so the
    /// work records at this point of the graphics stream.
    VkCommandBuffer computeStream();
    /// The compute stream runs on a queue of its own this frame.
    bool computeApart() const { return computeCmd != VK_NULL_HANDLE && computeCmd != cmd; }
    /// Right before the frame's first consumer of the compute results (the
    /// frame graph calls it for a pass that declares PassIO::readsCompute,
    /// outside any rendering): from here on `cmd` is the part of the frame
    /// that waits for the compute. Once a frame; a no-op without a separate
    /// compute stream.
    void joinCompute();
    VkCommandBuffer computeCmd = VK_NULL_HANDLE;   // computeStream's (null until used)
    bool computeJoined = false;

    /// The camera the scene graph's nodes are drawn and culled in.
    SceneView view;
    SceneDrawLists lists;
    CullStats stats;
    /// Anything visible was drawn (the compositor shows the layer).
    bool drewContent = false;
    /// What the volumes left the exposure's incident meter (PassVolume,
    /// draw/volume.bk): per volume, in draw order, kVolumeMeterRays pairs of
    /// vec4s, one a ray: the radiance down along a ray over the sky's
    /// hemisphere (rgb) and the share of the sun passed along one in a cone
    /// about it (a), then the share passed along the hemisphere's (x).
    /// draw/volume.bk's METER_RAYS, which post/exposure.bk imports.
    static constexpr uint32_t kVolumeMeterRays = 4;
    static constexpr uint32_t kVolumeMeterFloats = 8 * kVolumeMeterRays;
    VkBuffer volumeMeter = VK_NULL_HANDLE;
    VkDeviceSize volumeMeterOffset = 0;
    uint32_t meteredVolumes = 0;
    /// Stamps the end of each pass (SceneGpuTimer::mark); null: untimed.
    SceneGpuTimer* timer = nullptr;

    // Effects that change the pass structure, decided once per frame.
    bool ssao = false;   // SSAO estimated; the deferred light takes it off the indirect light
    bool ssr = false;    // opaque draws write the reflectance mask; SSR consumes it
    bool dof = false;
    bool tilt = false;   // tilt-shift after the overlay
    bool fxaa = false;   // FXAA last
    bool temporal = false;   // the view is jittered and PassTemporal gathers the renders
    bool rtActive = false;   // hardware VK_KHR_ray_query RT GI / reflections / contact shadows active

    /// The lit HDR frame the post chain reads: targets.hdr, with depth of
    /// field targets.dofHdr, or with temporal antialiasing the gathered one,
    /// of the output's size.
    SceneVkImage* hdrResult = nullptr;

    /// The LDR image holding the frame so far: written by the tonemap, drawn
    /// over by the overlay, replaced by tilt-shift and FXAA. Whichever post
    /// pass runs last writes targets.ldr.
    SceneVkImage* ldrResult = nullptr;

    /// Sun, lights, ambient, shadow projection, environment and atmosphere
    /// (scene_lighting.h). No probe and no shade map: a draw's own lighting
    /// set adds those.
    SceneLightingUniforms lighting{};
    VkDescriptorBufferInfo localLightsBuf{};
    VkDescriptorBufferInfo interiorVolumesBuf{};
    VkDescriptorBufferInfo lightTilesBuf{};
    /// The lighting sets written this frame per (probe node id, shade map
    /// pixels), beyond the frame's own (lightingSetFor).
    std::map<std::pair<uint32_t, const uint8_t*>, VkDescriptorSet> lightingSets;
    /// The reflection probes whose boxes hold this frame's draws, by slot
    /// less one (the slot a lighting set's probeParams[3] carries into the
    /// G-buffer), and a lighting set carrying each: what the deferred light
    /// lights that slot's pixels with.
    std::vector<uint32_t> probeSlotNodes;
    std::vector<VkDescriptorSet> probeLightingSets;

    /// This frame's camera and lighting sets (written by the frame-uniforms
    /// pass). A draw inside a reflection probe's box carries that probe's
    /// lighting set instead (MeshDraw::lightingSet).
    VkDescriptorSet cameraSet = VK_NULL_HANDLE;
    VkDescriptorSet lightingSet = VK_NULL_HANDLE;
    VkDescriptorSet rtSet = VK_NULL_HANDLE;   // Set 3: SceneRayWorld TLAS + proxy buffers + rt_cache

    /// The attachments of the open HDR scope (set by the frame graph).
    TargetFormat hdrTarget;
};

}  // namespace bro::scene::vk
