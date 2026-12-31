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
               motion_.note(frame, node.id(), node.instanceData().data(), count, then_)) {
        const size_t bytes = count * 16 * sizeof(float);
        if (const render::UploadSlice then = frame.gpu.device.frameUpload(bytes)) {
            std::memcpy(then.mapped, then_.data(), bytes);
            instThenBuf = then.buffer;
            instThenOff = then.offset;
        }
    }

    float prevFadeOut = 0.0f;
    for (size_t k = 0; k < lods.size(); ++k) {
        const auto& lod = lods[k];
        if (lod.mesh.empty()) {
            prevFadeOut = 0.0f;
            continue;
        }
        // Slot 0 belongs to the base mesh; LOD k occupies slot k + 1.
        const uint32_t slot = static_cast<uint32_t>(k) + 1u;
        const GpuMesh* gm = frame.gpu.resources.repeated(node.id(), slot, lod.geometryGeneration, lod.mesh);
        if (!gm) {
            prevFadeOut = 0.0f;
            continue;
        }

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

        // Distance band and complementary pixel-exact band_dither crossfade across [D, 1.35 * D].
        float cullMin = lod.minDistance;
        float cullMax = lod.maxDistance;
        float fadeIn = 0.0f;
        float fadeOut = 0.0f;
        if (prevFadeOut > 0.0f && std::abs(lod.minDistance - prevFadeOut) <= 0.5f) {
            fadeIn = prevFadeOut;
            // The fade is at whole metres, which may be nearer than the band's
            // own: this level must be there from where the last one thins.
            cullMin = std::min(cullMin, fadeIn);
        }
        const bool hasNext = (k + 1 < lods.size());
        if (hasNext && lod.maxDistance > 0.0f && lod.maxDistance < 4095.0f &&
            std::abs(lods[k + 1].minDistance - lod.maxDistance) <= 0.5f) {
            fadeOut = std::clamp(std::round(lod.maxDistance), 1.0f, 4095.0f);
            cullMax = fadeOut * 1.35f;
        } else if (!hasNext && lod.fade > 0.0f && lod.maxDistance > 0.0f) {
            if (lod.maxDistance < 4095.0f) {
                fadeOut = std::clamp(std::round(lod.maxDistance), 1.0f, 4095.0f);
                cullMax = fadeOut * 1.35f;
            } else {
                draw.cullFade = lod.fade;
            }
        }
        prevFadeOut = fadeOut;

        draw.blocks = node.instanceBlocks();
        draw.cullMinDistance = cullMin;
        draw.cullMaxDistance = cullMax;
        draw.thinPixels = node.thinPixels();
        draw.hasLodBands = true;
        // (Rays see one level, not both of a crossfade: they change over in the middle of it.)
        draw.rayMinDistance = fadeIn > 0.0f ? fadeIn * 1.175f : lod.minDistance;
        draw.rayMaxDistance = fadeOut > 0.0f && hasNext ? fadeOut * 1.175f : (hasNext ? lod.maxDistance : 0.0f);
        draw.shadowMaxDistance = node.instanceCullMaxDistance();

        const CustomShaderState* cs = lod.customShader ? lod.customShader.get() : baseShader;
        const bool useVtxColor = node.vertexColorTintEnabled() && lod.mesh.hasColors();
        fillInstancedMaterialAndSet(frame, node, lod.mesh.hasTangents(), useVtxColor, cs == nullptr, draw);

        if ((fadeIn > 0.0f || fadeOut > 0.0f) && node.nearClipDist() <= 0.0f) {
            draw.push.extra[0] = -(fadeIn * 4096.0f + fadeOut);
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
