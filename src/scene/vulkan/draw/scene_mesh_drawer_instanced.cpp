#include "scene/vulkan/draw/scene_mesh_drawer.h"

#include "render/vulkan_compute.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/vulkan/frame/scene_frame.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

void SceneMeshDrawer::prepareLods(SceneFrame& frame, InstancedMeshNode& node, std::vector<MeshDraw>& out) {
    if (node.isScatter() || node.isTube() || !node.hasLods()) return;
    const size_t count = node.instanceCount();
    if (count == 0) return;

    // Upload or reuse the node's instance rows once across all LOD draws.
    const GpuInstances* held = node.instanceRowsBuffer() ? nullptr : frame.gpu.resources.instances(
        node.id(), node.instanceGeneration(), node.instanceData().data(), count, node.instanceData().size() / 16);
    VkBuffer rowsBuf = VK_NULL_HANDLE;
    VkDeviceSize rowsOff = 0;
    const render::ComputeBuffer* written = node.instanceRowsBuffer().get();
    if (written) {
        if (!written->buffer()) return;
        rowsBuf = written->buffer();
    } else if (held) {
        rowsBuf = held->rows.buffer;
    } else {
        const size_t rowBytes = count * 16 * sizeof(float);
        const render::UploadSlice rows = frame.gpu.device.frameUpload(rowBytes);
        if (!rows) return;
        std::memcpy(rows.mapped, node.instanceData().data(), rowBytes);
        rowsBuf = rows.buffer;
        rowsOff = rows.offset;
    }

    // Prefer user-provided GPU cull spheres; otherwise auto-compute node-space spheres once per generation.
    const render::ComputeBuffer* userSpheres = node.instanceCullSpheres().get();
    const SceneVkBuffer* autoSpheres = nullptr;
    if (!userSpheres || !userSpheres->buffer()) {
        userSpheres = nullptr;
        // (Rows a kernel wrote have none but the spheres it wrote with them.)
        if (!written) autoSpheres =frame.gpu.resources.autoInstanceSpheres(
            node.id(), node.instanceGeneration(), node.lodUnionGeneration(), node.effectiveLocalBounds(),
            node.instanceData().data(), count);
    }

    const auto& lods = node.lods();
    const CustomShaderState* baseShader = node.customShader();

    // Pick ONE view-independent shadow-casting LOD (coarsest non-empty casting LOD)
    // so cached shadow pages stay warm and never double-draw across camera LOD bands.
    int shadowLodIdx = -1;
    if (node.castsShadow()) {
        for (int k = static_cast<int>(lods.size()) - 1; k >= 0; --k) {
            const auto& lod = lods[static_cast<size_t>(k)];
            const CustomShaderState* cs = lod.customShader ? lod.customShader.get() : baseShader;
            if (!lod.mesh.empty() && lod.castsShadow && !(node.unlit() && !cs)) {
                shadowLodIdx = k;
                break;
            }
        }
    }

    // Where each row was last render, for all the levels alike.
    VkBuffer instThenBuf = VK_NULL_HANDLE;
    VkDeviceSize instThenOff = 0;
    if (frame.temporal && (node.followInstances() || !node.hookStill()) && written) {
        instThenBuf = motion_.noteInstanceBuffer(frame, node.id(), node.instanceRowsBuffer(), count);
    } else if (frame.temporal && node.followInstances() &&
               motion_.note(frame, node.id(), node.instanceData().data(), count, node.instanceGeneration(), then_)) {
        const size_t bytes = count * 16 * sizeof(float);
        if (const render::UploadSlice then = frame.gpu.device.frameUpload(bytes)) {
            std::memcpy(then.mapped, then_.data(), bytes);
            instThenBuf = then.buffer;
            instThenOff = then.offset;
        }
    }

    // Each level's band of distances, and its complementary pixel-exact
    // band_dither crossfade with the next across [D, 1.35 * D].
    struct Level {
        float cullMin, cullMax, rayMin, rayMax, fadeIn = 0.0f, fadeOut = 0.0f, cullFade = 0.0f;
    };
    thread_local std::vector<Level> levels;
    thread_local std::vector<LodReach::Band> bands;
    levels.clear();
    bands.clear();
    float prevFadeOut = 0.0f;
    for (size_t k = 0; k < lods.size(); ++k) {
        const auto& lod = lods[k];
        Level& l = levels.emplace_back(Level{lod.minDistance, lod.maxDistance, lod.minDistance, lod.maxDistance});
        if (!lod.mesh.empty()) {
            if (prevFadeOut > 0.0f && std::abs(lod.minDistance - prevFadeOut) <= 0.5f) {
                l.fadeIn = prevFadeOut;
                // The fade is at whole metres, which may be nearer than the band's
                // own: this level must be there from where the last one thins.
                l.cullMin = std::min(l.cullMin, l.fadeIn);
            }
            const bool hasNext = k + 1 < lods.size();
            const bool ends = lod.maxDistance > 0.0f && lod.maxDistance < 4095.0f;
            if (ends && (hasNext ? std::abs(lods[k + 1].minDistance - lod.maxDistance) <= 0.5f : lod.fade > 0.0f)) {
                l.fadeOut = std::clamp(std::round(lod.maxDistance), 1.0f, 4095.0f);
                l.cullMax = l.fadeOut * 1.35f;
            } else if (!hasNext && lod.fade > 0.0f && lod.maxDistance > 0.0f) {
                l.cullFade = lod.fade;
            }
            // (Rays see one level, not both of a crossfade: they change over in
            // the middle of it. The last ends for them where it does for the eye.)
            if (l.fadeIn > 0.0f) l.rayMin = l.fadeIn * 1.175f;
            if (l.fadeOut > 0.0f) l.rayMax = l.fadeOut * 1.175f;
        }
        prevFadeOut = l.fadeOut;
        bands.push_back({std::min(l.cullMin, l.rayMin),
                         l.cullMax > 0.0f && l.rayMax > 0.0f ? std::max(l.cullMax, l.rayMax) : 0.0f});
    }
    // Rows of the CPU's say which levels hold any; a kernel's are not known here.
    const std::span<const uint8_t> reached =
        autoSpheres ? node.lodReach().reached({node.instanceData().data(), count, node.instanceGeneration(),
                                               node.lodUnionGeneration(), node.effectiveLocalBounds()},
                                              node.worldMatrix(), frame.view.eye, bands)
                    : std::span<const uint8_t>{};

    const bromath::Frustum* view = frame.renderer.cullingFrustum();
    for (size_t k = 0; k < lods.size(); ++k) {
        const auto& lod = lods[k];
        if (lod.mesh.empty()) continue;
        const Level& level = levels[k];
        const bool empty = !reached.empty() && !reached[k];
        if (empty && static_cast<int>(k) != shadowLodIdx) continue;
        // Slot 0 belongs to the base mesh; LOD k occupies slot k + 1.
        const uint32_t slot = static_cast<uint32_t>(k) + 1u;
        const GpuMesh* gm = frame.gpu.resources.repeated(node.id(), slot, lod.geometryGeneration, lod.mesh);
        if (!gm) continue;

        MeshDraw draw;
        draw.kind = MeshKind::Instanced;
        draw.nodeId = node.id();
        draw.vertices = gm->vertices.buffer;
        draw.geometry = gm->generation;
        draw.indices = gm->indices.buffer;
        draw.indexCount = gm->indexCount;
        draw.vertexCount = gm->vertexCount;
        draw.copies = gm->copies;
        draw.instances = rowsBuf;
        draw.instanceOffset = rowsOff;
        draw.instanceCount = static_cast<uint32_t>(count);
        draw.dynamicInstances = (written != nullptr || node.instanceCountBuffer() != nullptr);
        draw.instancesThen = instThenBuf;
        draw.instancesThenOffset = instThenOff;

        if (node.instanceCountBuffer()) {
            draw.countBuffer = node.instanceCountBuffer().get();
            draw.countWord = node.instanceCountWord();
        }
        if (userSpheres) {
            draw.cullSpheres = userSpheres;
        } else if (autoSpheres && autoSpheres->buffer != VK_NULL_HANDLE) {
            draw.cullSpheresBuffer = autoSpheres->buffer;
            draw.cullSpheresSize = autoSpheres->size;
        }

        draw.rowsOf = &node;
        draw.blocks = node.instanceBlocks();
        draw.cullMinDistance = level.cullMin;
        draw.cullMaxDistance = level.cullMax;
        draw.cullFade = level.cullFade;
        draw.thinPixels = node.thinPixels();
        draw.hasLodBands = true;
        draw.rayMinDistance = level.rayMin;
        draw.rayMaxDistance = level.rayMax;
        draw.cameraCulled = empty || (view && !reached.empty() && !node.lodReach().seen(k, *view, node.cullMargin()));
        draw.shadowMaxDistance = node.instanceCullMaxDistance();

        const CustomShaderState* cs = lod.customShader ? lod.customShader.get() : baseShader;
        const bool useVtxColor = node.vertexColorTintEnabled() && lod.mesh.hasColors();
        fillInstancedMaterialAndSet(frame, node, lod.mesh.hasTangents(), useVtxColor, cs == nullptr, draw);

        if ((level.fadeIn > 0.0f || level.fadeOut > 0.0f) && node.nearClipDist() <= 0.0f) {
            draw.push.extra[0] = -(level.fadeIn * 4096.0f + level.fadeOut);
        }
        draw.castsShadow = (static_cast<int>(k) == shadowLodIdx);
        draw.shadowOnly = node.shadowOnly() || lod.shadowOnly;
        draw.probed = node.probed();

        if (cs) {
            draw.custom = cs;
            if (CustomProgram* prog = program(*cs, draw.kind)) {
                draw.customSet = customSet(frame, node.id(), *cs, *prog, &node.customShaderTextures(),
                                           node.customShaderBuffers());
            }
        }
        out.push_back(draw);
    }
}

}  // namespace bro::scene::vk
